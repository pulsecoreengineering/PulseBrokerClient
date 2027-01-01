'use strict';
// Tests for the Node.js package: the pure helpers, then the client and the CLI
// against a local Aedes broker (the broker PulseBroker is built on).

const test = require('node:test');
const assert = require('node:assert/strict');
const net = require('node:net');
const path = require('node:path');
const { execFile } = require('node:child_process');
const mqtt = require('mqtt');
const { Aedes } = require('aedes');
const { PulseBrokerClient, validLevel, validTopic, extractValue, readingPayload, mqttMatch } = require('..');

const CLI = path.join(__dirname, '..', 'bin', 'cli.js');
const USER = 'pb_0123456789abcdef';
const PASS = 'right-password';

// role: 'pubsub' (default), 'sub' (only listen: a publish closes the connection, as
// PulseBroker does) or 'pub' (only send: subscriptions are refused). Watchers are exempt.
async function startBroker({ role = 'pubsub' } = {}) {
  const isDevice = (client) => client && !String(client.id).startsWith('watch-');
  const broker = await Aedes.createBroker({
    // As PulseBroker does, an only-listen device may still send a short answer on <command>/ack.
    authorizePublish: (client, packet, done) =>
      done(role === 'sub' && isDevice(client) && packet !== client.will && !(/\/cmd\/[^/]+\/ack$/.test(packet.topic) && !packet.retain) ? new Error('Publish denied') : null),
    authorizeSubscribe: (client, sub, done) => done(null, role === 'pub' && isDevice(client) ? null : sub),
    authenticate: (client, username, password, done) => {
      const ok = username === USER && password && password.toString() === PASS;
      if (ok) return done(null, true);
      const err = new Error('bad login');
      err.returnCode = 4;
      return done(err, false);
    },
  });
  const server = net.createServer(broker.handle);
  await new Promise((res) => server.listen(0, '127.0.0.1', res));
  const url = `mqtt://127.0.0.1:${server.address().port}`;
  return {
    url,
    async close() {
      await new Promise((res) => broker.close(res));
      await new Promise((res) => server.close(res));
    },
  };
}

function watcher(url, filter) {
  const got = [];
  const c = mqtt.connect(url, { username: USER, password: PASS, clientId: `watch-${Math.random()}` });
  const ready = new Promise((res) => c.on('connect', () => c.subscribe(filter, { qos: 1 }, () => res())));
  c.on('message', (topic, payload, packet) => got.push({ topic, text: payload.toString(), retain: packet.retain }));
  const waitFor = async (pred, ms = 5000) => {
    const end = Date.now() + ms;
    while (Date.now() < end) {
      const hit = got.find(pred);
      if (hit) return hit;
      await new Promise((r) => setTimeout(r, 25));
    }
    throw new Error(`not seen; got ${JSON.stringify(got)}`);
  };
  return { got, ready, waitFor, end: () => new Promise((res) => c.end(true, {}, res)) };
}

function cli(args, env = {}) {
  return new Promise((resolve) => {
    execFile(process.execPath, [CLI, ...args], { env: { ...process.env, ...env }, timeout: 30000 }, (err, stdout, stderr) =>
      resolve({ code: err ? err.code : 0, stdout, stderr }));
  });
}

test('names and topics follow the broker\'s rules', () => {
  assert.ok(validLevel('tank1', 32));
  for (const bad of ['', 'a/b', 'a+', '#', '$SYS', 'a|b', 'x'.repeat(32)]) assert.equal(validLevel(bad, 32), false, bad);
  assert.ok(validTopic('pump1/cmd/pump'));
  for (const bad of ['', '/a', 'a/', 'a//b', '$SYS/x', 'a/+', 'a/#']) assert.equal(validTopic(bad), false, bad);
  assert.ok(validTopic('tank1/#', { wildcards: true }));
  assert.ok(validTopic('+/level', { wildcards: true }));
  assert.equal(validTopic('tank1/#/x', { wildcards: true }), false);
  assert.ok(mqttMatch('tank1/#', 'tank1/level'));
  assert.ok(mqttMatch('+/level', 'tank2/level'));
  assert.equal(mqttMatch('tank1/+', 'tank1/cmd/pump'), false);
});

test('values read the same as on the boards', () => {
  assert.equal(extractValue(Buffer.from('ON')), 'ON');
  assert.equal(extractValue(Buffer.from(' {"value":"OFF"} ')), 'OFF');
  assert.equal(extractValue(Buffer.from('{"value":72.5,"ts":1}')), '72.5');
  assert.equal(extractValue(Buffer.from('{"level":3}')), '{"level":3}');
  assert.equal(readingPayload(72.5004, 1798683255), '{"value":72.5,"ts":1798683255}');
  assert.equal(readingPayload(NaN, 1), null);
});

test('setup mistakes are counted, not sent', () => {
  const pb = new PulseBrokerClient(USER, PASS);
  assert.equal(pb.name(), '0123456789abcdef');
  pb.reading('meta', () => 1, 1000);
  pb.reading('a/b', () => 1, 1000);
  pb.command('pu+mp', () => {});
  pb.on('a/#/b', () => {});
  assert.equal(pb.configErrors(), 4);
});

test('a device connects, announces itself, sends readings and gets commands', async () => {
  const b = await startBroker();
  const w = watcher(b.url, 'tank1/#');
  await w.ready;
  let level = 40;
  const commands = [];
  const pb = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'tank1' });
  pb.reading('level', () => level, 200).unit('%').range(0, 100);
  pb.command('pump', (v) => commands.push(v)).options('ON', 'OFF');
  pb.event('door', 'open', 'closed');
  await pb.begin();
  try {
    assert.equal(pb.status(), 'online');
    await w.waitFor((m) => m.topic === 'tank1/status' && m.text === 'online');
    const meta = await w.waitFor((m) => m.topic === 'tank1/meta');
    assert.deepEqual(JSON.parse(meta.text), {
      lib: 'PulseBrokerClient', v: require('../package.json').version,
      readings: [{ name: 'level', every: 200, unit: '%', min: 0, max: 100 }],
      commands: [{ name: 'pump', options: ['ON', 'OFF'] }],
      events: [{ name: 'door', values: ['open', 'closed'] }],
    });
    const r = await w.waitFor((m) => m.topic === 'tank1/level');
    const body = JSON.parse(r.text);
    assert.equal(body.value, 40);
    assert.ok(Math.abs(body.ts - Date.now() / 1000) < 5, 'ts is now, in seconds');

    // A command, sent the way the portal's rules send it, and the way an app does.
    const app = mqtt.connect(b.url, { username: USER, password: PASS, clientId: 'app' });
    await new Promise((res) => app.on('connect', res));
    app.publish('tank1/cmd/pump', 'OFF');
    app.publish('tank1/cmd/pump', '{"value":"ON"}');
    const end = Date.now() + 3000;
    while (commands.length < 2 && Date.now() < end) await new Promise((res) => setTimeout(res, 25));
    assert.deepEqual(commands, ['OFF', 'ON']);
    await new Promise((res) => app.end(true, {}, res));

    assert.equal(await pb.send('door', 'opened'), true);
    await w.waitFor((m) => m.topic === 'tank1/door' && m.text === 'opened');
    assert.equal(await pb.send('pump1/cmd/pump', 'OFF'), true, 'full topic in the same account');
    assert.equal(await pb.send('bad/+', 1), false);
  } finally {
    await pb.end();
    await w.end();
    await b.close();
  }
});

test('readings taken offline wait in the buffer and go out after connecting', async () => {
  const b = await startBroker();
  const w = watcher(b.url, 'tank2/level');
  await w.ready;
  let n = 0;
  const pb = new PulseBrokerClient(USER, PASS, { url: b.url.replace(/:\d+$/, ':1'), name: 'tank2', bufferSize: 3 });
  pb.reading('level', () => ++n, 100);
  pb.begin();
  await new Promise((res) => setTimeout(res, 650));
  assert.equal(pb.buffered(), 3, 'buffer holds its size');
  assert.ok(pb.dropped() >= 1, 'the oldest were dropped');
  await pb.end();
  // Same client, now pointed at the broker: buffered readings arrive oldest first.
  pb._url = b.url;
  const kept = pb._buffer.map((e) => e.value);
  for (const r of pb._readings) r.fn = () => NaN;  // no new readings, so only the buffered ones are sent
  await pb.begin();
  try {
    for (const v of kept) await w.waitFor((m) => JSON.parse(m.text).value === v);
    assert.deepEqual(w.got.map((m) => JSON.parse(m.text).value), kept);
    assert.equal(pb.buffered(), 0);
  } finally {
    await pb.end();
    await w.end();
    await b.close();
  }
});

test('the send rate stays inside the plan limit', async () => {
  const b = await startBroker();
  const pb = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'rate', maxRate: 5, announce: false });
  await pb.begin();
  try {
    const results = [];
    for (let i = 0; i < 8; i++) results.push(await pb.send('x', i));
    assert.equal(results.filter(Boolean).length, 5, 'five a second, the rest refused');
  } finally {
    await pb.end();
    await b.close();
  }
});

test('a refused login waits and says so', async () => {
  const b = await startBroker();
  const pb = new PulseBrokerClient(USER, 'wrong', { url: b.url });
  const seen = [];
  pb.onStatus((s) => seen.push(s));
  pb.begin();
  const end = Date.now() + 5000;
  while (!seen.some((s) => s.startsWith('login refused')) && Date.now() < end) await new Promise((r) => setTimeout(r, 25));
  try {
    assert.ok(seen.some((s) => s.startsWith('login refused')), `statuses: ${seen}`);
  } finally {
    await pb.end();
    await b.close();
  }
});

test('the CLI sends and listens', async () => {
  const b = await startBroker();
  try {
    const w = watcher(b.url, 'tank1/level');
    await w.ready;
    const sent = await cli(['send', 'tank1/level', '72', '--url', b.url, '-u', USER, '-p', PASS]);
    assert.equal(sent.code, 0, sent.stderr);
    assert.match(sent.stdout, /Sent 72 to tank1\/level/);
    const m = await w.waitFor((x) => x.topic === 'tank1/level');
    assert.equal(JSON.parse(m.text).value, 72);
    await w.end();

    const w2 = watcher(b.url, 'tank/level');
    await w2.ready;
    const field = await cli(['send', 'tank/level', '72', '--field', 'level', '--url', b.url, '-u', USER, '-p', PASS]);
    assert.equal(field.code, 0, field.stderr);
    assert.match(field.stdout, /Sent \{"level":72\} to tank\/level/);
    assert.equal((await w2.waitFor((x) => x.topic === 'tank/level')).text, '{"level":72}');
    await w2.end();

    const text = await cli(['send', 'door1/door', 'opened', '--url', b.url, '-u', USER], { PULSEBROKER_PASSWORD: PASS });
    assert.equal(text.code, 0, text.stderr);

    const bad = await cli(['send', 'tank1/level', '1', '--url', b.url, '-u', USER, '-p', 'wrong']);
    assert.equal(bad.code, 1);
    assert.match(bad.stderr, /refused the login/);

    const usage = await cli(['send', 'tank1/#', '1', '-u', USER, '-p', PASS]);
    assert.equal(usage.code, 2);

    // listen: start it, send, and read what it printed.
    const { spawn } = require('node:child_process');
    const p = spawn(process.execPath, [CLI, 'listen', 'tank1/#', '--url', b.url, '-u', USER, '-p', PASS]);
    let out = '';
    let err = '';
    p.stdout.on('data', (d) => { out += d; });
    p.stderr.on('data', (d) => { err += d; });
    const end = Date.now() + 5000;
    while (!/Listening on/.test(err) && Date.now() < end) await new Promise((r) => setTimeout(r, 25));
    await cli(['send', 'tank1/level', '55', '--url', b.url, '-u', USER, '-p', PASS]);
    while (!/tank1\/level\s+55/.test(out) && Date.now() < end + 5000) await new Promise((r) => setTimeout(r, 25));
    p.kill('SIGINT');
    assert.match(out, /tank1\/level\s+55/);
  } finally {
    await b.close();
  }
});

test('an only-listen device sends nothing and stays connected with listenOnly', async () => {
  const b = await startBroker({ role: 'sub' });
  const w = watcher(b.url, '#');
  await w.ready;
  const logs = [];
  const pb = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'lamp', listenOnly: true });
  pb.onLog((l) => logs.push(l));
  pb.reading('level', () => 1, 1000);
  assert.equal(pb.configErrors(), 1);
  let heard = null;
  pb.on('tank1/level', (v) => { heard = v; });
  let closes = 0;
  pb.onStatus((s) => { if (s === 'waiting to retry') closes++; });
  await pb.begin();
  assert.equal(await pb.send('x', 1), false);
  assert.ok(logs.some((l) => l.includes('listen-only')));
  await new Promise((r) => setTimeout(r, 300));
  const wc = mqtt.connect(b.url, { username: USER, password: PASS, clientId: 'watch-pub' });
  await new Promise((res) => wc.on('connect', res));
  wc.publish('tank1/level', '{"value":40}');
  const end = Date.now() + 3000;
  while (heard === null && Date.now() < end) await new Promise((r) => setTimeout(r, 25));
  assert.equal(heard, '40');
  assert.equal(closes, 0);
  assert.ok(pb.connected());
  assert.equal(w.got.filter((m) => m.topic.startsWith('lamp/')).length, 0);
  await new Promise((res) => wc.end(true, {}, res));
  await pb.end();
  await w.end();
  await b.close();
});

test('cut off right after sign-in: backs off and says why', async () => {
  const b = await startBroker({ role: 'sub' });
  const logs = [];
  let connects = 0;
  const pb = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'lamp' }); // forgot listenOnly
  pb.onLog((l) => logs.push(l));
  pb.onStatus((s) => { if (s === 'online') connects++; });
  pb.begin();
  await new Promise((r) => setTimeout(r, 4500));
  await pb.end();
  await b.close();
  // Reconnecting at once would sign in 5 or more times in 4.5 s; backing off, at most 4.
  assert.ok(connects >= 2 && connects <= 4, `signed in ${connects} times`);
  assert.ok(logs.some((l) => l.includes("check the device's role")), JSON.stringify(logs));
});

test('an only-send device logs the commands the broker refuses', async () => {
  const b = await startBroker({ role: 'pub' });
  const logs = [];
  const pb = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'tank1' });
  pb.onLog((l) => logs.push(l));
  pb.command('pump', () => {});
  await pb.begin();
  const end = Date.now() + 3000;
  while (!logs.some((l) => l.includes('refused')) && Date.now() < end) await new Promise((r) => setTimeout(r, 25));
  assert.ok(logs.some((l) => l.includes('refused') && l.includes('tank1/cmd/pump')), JSON.stringify(logs));
  assert.ok(pb.connected());
  await pb.end();
  await b.close();
});

test('commands: skipped once expired, confirmed on <topic>/ack, errors reported', async () => {
  const b = await startBroker();
  const w = watcher(b.url, 'tank1/cmd/#');
  await w.ready;
  const pb = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'tank1' });
  const logs = [];
  pb.onLog((l) => logs.push(l));
  const got = [];
  pb.command('pump', (v) => { got.push(v); });
  pb.command('valve', async (v) => { if (v === 'OPEN') throw new Error('valve stuck'); });
  await pb.begin();
  const wc = mqtt.connect(b.url, { username: USER, password: PASS, clientId: 'watch-cmd' });
  await new Promise((res) => wc.on('connect', res));
  const now = Math.floor(Date.now() / 1000);
  wc.publish('tank1/cmd/pump', JSON.stringify({ value: 'ON', id: 'c1' }));
  const ack = await w.waitFor((m) => m.topic === 'tank1/cmd/pump/ack');
  assert.deepEqual(JSON.parse(ack.text), { id: 'c1', ok: true });
  assert.deepEqual(got, ['ON']);
  wc.publish('tank1/cmd/pump', JSON.stringify({ value: 'OFF', exp: now - 5, id: 'c2' }));
  const late = await w.waitFor((m) => m.topic === 'tank1/cmd/pump/ack' && m.text.includes('c2'));
  assert.deepEqual(JSON.parse(late.text), { id: 'c2', ok: false, error: 'expired before it arrived' });
  assert.deepEqual(got, ['ON']);
  assert.ok(logs.some((l) => l.includes('expired')));
  wc.publish('tank1/cmd/pump', '');
  wc.publish('tank1/cmd/pump', JSON.stringify({ value: 'OFF', exp: now + 60 }));
  wc.publish('tank1/cmd/valve', JSON.stringify({ value: 'OPEN', id: 'c3' }));
  const bad = await w.waitFor((m) => m.topic === 'tank1/cmd/valve/ack');
  assert.deepEqual(JSON.parse(bad.text), { id: 'c3', ok: false, error: 'valve stuck' });
  assert.deepEqual(got, ['ON', 'OFF']);
  await new Promise((res) => wc.end(true, {}, res));
  await pb.end();
  await w.end();
  await b.close();
});

test('sendCommand waits for the answer; an only-listen device can give it', async () => {
  const b = await startBroker();
  const device = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'lamp', listenOnly: true });
  device.command('power', (v) => { if (v === 'BAD') throw new Error('no power'); });
  const tool = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'tool', announce: false });
  try {
    await device.begin();
    await tool.begin();
    await new Promise((r) => setTimeout(r, 200)); // the device's subscription is in place
    const ok = await tool.sendCommand('lamp/cmd/power', 'ON', { waitMs: 3000, expiresIn: 30 });
    assert.deepEqual(ok, { sent: true, confirmed: true, ok: true, error: null });
    const no = await tool.sendCommand('lamp/cmd/power', 'BAD', { waitMs: 3000 });
    assert.equal(no.confirmed, true);
    assert.equal(no.ok, false);
    assert.equal(no.error, 'no power');
    const silent = await tool.sendCommand('nobody/cmd/power', 'ON', { waitMs: 400 });
    assert.deepEqual(silent, { sent: true, confirmed: false, ok: null, error: null });
  } finally {
    await device.end();
    await tool.end();
    await b.close();
  }
});

test('an only-listen device confirms through a broker that lets it answer only', async () => {
  const b = await startBroker({ role: 'sub' });
  const w = watcher(b.url, 'lamp/cmd/#');
  await w.ready;
  const device = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'lamp', listenOnly: true });
  let closes = 0;
  device.onStatus((s) => { if (s === 'waiting to retry') closes++; });
  device.command('power', () => {});
  await device.begin();
  const wc = mqtt.connect(b.url, { username: USER, password: PASS, clientId: 'watch-send' });
  await new Promise((res) => wc.on('connect', res));
  wc.publish('lamp/cmd/power', JSON.stringify({ value: 'ON', id: 'z1' }));
  const ack = await w.waitFor((m) => m.topic === 'lamp/cmd/power/ack');
  assert.deepEqual(JSON.parse(ack.text), { id: 'z1', ok: true });
  await new Promise((r) => setTimeout(r, 300));
  assert.equal(closes, 0);
  await new Promise((res) => wc.end(true, {}, res));
  await device.end();
  await w.end();
  await b.close();
});

test('the CLI sends a command with --expires and --wait', async () => {
  const b = await startBroker();
  const device = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'pump1' });
  device.command('pump', () => {});
  await device.begin();
  const w = watcher(b.url, 'pump1/cmd/pump');
  await w.ready;
  const r = await cli(['send', 'pump1/cmd/pump', 'OFF', '--expires', '600', '--wait', '5', '--url', b.url, '-u', USER, '-p', PASS]);
  assert.equal(r.code, 0, r.stderr);
  assert.match(r.stdout, /the device confirmed it/);
  const m = await w.waitFor((x) => x.topic === 'pump1/cmd/pump');
  const o = JSON.parse(m.text);
  assert.equal(o.value, 'OFF');
  assert.ok(o.exp > Date.now() / 1000 + 500 && /^c[0-9a-f]{12}$/.test(o.id));
  const none = await cli(['send', 'nobody/cmd/pump', 'OFF', '--wait', '1', '--url', b.url, '-u', USER, '-p', PASS]);
  assert.equal(none.code, 1);
  assert.match(none.stderr, /didn't confirm within 1 s/);
  const expOnly = await cli(['send', 'pump1/cmd/pump', 'ON', '--expires', '60', '--url', b.url, '-u', USER, '-p', PASS]);
  assert.equal(expOnly.code, 0, expOnly.stderr);
  assert.match(expOnly.stdout, /good for 60 s/);
  const badExp = await cli(['send', 'pump1/cmd/pump', 'ON', '--expires', '0', '-u', USER, '-p', PASS]);
  assert.equal(badExp.code, 2);
  await w.end();
  await device.end();
  await b.close();
});

test('simulate acts as a device: drifting readings, answered commands, events', async () => {
  const b = await startBroker();
  const { spawn } = require('node:child_process');
  const w = watcher(b.url, 'sim1/#');
  await w.ready;
  const p = spawn(process.execPath, [CLI, 'simulate', '--name', 'sim1', '--reading', 'level=0:100:%', '--reading', 'temp=20:35:C',
    '--every', '1', '--command', 'pump=ON,OFF', '--event', 'door=open,closed', '--event-every', '1', '--duration', '8',
    '--url', b.url, '-u', USER, '-p', PASS]);
  let out = '';
  let err = '';
  p.stdout.on('data', (d) => { out += d; });
  p.stderr.on('data', (d) => { err += d; });
  const exited = new Promise((res) => p.on('exit', res));
  try {
    const meta = JSON.parse((await w.waitFor((m) => m.topic === 'sim1/meta')).text);
    assert.deepEqual(meta.readings.map((r) => [r.name, r.min, r.max, r.unit]), [['level', 0, 100, '%'], ['temp', 20, 35, 'C']]);
    assert.deepEqual(meta.commands, [{ name: 'pump', options: ['ON', 'OFF'] }]);
    assert.deepEqual(meta.events, [{ name: 'door', values: ['open', 'closed'] }]);
    await w.waitFor((m) => m.topic === 'sim1/status' && m.text === 'online');
    const t = await w.waitFor((m) => m.topic === 'sim1/temp');
    const tv = JSON.parse(t.text).value;
    assert.ok(tv >= 20 && tv <= 35, `temp ${tv} inside its range`);
    const ev = await w.waitFor((m) => m.topic === 'sim1/door');
    assert.ok(['open', 'closed'].includes(ev.text));

    // A command it accepts is confirmed; one outside its values is refused with the reason.
    const app = new PulseBrokerClient(USER, PASS, { url: b.url, announce: false });
    await app.begin();
    const ok = await app.sendCommand('sim1/cmd/pump', 'ON', { waitMs: 3000 });
    assert.deepEqual([ok.confirmed, ok.ok], [true, true]);
    const no = await app.sendCommand('sim1/cmd/pump', 'PURPLE', { waitMs: 3000 });
    assert.deepEqual([no.confirmed, no.ok, no.error], [true, false, 'pump takes ON or OFF']);
    await app.end();

    assert.equal(await exited, 0, err);
    assert.match(err, /Simulating sim1: readings level, temp every 1 s; commands pump; events door/);
    assert.match(out, /sim1\/cmd\/pump  ON/);
    assert.match(out, /sim1\/cmd\/pump  PURPLE  \(refused\)/);
    await w.waitFor((m) => m.topic === 'sim1/status' && m.text === 'offline');
  } finally {
    p.kill('SIGINT');
    await w.end();
    await b.close();
  }

  const bad = await cli(['simulate', '--reading', 'level=100:0', '-u', USER, '-p', PASS]);
  assert.equal(bad.code, 2);
  assert.match(bad.stderr, /--reading level=100:0/);
});

test('examples: check-device exits 0 when confirmed, 1 when not', async () => {
  const b = await startBroker();
  const pump = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'pump1' });
  pump.command('pump', (v) => { if (v !== 'ON' && v !== 'OFF') throw new Error('pump takes ON or OFF'); });
  await pump.begin();
  const run = (args) => new Promise((resolve) => {
    execFile(process.execPath, [path.join(__dirname, '..', 'examples', 'check-device.js'), ...args],
      { env: { ...process.env, PULSEBROKER_URL: b.url, PULSEBROKER_USER: USER, PULSEBROKER_PASSWORD: PASS, WAIT_SECONDS: '2' }, timeout: 30000 },
      (err, stdout, stderr) => resolve({ code: err ? err.code : 0, stdout, stderr }));
  });
  try {
    const ok = await run(['pump1/cmd/pump', 'OFF']);
    assert.equal(ok.code, 0, ok.stdout + ok.stderr);
    assert.match(ok.stdout, /OK\s+confirmed\s+pump1\/cmd\/pump OFF/);
    const bad = await run(['pump1/cmd/pump', 'PURPLE', 'pump9/cmd/pump', 'ON']);
    assert.equal(bad.code, 1);
    assert.match(bad.stdout, /couldn't: pump takes ON or OFF/);
    assert.match(bad.stdout, /no answer within 2 s\s+pump9\/cmd\/pump ON/);
    assert.match(bad.stdout, /2 of 2 failed/);
    const usage = await run([]);
    assert.equal(usage.code, 2);
  } finally {
    await pump.end();
    await b.close();
  }
});

test('examples: backend-bridge keeps the latest, reacts to a high level, and takes commands over HTTP', async () => {
  const b = await startBroker();
  const { spawn } = require('node:child_process');
  const port = await new Promise((res) => {
    const s = net.createServer().listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => res(p)); });
  });
  const pumpCmds = [];
  const pump = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'pump1' });
  pump.command('pump', (v) => { pumpCmds.push(v); });
  await pump.begin();
  const bridge = spawn(process.execPath, [path.join(__dirname, '..', 'examples', 'backend-bridge.js')],
    { env: { ...process.env, PULSEBROKER_URL: b.url, PULSEBROKER_USER: USER, PULSEBROKER_PASSWORD: PASS, PORT: String(port) } });
  let out = '';
  bridge.stdout.on('data', (d) => { out += d; });
  bridge.stderr.on('data', (d) => { out += d; });
  const until = async (pred, ms = 8000) => {
    const end = Date.now() + ms;
    while (!pred() && Date.now() < end) await new Promise((r) => setTimeout(r, 25));
    assert.ok(pred(), out);
  };
  const tank = new PulseBrokerClient(USER, PASS, { url: b.url, name: 'tank1', announce: false });
  try {
    await until(() => /HTTP on port/.test(out));
    await tank.begin();
    await tank.send('level', 95);
    await until(() => /tank1 at 95: sent OFF to pump1\/cmd\/pump, confirmed/.test(out));
    assert.deepEqual(pumpCmds, ['OFF']);
    const latest = await (await fetch(`http://127.0.0.1:${port}/latest`)).json();
    assert.equal(latest['tank1/level'].value, '95');
    const r = await (await fetch(`http://127.0.0.1:${port}/command`, { method: 'POST', body: JSON.stringify({ topic: 'pump1/cmd/pump', value: 'ON' }) })).json();
    assert.deepEqual([r.sent, r.confirmed, r.ok], [true, true, true]);
    assert.deepEqual(pumpCmds, ['OFF', 'ON']);
  } finally {
    bridge.kill('SIGINT');
    await tank.end();
    await pump.end();
    await b.close();
  }
});
