'use strict';
// Gateway: forward what a serial device prints (a scale, a sensor board, an old
// controller) to PulseBroker, and pass commands back to it. Runs on a Raspberry
// Pi or any computer with the device on a USB serial port.
//
//   npm install pulsebroker-client serialport @serialport/parser-readline
//   PULSEBROKER_USER=pb_your-device PULSEBROKER_PASSWORD='your-password' node gateway-serial.js
//
// The device prints one reading a line, as name=value or name:value (or a JSON
// object such as {"weight":12.4,"temp":21}). Each value goes to PulseBroker as
// scale1/<name>. A command sent to scale1/cmd/tare is written to the port as
// "tare=<value>" and a newline.
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence.

const { SerialPort } = require('serialport');
const { ReadlineParser } = require('@serialport/parser-readline');
const { PulseBrokerClient } = require('pulsebroker-client');

const PORT = process.env.SERIAL_PORT || '/dev/ttyUSB0'; // COM3 and the like on Windows
const BAUD = Number(process.env.SERIAL_BAUD || 9600);
// The readings the device prints, how often to forward the latest, and their units.
const READINGS = [
  { name: 'weight', every: 2000, unit: 'kg' },
  { name: 'temp', every: 10000, unit: 'C' },
];
const COMMANDS = ['tare'];

const latest = new Map();

/** "weight=12.4", "weight: 12.4" or {"weight":12.4} -> [[name, number], ...] */
function parseLine(line) {
  const text = line.trim();
  if (text.startsWith('{')) {
    try {
      return Object.entries(JSON.parse(text)).filter(([, v]) => typeof v === 'number');
    } catch (e) {
      return [];
    }
  }
  const m = /^([A-Za-z0-9_.-]+)\s*[=:]\s*(-?\d+(?:\.\d+)?)$/.exec(text);
  return m ? [[m[1], Number(m[2])]] : [];
}

const pb = new PulseBrokerClient(process.env.PULSEBROKER_USER, process.env.PULSEBROKER_PASSWORD, {
  name: process.env.DEVICE_NAME || 'scale1',
  url: process.env.PULSEBROKER_URL,
});

// Each reading sends the newest value the port gave, and nothing until the first.
for (const r of READINGS) pb.reading(r.name, () => latest.get(r.name), r.every).unit(r.unit);

// Opens the port, and again 5 s after it fails or closes (a cable pulled, a device restarted).
let stopping = false;
const port = new SerialPort({ path: PORT, baudRate: BAUD, autoOpen: false });
function openPort() {
  port.open((err) => {
    if (!err) return console.log(`Serial port ${PORT} open at ${BAUD} baud`);
    console.error(`Serial port ${PORT}: ${err.message}; trying again in 5 s`);
    setTimeout(openPort, 5000);
  });
}
port.on('close', () => {
  if (stopping) return;
  console.error(`Serial port ${PORT} closed; trying again in 5 s`);
  setTimeout(openPort, 5000);
});
port.on('error', (e) => console.error(`Serial port ${PORT}: ${e.message}`));
port.pipe(new ReadlineParser({ delimiter: '\n' })).on('data', (line) => {
  for (const [name, value] of parseLine(line)) latest.set(name, value);
});
openPort();

for (const c of COMMANDS) {
  pb.command(c, (value) => new Promise((resolve, reject) => {
    if (!port.isOpen) return reject(new Error('serial port is not open'));
    port.write(`${c}=${value}\n`, (err) => (err ? reject(err) : port.drain((e) => (e ? reject(e) : resolve()))));
  }));
}

pb.onLog((line) => console.log(line));
pb.begin();

process.on('SIGINT', async () => {
  stopping = true;
  await pb.end();
  if (port.isOpen) port.close(() => process.exit(0));
  else process.exit(0);
});

