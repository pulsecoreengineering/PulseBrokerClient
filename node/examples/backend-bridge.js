'use strict';
// Backend bridge: a company's own Node.js app that listens to its devices,
// reacts to what they send, and offers them to the rest of the company's
// systems over a small HTTP API. Here:
//   - every tank's level is kept as it arrives (+/level matches tank1/level, tank2/level ...)
//   - a level above 90 sends OFF to that tank's pump and waits for the pump to confirm
//   - GET  /latest   returns the newest value of every topic it heard, as JSON
//   - POST /command  {"topic":"pump1/cmd/pump","value":"ON"} sends a command and
//                    returns whether the device confirmed it
//
//   npm install pulsebroker-client
//   PULSEBROKER_USER=pb_your-login PULSEBROKER_PASSWORD='your-password' node backend-bridge.js
//
// The login needs the role Send and listen. Keep the HTTP port inside your own
// network, or put your usual sign-in in front of it.
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence.

const http = require('node:http');
const { PulseBrokerClient, validTopic } = require('pulsebroker-client');

const HTTP_PORT = Number(process.env.PORT || 3000);
const WATCH = (process.env.WATCH || '+/level,+/status').split(',');
const HIGH_LEVEL = Number(process.env.HIGH_LEVEL || 90);

const latest = {}; // topic -> { value, at }
const lastStop = {}; // tank -> ms, so one high level doesn't send OFF on every reading

const pb = new PulseBrokerClient(process.env.PULSEBROKER_USER, process.env.PULSEBROKER_PASSWORD, {
  url: process.env.PULSEBROKER_URL, announce: false, // an app, not a device
});

for (const filter of WATCH) {
  pb.on(filter, (value, topic) => {
    latest[topic] = { value, at: new Date().toISOString() };
    const [device, reading] = topic.split('/');
    if (reading === 'level' && Number(value) > HIGH_LEVEL) stopPump(device, Number(value));
  });
}

async function stopPump(tank, level) {
  if (Date.now() - (lastStop[tank] || 0) < 60000) return;
  lastStop[tank] = Date.now();
  const topic = `${tank.replace(/^tank/, 'pump')}/cmd/pump`; // tank1 -> pump1
  const r = await pb.sendCommand(topic, 'OFF', { expiresIn: 60, waitMs: 10000 });
  const said = !r.sent ? 'not sent' : !r.confirmed ? 'no answer' : r.ok ? 'confirmed' : `refused: ${r.error}`;
  console.log(`${tank} at ${level}: sent OFF to ${topic}, ${said}`);
}

function readBody(req) {
  return new Promise((resolve) => {
    let body = '';
    req.on('data', (d) => { if (body.length < 10000) body += d; });
    req.on('end', () => resolve(body));
  });
}

const server = http.createServer(async (req, res) => {
  const reply = (code, obj) => {
    res.writeHead(code, { 'content-type': 'application/json' });
    res.end(JSON.stringify(obj));
  };
  if (req.method === 'GET' && req.url === '/latest') return reply(200, latest);
  if (req.method === 'POST' && req.url === '/command') {
    let cmd;
    try { cmd = JSON.parse(await readBody(req)); } catch (e) { return reply(400, { error: 'send JSON' }); }
    if (!cmd || !validTopic(String(cmd.topic || '')) || cmd.value === undefined) return reply(400, { error: 'give topic and value' });
    const r = await pb.sendCommand(cmd.topic, String(cmd.value), { expiresIn: 60, waitMs: 10000 });
    return reply(r.sent ? 200 : 503, r);
  }
  reply(404, { error: 'GET /latest or POST /command' });
});

pb.onLog((line) => console.log(line));
pb.begin().then(() => {
  server.listen(HTTP_PORT, () => console.log(`Listening on ${WATCH.join(', ')}; HTTP on port ${HTTP_PORT}`));
});

process.on('SIGINT', async () => {
  server.close();
  await pb.end();
  process.exit(0);
});
