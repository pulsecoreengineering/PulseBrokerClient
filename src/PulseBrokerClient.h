// PulseBrokerClient - connect a device to PulseBroker with a few lines of setup.
//
//   PulseBrokerClient pb("pb_xxxxxxxxxxxxxxxx", "device-password");
//   pb.wifi("MyWiFi", "wifi-password");
//   pb.name("tank1");
//   pb.reading("level", readLevel, 2000).unit("%").range(0, 100);
//   pb.command("pump", onPump).options("ON", "OFF");
//   pb.begin();
//   ...and pb.loop() in loop().
//
// The library connects over TLS, reconnects with backoff, names topics
// (tank1/level, tank1/cmd/pump), tells the broker when the device goes
// offline, keeps readings through short outages, and describes the device
// so the portal can offer its readings and commands by name.
//
// More readings, commands or buffer space:
//   pbc::Esp32Client<16, 8, 128> pb(...);   // ESP32: readings, commands, buffered readings
//   pbc::PicoWClient<16, 8, 128> pb(...);   // Pico W: the same
//   pbc::Stm32EthClient<16, 8, 128> pb(...); // STM32 with W5500: the same
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.
#ifndef PULSEBROKERCLIENT_H
#define PULSEBROKERCLIENT_H

#include "pbc/Core.h"

#if defined(ARDUINO_ARCH_ESP32) || defined(ESP32)
#include "pbc/Esp32Transport.h"
typedef pbc::Esp32Client<> PulseBrokerClient;
#elif defined(ARDUINO_ARCH_RP2040)
#include "pbc/PicoWTransport.h"
typedef pbc::PicoWClient<> PulseBrokerClient;
#elif defined(ARDUINO_ARCH_STM32)
#include "pbc/Stm32EthTransport.h"
typedef pbc::Stm32EthClient<> PulseBrokerClient;
#else
#error "PulseBrokerClient supports ESP32, Raspberry Pi Pico W and STM32 with W5500 Ethernet in this version."
#endif

#endif
