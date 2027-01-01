'use strict';
// Check that devices answer their commands, for a script, a cron job or CI.
// Each command is sent asking for a confirmation; the script prints what each
// device said and exits 0 when all confirmed, 1 when any didn't, 2 when it
// couldn't reach PulseBroker.
//
//   npm install pulsebroker-client
//   PULSEBROKER_USER=pb_your-login PULSEBROKER_PASSWORD='your-password' \
//     node check-device.js pump1/cmd/pump OFF valve2/cmd/valve CLOSE
//
// The login needs a role that may both send and listen (Send and listen), to
// hear the answers. Devices on PulseBrokerClient answer by themselves.
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence.

const { PulseBrokerClient, validTopic } = require('pulsebroker-client');

const WAIT_S = Number(process.env.WAIT_SECONDS || 10);

async function main(argv) {
  const pairs = [];
  for (let i = 0; i < argv.length; i += 2) pairs.push([argv[i], argv[i + 1]]);
  if (!pairs.length || pairs.some(([t, v]) => !validTopic(t || '') || v === undefined)) {
    console.error('Give topic and value pairs: node check-device.js pump1/cmd/pump OFF [more pairs]');
    return 2;
  }
  // A checker isn't a device: no online status or description of its own.
  const pb = new PulseBrokerClient(process.env.PULSEBROKER_USER, process.env.PULSEBROKER_PASSWORD, {
    url: process.env.PULSEBROKER_URL, announce: false,
  });
  const online = await Promise.race([pb.begin().then(() => true), new Promise((r) => setTimeout(() => r(false), 20000))]);
  if (!online) {
    console.error(`Could not reach PulseBroker: ${pb.status()}`);
    await pb.end();
    return 2;
  }
  let failed = 0;
  for (const [topic, value] of pairs) {
    const r = await pb.sendCommand(topic, value, { waitMs: WAIT_S * 1000 });
    let line;
    if (!r.sent) line = 'FAIL  not sent';
    else if (!r.confirmed) line = `FAIL  no answer within ${WAIT_S} s`;
    else if (!r.ok) line = `FAIL  the device couldn't: ${r.error}`;
    else line = 'OK    confirmed';
    if (!line.startsWith('OK')) failed++;
    console.log(`${line.padEnd(40)}  ${topic} ${value}`);
  }
  await pb.end();
  console.log(failed ? `${failed} of ${pairs.length} failed` : `All ${pairs.length} confirmed`);
  return failed ? 1 : 0;
}

main(process.argv.slice(2)).then((code) => process.exit(code), (e) => {
  console.error(e.message);
  process.exit(2);
});
