'use strict';
// PulseBrokerClient for Node.js: the same calls and the same messages as the
// board library, for gateways, PCs, servers and scripts.
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.

const mqtt = require('mqtt');
const crypto = require('crypto');
const { version: VERSION } = require('./package.json');

const DEFAULT_HOST = 'mqtt.pulsecoreengineering.com';
const DEFAULT_PORT = 17513;
const NAME_LEN = 32;
const ITEM_LEN = 24;
const TOPIC_LEN = 96;
// A session the broker closes sooner than this after sign-in counts as refused,
// not lost: the device keeps backing off instead of reconnecting at once.
const EARLY_DROP_MS = 10000;
const STATUS = Object.freeze({
  IDLE: 'idle',
  CONNECTING: 'connecting',
  ONLINE: 'online',
  WAITING_TO_RETRY: 'waiting to retry',
  LOGIN_REFUSED: 'login refused, check the device username and password',
});

/** One topic level the broker accepts: no + # $ / | or control characters. */
function validLevel(s, maxLen) {
  if (typeof s !== 'string' || !s || s.length >= maxLen) return false;
  return !/[+#$/|\u0000-\u001f]/.test(s);
}

/** A full topic for send() or on(): levels split by '/', none empty, no + or #, not starting with $. */
function validTopic(s, { wildcards = false } = {}) {
  if (typeof s !== 'string' || !s || s.length >= TOPIC_LEN || s[0] === '$') return false;
  const levels = s.split('/');
  return levels.every((l, i) => {
    if (!l) return false;
    if (/[\u0000-\u001f]/.test(l)) return false;
    if (wildcards && (l === '+' || (l === '#' && i === levels.length - 1))) return true;
    return !/[+#]/.test(l);
  });
}

/** The value inside an incoming message: plain text as it is, or the "value" of a JSON object. */
function extractValue(payload) {
  const text = Buffer.isBuffer(payload) ? payload.toString('utf8') : String(payload);
  const t = text.trim();
  if (!t.startsWith('{')) return t;
  try {
    const obj = JSON.parse(t);
    if (obj && Object.prototype.hasOwnProperty.call(obj, 'value')) return String(obj.value);
  } catch (e) { /* not JSON: use the text */ }
  return t;
}

/** {"value":72.5,"ts":1798683255}; numbers with up to 3 decimals, like the boards send. */
function readingPayload(value, tsSeconds) {
  if (typeof value !== 'number' || !Number.isFinite(value)) return null;
  const v = Math.round(value * 1000) / 1000;
  return JSON.stringify(tsSeconds ? { value: v, ts: tsSeconds } : { value: v });
}

class PulseBrokerClient {
  /**
   * @param {string} username  device username from the portal (pb_...)
   * @param {string} password  device password
   * @param {object} [options] name, host, port, url, keepAlive (s), maxRate (msg/s), bufferSize, ca,
   *   announce (default true: online/offline status and the meta message; false for a tool that isn't a device),
   *   listenOnly (for a device whose role in the portal is Only listen: sends nothing, not even status or meta)
   */
  constructor(username, password, options = {}) {
    this._username = username;
    this._password = password;
    this._host = options.host || DEFAULT_HOST;
    this._port = options.port || DEFAULT_PORT;
    this._url = options.url || null; // e.g. mqtt://localhost:1883 for a broker without TLS
    this._ca = options.ca || null;
    this._keepAlive = Math.max(5, options.keepAlive || 30);
    this._rate = Math.max(1, options.maxRate || 5);
    this._bufferSize = Math.max(1, options.bufferSize || 64);
    this._readings = [];
    this._commands = [];
    this._events = [];
    this._listens = [];
    this._buffer = [];
    this._dropped = 0;
    this._configErrors = 0;
    this._status = STATUS.IDLE;
    this._statusFns = [];
    this._logFns = [];
    this._client = null;
    this._timers = new Set();
    this._backoff = 0;
    this._tokens = this._rate;
    this._lastRefill = Date.now();
    this._ended = false;
    this._listenOnly = options.listenOnly === true;
    this._announce = options.announce !== false && !this._listenOnly;
    this._onlineSince = 0;
    this._sendRefusedLogged = false;
    this._waiting = new Map(); // command id -> { resolve, timer, ackTopic }
    this._ackSubs = new Set(); // <topic>/ack this session listens on for sendCommand()

    let n = typeof username === 'string' ? username : '';
    if (n.startsWith('pb_')) n = n.slice(3);
    this._name = validLevel(n, NAME_LEN) ? n : 'device';
    if (options.name !== undefined) this.name(options.name);
  }

  // --- setup -----------------------------------------------------------------

  /** First part of every topic: name('tank1') gives tank1/level. */
  name(deviceName) {
    if (deviceName === undefined) return this._name;
    if (!validLevel(deviceName, NAME_LEN)) return this._configError('device name not allowed');
    this._name = deviceName;
    return true;
  }

  /** Calls fn (sync or async) every everyMs and publishes the number it returns. */
  reading(readingName, fn, everyMs) {
    const r = { name: readingName, fn, every: Math.max(100, everyMs || 1000), unit: '', min: null, max: null, delta: 0, last: null, timer: null };
    const ok = typeof fn === 'function' && validLevel(readingName, ITEM_LEN) && !['cmd', 'status', 'meta'].includes(readingName);
    if (this._listenOnly) this._configError("a listen-only device can't have readings");
    else if (!ok) this._configError('reading name not allowed');
    else if (this._readings.some((x) => x.name === readingName)) this._configError('reading name used twice');
    else this._readings.push(r);
    const ref = {
      unit: (u) => { r.unit = String(u || '').slice(0, 7); return ref; },
      range: (lo, hi) => { r.min = lo; r.max = hi; return ref; },
      onChange: (d) => { r.delta = Math.abs(d) || 0; return ref; },
    };
    return ref;
  }

  /** Runs handler(value) for values sent to <name>/cmd/<commandName>. */
  command(commandName, handler) {
    const c = { name: commandName, handler, options: [] };
    if (typeof handler !== 'function' || !validLevel(commandName, ITEM_LEN)) this._configError('command name not allowed');
    else if (this._commands.some((x) => x.name === commandName)) this._configError('command name used twice');
    else {
      this._commands.push(c);
      if (this._client && this._status === STATUS.ONLINE) this._subscribe(this._client, [this._topic('cmd', commandName)]);
    }
    const ref = { options: (...opts) => { c.options = opts.filter((o) => validLevel(String(o), 40)).map(String); return ref; } };
    return ref;
  }

  /**
   * Something the device sends now and then, not on a schedule, such as a door:
   * event('door', 'open', 'closed'). Declaring it puts it in the device's
   * description, so the portal offers it and its values in automations before it
   * has ever happened. Send it with send('door', 'open').
   */
  event(eventName, ...values) {
    if (this._listenOnly) return this._configError("a listen-only device can't send events");
    if (!validLevel(eventName, ITEM_LEN) || ['cmd', 'status', 'meta'].includes(eventName) || this._readings.some((r) => r.name === eventName)) {
      return this._configError('event name not allowed');
    }
    if (this._events.some((e) => e.name === eventName)) return this._configError('event name used twice');
    this._events.push({ name: eventName, values: values.map(String).filter((v) => validLevel(v, 40)) });
    return true;
  }

  /** Listens to a full topic in the same account, e.g. on('tank1/level', fn). '+' and '#' work here. */
  on(topic, handler) {
    if (typeof handler !== 'function' || !validTopic(topic, { wildcards: true })) return this._configError('listen topic not allowed');
    this._listens.push({ topic, handler });
    if (this._client && this._status === STATUS.ONLINE) this._subscribe(this._client, [topic]);
    return true;
  }

  onStatus(fn) { this._statusFns.push(fn); }
  onLog(fn) { this._logFns.push(fn); }

  // --- run -------------------------------------------------------------------

  /** Connects and keeps connected. Resolves the first time the device is online; never rejects. */
  begin() {
    if (this._configErrors) this._log('setup has errors; see the lines above');
    this._ended = false;
    for (const r of this._readings) this._schedule(r);
    return new Promise((resolve) => {
      if (this._status === STATUS.ONLINE) return resolve();
      const once = (s) => {
        if (s !== STATUS.ONLINE) return;
        this._statusFns = this._statusFns.filter((f) => f !== once);
        resolve();
      };
      this._statusFns.push(once);
      this._connect();
    });
  }

  /** Disconnects cleanly: the broker marks the device offline. */
  async end() {
    this._ended = true;
    for (const t of this._timers) clearTimeout(t);
    this._timers.clear();
    for (const r of this._readings) clearInterval(r.timer);
    const c = this._client;
    this._client = null;
    if (c) {
      if (c.connected && this._announce) await new Promise((res) => c.publish(this._topic('status'), 'offline', { qos: 1, retain: true }, () => res()));
      await new Promise((res) => c.end(false, {}, () => res()));
    }
    this._setStatus(STATUS.IDLE);
  }

  /**
   * Publishes now. A plain name goes under this device (send('door', 'opened') gives
   * <name>/door); a name with '/' is a full topic. Numbers go as {"value":..,"ts":..},
   * text as it is. Resolves false when offline, over the send rate or refused.
   */
  send(nameOrTopic, value, { retain = false } = {}) {
    if (this._listenOnly) {
      if (!this._sendRefusedLogged) this._log('send() does nothing on a listen-only device');
      this._sendRefusedLogged = true;
      return Promise.resolve(false);
    }
    const topic = String(nameOrTopic || '').includes('/') ? nameOrTopic : this._topic(nameOrTopic);
    const ok = String(nameOrTopic || '').includes('/') ? validTopic(topic) : validLevel(nameOrTopic, ITEM_LEN);
    if (!ok) return Promise.resolve(false);
    const payload = typeof value === 'number' ? readingPayload(value, Math.floor(Date.now() / 1000)) : String(value);
    if (payload === null || !this.connected() || !this._takeToken()) return Promise.resolve(false);
    return new Promise((res) => this._client.publish(topic, payload, { qos: 0, retain }, (err) => res(!err)));
  }

  /**
   * Sends a command the way a PulseBroker automation does, and optionally waits
   * for the device to confirm it (PulseBrokerClient devices do by themselves).
   *   expiresIn  seconds: the device skips it after that, and with retain the
   *              broker forgets it then, so an offline device never gets a stale one
   *   retain     keep it on the broker for a device that's offline
   *   waitMs     wait this long for the device's answer on <topic>/ack
   * Resolves { sent, confirmed, ok, error }: confirmed is null when not asked,
   * false when no answer came in time; ok is false when the device said it couldn't.
   */
  async sendCommand(topic, value, { expiresIn = 0, retain = false, waitMs = 0 } = {}) {
    const result = { sent: false, confirmed: null, ok: null, error: null };
    if (this._listenOnly) {
      if (!this._sendRefusedLogged) this._log('sendCommand() does nothing on a listen-only device');
      this._sendRefusedLogged = true;
      return result;
    }
    if (!validTopic(topic) || topic.endsWith('/ack')) return result;
    if (!this.connected() || !this._takeToken()) return result;
    const body = { value };
    if (expiresIn > 0) body.exp = Math.floor(Date.now() / 1000) + Math.ceil(expiresIn);
    const wait = waitMs > 0;
    let answer = null;
    if (wait) {
      body.id = `c${crypto.randomBytes(6).toString('hex')}`;
      const ackTopic = `${topic}/ack`;
      answer = new Promise((resolve) => {
        const timer = setTimeout(() => { this._waiting.delete(body.id); resolve(null); }, waitMs);
        this._waiting.set(body.id, { resolve, timer, ackTopic });
      });
      // Listen for the answer before sending, so a quick device isn't missed. The
      // subscription stays for the session: unsubscribing and subscribing again at
      // once can lose the second one.
      let subscribed = this._ackSubs.has(ackTopic);
      if (!subscribed) {
        subscribed = await new Promise((res) => this._client.subscribe(ackTopic, { qos: 1 }, (err, granted) => res(!err && granted && granted[0] && granted[0].qos !== 128)));
        if (subscribed) this._ackSubs.add(ackTopic);
      }
      if (!subscribed) {
        this._log(`the broker refused to let this login listen to ${ackTopic}, so it can't wait for the answer; give it a role that may listen`);
        clearTimeout(this._waiting.get(body.id).timer);
        this._waiting.delete(body.id);
        return result;
      }
    }
    const payload = body.exp || body.id ? JSON.stringify(body) : String(value);
    result.sent = await new Promise((res) => this._client.publish(topic, payload, { qos: 1, retain }, (err) => res(!err)));
    if (!wait) return result;
    if (!result.sent) {
      const w = this._waiting.get(body.id);
      if (w) { clearTimeout(w.timer); this._waiting.delete(body.id); }
      return result;
    }
    const a = await answer;
    if (!a) { result.confirmed = false; return result; }
    result.confirmed = true;
    result.ok = a.ok !== false;
    if (a.ok === false) result.error = typeof a.error === 'string' ? a.error : 'the device could not do it';
    if (retain && this._client) this._client.publish(topic, '', { qos: 1, retain: true }); // done: don't keep it
    return result;
  }

  connected() { return !!(this._client && this._client.connected && this._status === STATUS.ONLINE); }
  status() { return this._status; }
  buffered() { return this._buffer.length; }
  dropped() { return this._dropped; }
  configErrors() { return this._configErrors; }

  /** The <name>/meta message the portal reads: readings, units, ranges and command options. */
  meta() {
    const m = { lib: 'PulseBrokerClient', v: VERSION, readings: [], commands: [] };
    for (const r of this._readings) {
      const e = { name: r.name, every: r.every };
      if (r.unit) e.unit = r.unit;
      if (r.min !== null && r.max !== null) { e.min = r.min; e.max = r.max; }
      m.readings.push(e);
    }
    for (const c of this._commands) m.commands.push(c.options.length ? { name: c.name, options: c.options } : { name: c.name });
    m.events = this._events.map((e) => (e.values.length ? { name: e.name, values: e.values } : { name: e.name }));
    return JSON.stringify(m);
  }

  // --- inside ----------------------------------------------------------------

  _topic(...levels) { return [this._name, ...levels].join('/'); }

  _configError(what) {
    this._configErrors++;
    this._log(what);
    return false;
  }

  _log(line) { for (const f of this._logFns) f(line); }

  _setStatus(s) {
    if (s === this._status) return;
    this._status = s;
    this._log(`PulseBrokerClient: ${s}`);
    for (const f of [...this._statusFns]) f(s);
  }

  _later(ms, fn) {
    const t = setTimeout(() => { this._timers.delete(t); fn(); }, ms);
    this._timers.add(t);
  }

  _schedule(r) {
    clearInterval(r.timer);
    const take = async () => {
      let v;
      try { v = await r.fn(); } catch (e) { this._log(`reading ${r.name} failed: ${e.message}`); return; }
      if (typeof v !== 'number' || !Number.isFinite(v)) return;
      if (r.delta > 0 && r.last !== null && Math.abs(v - r.last) < r.delta) return;
      r.last = v;
      this._push(r.name, v);
    };
    take();
    r.timer = setInterval(take, r.every);
    if (r.timer.unref) r.timer.unref();
  }

  _push(name, value) {
    if (this._buffer.length >= this._bufferSize) {
      this._buffer.shift();
      this._dropped++;
    }
    this._buffer.push({ name, value, ts: Math.floor(Date.now() / 1000) });
    this._drain();
  }

  _takeToken() {
    const now = Date.now();
    this._tokens = Math.min(this._rate, this._tokens + ((now - this._lastRefill) / 1000) * this._rate);
    this._lastRefill = now;
    if (this._tokens < 1) return false;
    this._tokens -= 1;
    return true;
  }

  _drain() {
    while (this._buffer.length && this.connected()) {
      if (!this._takeToken()) {
        if (!this._drainTimer) {
          this._drainTimer = true;
          this._later(Math.ceil(1000 / this._rate), () => { this._drainTimer = false; this._drain(); });
        }
        return;
      }
      const e = this._buffer.shift();
      this._client.publish(this._topic(e.name), readingPayload(e.value, e.ts), { qos: 0 });
    }
  }

  _connect() {
    if (this._ended) return;
    this._setStatus(STATUS.CONNECTING);
    const clientId = `${this._name}-${crypto.randomBytes(2).toString('hex')}`;
    const url = this._url || `mqtts://${this._host}:${this._port}`;
    const opts = {
      clientId,
      username: this._username,
      password: this._password,
      keepalive: this._keepAlive,
      clean: true,
      reconnectPeriod: 0, // reconnects are ours, with backoff
      connectTimeout: 15000,
    };
    if (this._announce) opts.will = { topic: this._topic('status'), payload: 'offline', qos: 1, retain: true };
    if (this._ca) opts.ca = this._ca;
    const client = mqtt.connect(url, opts);
    this._client = client;
    let refused = false;

    client.on('connect', () => {
      if (client !== this._client) return;
      // The backoff is cleared once the session has lasted EARLY_DROP_MS (see 'close').
      this._onlineSince = Date.now();
      this._ackSubs.clear(); // a new session (clean): listen again when needed
      if (this._announce) {
        client.publish(this._topic('status'), 'online', { qos: 1, retain: true });
        client.publish(this._topic('meta'), this.meta(), { qos: 1, retain: true });
      }
      const subs = [...this._commands.map((c) => this._topic('cmd', c.name)), ...this._listens.map((l) => l.topic)];
      if (subs.length) this._subscribe(client, subs);
      this._setStatus(STATUS.ONLINE);
      this._drain();
    });

    client.on('message', (topic, payload) => {
      if (topic.endsWith('/ack') && this._takeAnswer(topic, payload)) return;
      const value = extractValue(payload);
      const prefix = `${this._name}/cmd/`;
      if (topic.startsWith(prefix)) {
        const c = this._commands.find((x) => x.name === topic.slice(prefix.length));
        if (c) return void this._runCommand(c, topic, payload);
      }
      for (const l of this._listens) if (mqttMatch(l.topic, topic)) this._safe(() => l.handler(value, topic));
    });

    client.on('error', (err) => {
      if (err && (err.code === 4 || err.code === 5 || err.code === 134 || err.code === 135)) refused = true;
      else if (err) this._log(`connection error: ${err.message}`);
    });

    client.on('close', () => {
      if (client !== this._client || this._ended) return;
      const wasOnline = this._status === STATUS.ONLINE;
      const early = wasOnline && Date.now() - this._onlineSince < EARLY_DROP_MS;
      if (early) {
        // Cut off right after sign-in: most likely the device sent where its role or
        // topics don't allow. Reconnecting at once would only repeat it.
        this._log("the broker closed the connection right after sign-in; check the device's role and topics in the portal (a device that only listens needs listenOnly: true)");
      } else if (wasOnline) {
        this._log('connection lost');
        this._backoff = 0; // a session that lasted: start again from 1 s
      }
      client.removeAllListeners();
      client.on('error', () => {});
      client.end(true);
      this._client = null;
      this._backoff = this._backoff ? Math.min(this._backoff * 2, 60000) : 1000;
      let wait = this._backoff / 2 + Math.random() * (this._backoff / 2);
      if (refused) {
        wait = Math.max(wait, 30000);
        this._setStatus(STATUS.LOGIN_REFUSED);
      } else {
        this._setStatus(STATUS.WAITING_TO_RETRY);
      }
      this._later(wait, () => this._connect());
    });
  }

  /** Subscribes and logs any filter the broker refuses (granted QoS 128), as it does for an Only send device. */
  _subscribe(client, topics) {
    client.subscribe(topics, { qos: 1 }, (err, granted) => {
      if (err && (err.code === 128 || /^Subscribe error/.test(err.message))) {
        // mqtt.js turns a refused filter (SUBACK 128) into an error for the whole call.
        return void this._log(`the broker refused to let this device listen to ${topics.join(', ')}; check the device's role and topics in the portal`);
      }
      if (err) return void this._log(`subscribe failed: ${err.message}`);
      for (const g of granted || []) {
        if (g && g.qos === 128) this._log(`the broker refused to let this device listen to ${g.topic}; check the device's role and topics in the portal`);
      }
    });
  }

  /**
   * A command: plain text, or {"value", "exp", "id"}. Skipped when "exp" has
   * passed or the message is empty (a kept command being cleared). With an "id",
   * the answer goes on <topic>/ack once the handler is done: ok, or the error
   * it threw (a listen-only device may send this too).
   */
  async _runCommand(c, topic, payload) {
    const text = (Buffer.isBuffer(payload) ? payload.toString('utf8') : String(payload)).trim();
    if (!text) return;
    let id = null;
    let exp = null;
    if (text.startsWith('{')) {
      try {
        const o = JSON.parse(text);
        if (o && typeof o.id === 'string' && /^[A-Za-z0-9_-]{1,32}$/.test(o.id)) id = o.id;
        if (o && typeof o.exp === 'number' && Number.isFinite(o.exp)) exp = o.exp > 1e12 ? o.exp / 1000 : o.exp;
      } catch (e) { /* not JSON: the text is the value */ }
    }
    if (exp !== null && exp < Date.now() / 1000) {
      this._log(`skipped a command on ${topic} that expired before it arrived`);
      if (id) this._answer(topic, { id, ok: false, error: 'expired before it arrived' });
      return;
    }
    let error = null;
    try {
      await c.handler(extractValue(text), topic);
    } catch (e) {
      error = (e && e.message) || 'failed';
      this._log(`handler failed: ${error}`);
    }
    if (id) this._answer(topic, error ? { id, ok: false, error: String(error).slice(0, 120) } : { id, ok: true });
  }

  _answer(topic, body) {
    if (this._client && this._client.connected) this._client.publish(`${topic}/ack`, JSON.stringify(body), { qos: 1 });
  }

  /** A device's answer to a command sendCommand() sent and is waiting on. */
  _takeAnswer(topic, payload) {
    let o;
    try { o = JSON.parse(payload.toString('utf8')); } catch (e) { return false; }
    if (!o || typeof o.id !== 'string') return false;
    const w = this._waiting.get(o.id);
    if (!w || w.ackTopic !== topic) return false;
    clearTimeout(w.timer);
    this._waiting.delete(o.id);
    w.resolve(o);
    return true;
  }

  _safe(fn) {
    try { fn(); } catch (e) { this._log(`handler failed: ${e.message}`); }
  }
}

/** Whether an MQTT filter (with + and #) matches a topic. */
function mqttMatch(filter, topic) {
  const f = filter.split('/');
  const t = topic.split('/');
  for (let i = 0; i < f.length; i++) {
    if (f[i] === '#') return true;
    if (i >= t.length) return false;
    if (f[i] !== '+' && f[i] !== t[i]) return false;
  }
  return f.length === t.length;
}

module.exports = { PulseBrokerClient, STATUS, VERSION, validLevel, validTopic, extractValue, readingPayload, mqttMatch };
