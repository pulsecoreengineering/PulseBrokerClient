#!/usr/bin/env node
'use strict';
// pulsebroker-client: send to and listen on PulseBroker from a computer.
//
//   npx pulsebroker-client send tank1/level 72 --user pb_xxx --password ...
//   npx pulsebroker-client listen 'tank1/#' --user pb_xxx --password ...
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.

const { PulseBrokerClient, VERSION, validTopic } = require('..');

const HELP = `pulsebroker-client ${VERSION} - talk to PulseBroker from a computer

Usage:
  pulsebroker-client send <topic> <value> --user <username> --password <password>
  pulsebroker-client listen <topic> [<topic>...] --user <username> --password <password>

  send     Sends one value. A number goes as {"value":72,"ts":...}, like a device's
           reading; anything else goes as plain text. --field level sends
           {"level":72} instead, for devices that use their own field name.
  listen   Prints every message on the topics until you press Ctrl+C.
           + matches one level and # everything below, as in tank1/#.

Options:
  -u, --user <username>      the device username from the portal (pb_...)
  -p, --password <password>  its password; or set PULSEBROKER_PASSWORD instead
      --host <host>          default mqtt.pulsecoreengineering.com
      --port <port>          default 17513
      --url <url>            another broker, such as mqtt://localhost:1883
      --field <name>         (send) put the value in this JSON field, e.g. level
      --retain               (send) the broker keeps the value for new listeners
  -h, --help                 this help
  -v, --version              the version

Examples:
  pulsebroker-client send tank1/level 72 -u pb_5111cbd162612de0 -p 'device-password'
  pulsebroker-client send tank/level 72 --field level -u pb_5111cbd162612de0 -p 'device-password'
  pulsebroker-client send pump1/cmd/pump OFF -u pb_5111cbd162612de0 -p 'device-password'
  pulsebroker-client listen 'tank1/#' -u pb_5111cbd162612de0 -p 'device-password'
`;

function parse(argv) {
  const out = { _: [], retain: false };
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
  if (cmd !== 'send' && cmd !== 'listen') return fail(`unknown command ${cmd}`);

  const user = args.user || process.env.PULSEBROKER_USER;
  const password = args.password || process.env.PULSEBROKER_PASSWORD;
  if (!user || !password) return fail('Give the device username and password: --user pb_... --password ...');
  if (args.port !== undefined && !(args.port > 0 && args.port < 65536)) return fail('--port must be a port number');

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
    const online = await connectOrGiveUp(pb, () => refused);
    if (!online) process.exit(1);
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
