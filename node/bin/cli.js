#!/usr/bin/env node
'use strict';
// pulsebroker-client: send to and listen on PulseBroker from a computer.
//
//   npx pulsebroker-client send tank1/level 72 --user pb_xxx --password ...
//   npx pulsebroker-client listen 'tank1/#' --user pb_xxx --password ...
//   npx pulsebroker-client simulate --name tank1 --reading level=0:100:% --user pb_xxx --password ...
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.

const { PulseBrokerClient, VERSION, validTopic } = require('..');

const HELP = `pulsebroker-client ${VERSION} - talk to PulseBroker from a computer

Usage:
  pulsebroker-client send <topic> <value> --user <username> --password <password>
  pulsebroker-client listen <topic> [<topic>...] --user <username> --password <password>
  pulsebroker-client simulate [--reading ...] [--command ...] [--event ...] --user <username> --password <password>

  send     Sends one value. A number goes as {"value":72,"ts":...}, like a device's
           reading; anything else goes as plain text. --field level sends
           {"level":72} instead, for devices that use their own field name.
           --wait sends it as a command and waits for the device to confirm it
           (a device on PulseBrokerClient does so by itself).
  listen   Prints every message on the topics until you press Ctrl+C.
           + matches one level and # everything below, as in tank1/#.
  simulate Acts as a device until you press Ctrl+C: sends made-up readings that
           drift inside their range, answers its commands, and now and then sends
           an event. Build and test automations before the hardware arrives.
           With nothing given it sends level, 0 to 100 %, every 5 s.

Options:
  -u, --user <username>      the device username from the portal (pb_...)
  -p, --password <password>  its password; or set PULSEBROKER_PASSWORD instead
      --host <host>          default mqtt.pulsecoreengineering.com
      --port <port>          default 17513
      --url <url>            another broker, such as mqtt://localhost:1883
      --field <name>         (send) put the value in this JSON field, e.g. level
      --retain               (send) the broker keeps the value for new listeners
      --expires <seconds>    (send) the device skips it after this long; with
                             --retain the broker forgets it then too, so a device
                             that connects later never gets a stale command
      --wait [<seconds>]     (send) wait for the device to confirm, 10 s unless
                             given; the login needs to be allowed to listen
      --name <name>          (simulate) the device name, first part of its
                             topics; default: the username without pb_
      --reading <spec>       (simulate) name=min:max or name=min:max:unit, such
                             as level=0:100:% or temp=20:35:C; give it again for more
      --every <seconds>      (simulate) how often readings go, 5 unless given
      --command <spec>       (simulate) a command it answers: pump, or
                             pump=ON,OFF to refuse anything else
      --event <spec>         (simulate) an event it sends now and then, with
                             its values: door=open,closed
      --event-every <s>      (simulate) about how often an event goes, 30 unless given
      --duration <seconds>   (simulate) stop by itself after this long
  -h, --help                 this help
  -v, --version              the version

Examples:
  pulsebroker-client send tank1/level 72 -u pb_your-device -p 'your-password'
  pulsebroker-client send tank/level 72 --field level -u pb_your-device -p 'your-password'
  pulsebroker-client send pump1/cmd/pump OFF -u pb_your-device -p 'your-password'
  pulsebroker-client send pump1/cmd/pump OFF --retain --expires 600 --wait -u pb_your-device -p 'your-password'
  pulsebroker-client listen 'tank1/#' -u pb_your-device -p 'your-password'
  pulsebroker-client simulate --name tank1 --reading level=0:100:% --reading temp=20:35:C --command pump=ON,OFF --event door=open,closed -u pb_your-device -p 'your-password'
`;

function parse(argv) {
  const out = { _: [], retain: false, readings: [], commands: [], events: [] };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    const next = () => {
      if (i + 1 >= argv.length) throw new Error(`${a} needs a value`);
      return argv[++i];
    };
    if (a === '-h' || a === '--help') out.help = true;
    else if (a === '-v' || a === '--version') out.version = true;
    else if (a === '-u' || a === '--user') out.user = next();
    else if (a === '-p' || a === '--password') out.password = next();
    else if (a === '--host') out.host = next();
    else if (a === '--port') out.port = Number(next());
    else if (a === '--url') out.url = next();
    else if (a === '--retain') out.retain = true;
    else if (a === '--field') out.field = next();
    else if (a === '--expires') out.expires = Number(next());
    else if (a === '--name') out.name = next();
    else if (a === '--reading') out.readings.push(next());
    else if (a === '--command') out.commands.push(next());
    else if (a === '--event') out.events.push(next());
    else if (a === '--every') out.every = Number(next());
    else if (a === '--event-every') out.eventEvery = Number(next());
    else if (a === '--duration') out.duration = Number(next());
    else if (a === '--wait') {
      // --wait, or --wait 30
      out.wait = 10;
      if (i + 1 < argv.length && /^\d+(\.\d+)?$/.test(argv[i + 1])) out.wait = Number(argv[++i]);
    }
    else if (a.startsWith('-') && a !== '-') throw new Error(`unknown option ${a}`);
    else out._.push(a);
  }
  return out;
}

function fail(msg) {
  process.stderr.write(`${msg}\n\nRun pulsebroker-client --help for how to use it.\n`);
  process.exit(2);
}

async function main() {
  let args;
  try {
    args = parse(process.argv.slice(2));
  } catch (e) {
    return fail(e.message);
  }
  if (args.version) return void process.stdout.write(`${VERSION}\n`);
  const [cmd, ...rest] = args._;
  if (args.help || !cmd) return void process.stdout.write(HELP);
  if (cmd !== 'send' && cmd !== 'listen' && cmd !== 'simulate') return fail(`unknown command ${cmd}`);

  const user = args.user || process.env.PULSEBROKER_USER;
  const password = args.password || process.env.PULSEBROKER_PASSWORD;
  if (!user || !password) return fail('Give the device username and password: --user pb_... --password ...');
  if (args.port !== undefined && !(args.port > 0 && args.port < 65536)) return fail('--port must be a port number');

  if (cmd === 'simulate') return simulate(args, user, password);

  // A computer is not a device: no online/offline status or self-description from the CLI.
  const pb = new PulseBrokerClient(user, password, { host: args.host, port: args.port, url: args.url, announce: false });
  let refused = false;
  pb.onStatus((s) => { if (s.startsWith('login refused')) refused = true; });

  if (cmd === 'send') {
    if (rest.length !== 2) return fail('send needs a topic and a value: send tank1/level 72');
    const [topic, raw] = rest;
    if (!validTopic(topic)) return fail(`"${topic}" is not a topic you can send to (no +, # or $, no empty levels)`);
    let value = raw.trim() !== '' && Number.isFinite(Number(raw)) ? Number(raw) : raw;
    if (args.field !== undefined) {
      if (!/^[A-Za-z0-9_.-]{1,40}$/.test(args.field)) return fail('--field takes a simple name, such as level');
      value = JSON.stringify({ [args.field]: value });   // {"level":72}: a text message, sent as it is
    }
    if (args.expires !== undefined && !(args.expires > 0 && args.expires <= 7 * 86400)) return fail('--expires takes seconds, up to 7 days (604800)');
    if (args.wait !== undefined && !(args.wait > 0 && args.wait <= 600)) return fail('--wait takes seconds, up to 600');
    const online = await connectOrGiveUp(pb, () => refused);
    if (!online) process.exit(1);
    if (args.expires !== undefined || args.wait !== undefined) {
      if (args.wait) process.stderr.write(`Waiting up to ${args.wait} s for the device to confirm...\n`);
      const r = await pb.sendCommand(topic, value, { retain: args.retain, expiresIn: args.expires || 0, waitMs: (args.wait || 0) * 1000 });
      await pb.end();
      if (!r.sent) {
        process.stderr.write(`Could not send to ${topic}.\n`);
        process.exit(1);
      }
      const shown = typeof value === 'number' || args.field !== undefined ? value : JSON.stringify(value);
      if (r.confirmed === null) return void process.stdout.write(`Sent ${shown} to ${topic}${args.expires ? `, good for ${args.expires} s` : ''}\n`);
      if (!r.confirmed) {
        process.stderr.write(`Sent ${shown} to ${topic}, but the device didn't confirm within ${args.wait} s.\n`);
        process.exit(1);
      }
      if (!r.ok) {
        process.stderr.write(`Sent ${shown} to ${topic}; the device said it couldn't: ${r.error}\n`);
        process.exit(1);
      }
      process.stdout.write(`Sent ${shown} to ${topic}; the device confirmed it.\n`);
      return;
    }
    const ok = await pb.send(topic, value, { retain: args.retain });
    await pb.end();
    if (!ok) {
      process.stderr.write(`Could not send to ${topic}.\n`);
      process.exit(1);
    }
    process.stdout.write(`Sent ${typeof value === 'number' || args.field !== undefined ? value : JSON.stringify(value)} to ${topic}\n`);
    return;
  }

  // listen
  if (!rest.length) return fail('listen needs a topic: listen tank1/level, or tank1/# for everything under tank1');
  for (const t of rest) {
    if (!validTopic(t, { wildcards: true })) return fail(`"${t}" is not a topic you can listen to`);
    pb.on(t, (value, topic) => {
      const time = new Date().toLocaleTimeString();
      process.stdout.write(`${time}  ${topic}  ${value}\n`);
    });
  }
  pb.onStatus((s) => {
    if (s === 'online') process.stderr.write(`Listening on ${rest.join(', ')}. Press Ctrl+C to stop.\n`);
    else if (s === 'waiting to retry') process.stderr.write('Connection lost; trying again.\n');
  });
  const online = await connectOrGiveUp(pb, () => refused);
  if (!online) process.exit(1);
  process.on('SIGINT', async () => {
    await pb.end();
    process.exit(0);
  });
}

const NAME_RE = /^[A-Za-z0-9_.-]{1,23}$/;
const stamp = () => new Date().toLocaleTimeString();

/** level=0:100:% -> { name, min, max, unit } */
function parseReading(spec) {
  const m = /^([^=]+)=(-?\d+(?:\.\d+)?):(-?\d+(?:\.\d+)?)(?::(.{1,7}))?$/.exec(spec);
  if (!m || !NAME_RE.test(m[1])) return null;
  const r = { name: m[1], min: Number(m[2]), max: Number(m[3]), unit: m[4] || '' };
  return r.min < r.max ? r : null;
}

/** pump=ON,OFF -> { name, values } (values may be empty) */
function parseNamed(spec) {
  const [name, list] = spec.split('=', 2);
  if (!NAME_RE.test(name || '')) return null;
  const values = list === undefined ? [] : list.split(',').map((v) => v.trim()).filter(Boolean);
  if (list !== undefined && (!values.length || values.some((v) => !/^[A-Za-z0-9_.-]{1,40}$/.test(v)))) return null;
  return { name, values };
}

/** A made-up reading that drifts inside its range, one tenth of the range per step at most. */
function drifter({ min, max }) {
  const span = max - min;
  let v = min + span * (0.25 + Math.random() * 0.5);
  return () => {
    v += (Math.random() - 0.5) * span * 0.1;
    v = Math.min(max, Math.max(min, v));
    return Math.round(v * 10) / 10;
  };
}

async function simulate(args, user, password) {
  const readings = (args.readings.length ? args.readings : ['level=0:100:%']).map((spec) => [spec, parseReading(spec)]);
  for (const [spec, r] of readings) if (!r) return fail(`--reading ${spec}: give name=min:max or name=min:max:unit, such as level=0:100:%`);
  const commands = args.commands.map((spec) => [spec, parseNamed(spec)]);
  for (const [spec, c] of commands) if (!c) return fail(`--command ${spec}: give a name, or name=ON,OFF`);
  const events = args.events.map((spec) => [spec, parseNamed(spec)]);
  for (const [spec, e] of events) if (!e || !e.values.length) return fail(`--event ${spec}: give name=value,value, such as door=open,closed`);
  const every = args.every === undefined ? 5 : args.every;
  if (!(every >= 1 && every <= 86400)) return fail('--every takes seconds, 1 or more');
  const eventEvery = args.eventEvery === undefined ? 30 : args.eventEvery;
  if (!(eventEvery >= 1 && eventEvery <= 86400)) return fail('--event-every takes seconds, 1 or more');
  if (args.duration !== undefined && !(args.duration > 0)) return fail('--duration takes seconds');
  if (args.name !== undefined && !NAME_RE.test(args.name)) return fail('--name takes a simple name, such as tank1');

  const pb = new PulseBrokerClient(user, password, { host: args.host, port: args.port, url: args.url, name: args.name });
  const name = pb.name();
  for (const [, r] of readings) {
    const next = drifter(r);
    const ref = pb.reading(r.name, () => {
      const v = next();
      process.stdout.write(`${stamp()}  ${name}/${r.name}  ${v}${r.unit ? ` ${r.unit}` : ''}\n`);
      return v;
    }, every * 1000);
    if (r.unit) ref.unit(r.unit);
    ref.range(r.min, r.max);
  }
  for (const [, c] of commands) {
    pb.command(c.name, (value) => {
      const okValue = !c.values.length || c.values.includes(value);
      process.stdout.write(`${stamp()}  ${name}/cmd/${c.name}  ${value}${okValue ? '' : '  (refused)'}\n`);
      if (!okValue) throw new Error(`${c.name} takes ${c.values.join(' or ')}`);
    }).options(...c.values);
  }
  for (const [, e] of events) pb.event(e.name, ...e.values);
  if (pb.configErrors()) return fail('Those names clash; give each reading, command and event its own name.');
  if (readings.length / every > 5) process.stderr.write('Note: that is more than 5 readings a second, the Free plan\'s limit; some will queue.\n');

  let refused = false;
  pb.onStatus((s) => {
    if (s.startsWith('login refused')) refused = true;
    else if (s === 'waiting to retry') process.stderr.write('Connection lost; trying again.\n');
  });
  pb.onLog((line) => { if (/closed the connection|refused to let|handler failed/.test(line)) process.stderr.write(`${line}\n`); });
  const online = await connectOrGiveUp(pb, () => refused);
  if (!online) process.exit(1);
  const parts = [`readings ${readings.map(([, r]) => r.name).join(', ')} every ${every} s`];
  if (commands.length) parts.push(`commands ${commands.map(([, c]) => c.name).join(', ')}`);
  if (events.length) parts.push(`events ${events.map(([, e]) => e.name).join(', ')}`);
  process.stderr.write(`Simulating ${name}: ${parts.join('; ')}. Press Ctrl+C to stop.\n`);

  let eventTimer = null;
  if (events.length) {
    const fire = () => {
      const [, e] = events[Math.floor(Math.random() * events.length)];
      const value = e.values[Math.floor(Math.random() * e.values.length)];
      pb.send(e.name, value).then((ok) => process.stdout.write(`${stamp()}  ${name}/${e.name}  ${value}${ok ? '' : '  (not sent)'}\n`));
      // About every eventEvery seconds, not like clockwork.
      eventTimer = setTimeout(fire, eventEvery * 1000 * (0.5 + Math.random()));
    };
    eventTimer = setTimeout(fire, eventEvery * 1000 * (0.5 + Math.random()));
  }
  const stop = async () => {
    clearTimeout(eventTimer);
    await pb.end();
    process.exit(0);
  };
  process.on('SIGINT', stop);
  if (args.duration) setTimeout(stop, args.duration * 1000);
}

/** Waits up to 20 s for the first connection, and stops early on a refused login. */
function connectOrGiveUp(pb, isRefused) {
  return new Promise((resolve) => {
    const give = (msg) => {
      clearTimeout(timer);
      process.stderr.write(`${msg}\n`);
      pb.end().then(() => resolve(false));
    };
    const timer = setTimeout(() => give('Could not reach PulseBroker within 20 seconds. Check the address and your internet connection.'), 20000);
    pb.onStatus((s) => {
      if (isRefused()) give('PulseBroker refused the login. Check the device username and password in the portal.');
      else if (s === 'online') {
        clearTimeout(timer);
        resolve(true);
      }
    });
    pb.begin();
  });
}

main().catch((e) => {
  process.stderr.write(`${e.message}\n`);
  process.exit(1);
});
