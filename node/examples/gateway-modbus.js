'use strict';
// Gateway: read a Modbus meter, PLC or drive and forward it to PulseBroker, and
// switch a coil from a PulseBroker automation. Runs on a Raspberry Pi (or any
// computer) next to the Modbus gear.
//
//   npm install pulsebroker-client modbus-serial
//   PULSEBROKER_USER=pb_your-device PULSEBROKER_PASSWORD='your-password' node gateway-modbus.js
//
// Topics: tank1/level, tank1/flow, tank1/temp every few seconds; tank1/cmd/pump
// (ON or OFF) writes coil 0 and is confirmed once the write succeeded.
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence.

const ModbusRTU = require('modbus-serial');
const { PulseBrokerClient } = require('pulsebroker-client');

// --- where the Modbus gear is ---------------------------------------------------
// Modbus TCP (an Ethernet meter, PLC or gateway):
const MODBUS = { tcp: process.env.MODBUS_HOST || '192.168.1.50', port: Number(process.env.MODBUS_PORT || 502) };
// Modbus RTU over an RS-485 USB adapter instead:
// const MODBUS = { rtu: '/dev/ttyUSB0', baudRate: 9600 };
const UNIT_ID = Number(process.env.MODBUS_UNIT || 1);

// --- what to read -----------------------------------------------------------------
// Holding registers, each one 16-bit word, scaled into real units.
const READINGS = [
  { name: 'level', address: 0, scale: 0.1, unit: '%', every: 5000 },
  { name: 'flow', address: 1, scale: 0.01, unit: 'm3/h', every: 5000 },
  { name: 'temp', address: 2, scale: 0.1, unit: 'C', every: 10000, signed: true },
];
const PUMP_COIL = 0; // the coil tank1/cmd/pump switches

// --- Modbus, one request at a time, reconnecting when the link drops ----------------
const modbus = new ModbusRTU();
let queue = Promise.resolve();

async function ensureOpen() {
  if (modbus.isOpen) return;
  if (MODBUS.rtu) await modbus.connectRTUBuffered(MODBUS.rtu, { baudRate: MODBUS.baudRate });
  else await modbus.connectTCP(MODBUS.tcp, { port: MODBUS.port });
  modbus.setID(UNIT_ID);
  modbus.setTimeout(2000);
  console.log(`Modbus connected (${MODBUS.rtu || `${MODBUS.tcp}:${MODBUS.port}`}, unit ${UNIT_ID})`);
}

/** Runs fn with the Modbus link open; a failure closes it so the next call reconnects. */
function withModbus(fn) {
  const run = queue.then(async () => {
    try {
      await ensureOpen();
      return await fn();
    } catch (e) {
      if (modbus.isOpen) modbus.close(() => {});
      throw e;
    }
  });
  queue = run.catch(() => {});
  return run;
}

async function readRegister({ address, scale, signed }) {
  const r = await withModbus(() => modbus.readHoldingRegisters(address, 1));
  let v = r.data[0];
  if (signed && v > 32767) v -= 65536;
  return Math.round(v * scale * 1000) / 1000;
}

// --- PulseBroker ------------------------------------------------------------------
const pb = new PulseBrokerClient(process.env.PULSEBROKER_USER, process.env.PULSEBROKER_PASSWORD, {
  name: process.env.DEVICE_NAME || 'tank1',
  url: process.env.PULSEBROKER_URL, // leave unset for PulseBroker's own address
});

for (const r of READINGS) {
  // A failed read is logged and skipped; readings taken while PulseBroker is
  // unreachable wait in the library's buffer and go out with their own times.
  pb.reading(r.name, () => readRegister(r), r.every).unit(r.unit);
}

pb.command('pump', async (value) => {
  if (value !== 'ON' && value !== 'OFF') throw new Error('pump takes ON or OFF');
  await withModbus(() => modbus.writeCoil(PUMP_COIL, value === 'ON'));
  console.log(`Pump ${value}`);
}).options('ON', 'OFF');

pb.onLog((line) => console.log(line));
pb.begin();

process.on('SIGINT', async () => {
  await pb.end();
  if (modbus.isOpen) modbus.close(() => {});
  process.exit(0);
});
