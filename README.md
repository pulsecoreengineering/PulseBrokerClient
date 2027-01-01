# PulseBrokerClient

Connect a device to [PulseBroker](https://mqtt.pulsecoreengineering.com) by declaring its readings and commands. The library handles the network, TLS, reconnecting, topic names, offline buffering and send limits. Made by PulseCore Engineering. MIT licence.

## Supported boards

| Board | Network | Status |
| --- | --- | --- |
| ESP32 (any with WiFi) | WiFi | Supported. Tested in the PulseMIRA simulator against the live broker; not yet on a real board. |
| Raspberry Pi Pico W, Pico 2 W | WiFi | Supported. Built and run in the PulseMIRA simulator (no network there); not yet on a real board. |
| STM32 F4 with a W5500 Ethernet module | Ethernet | Supported. Compiles for the BlackPill F411 and F407 boards; not yet run on a real board. |
| Node.js 18+ (PCs, servers, gateways) | Any | Supported, in [node](node). Tested against a local Aedes broker; not yet against the live broker. |

Needs: PubSubClient. ESP32 uses the Espressif ESP32 core; Pico W uses the Raspberry Pi Pico core (arduino-pico), with the **W** board selected. STM32 uses STMicroelectronics' STM32 core and also needs the Ethernet and ArduinoBearSSL libraries.

## ESP32 example

A tank level sensor and a pump relay.

```cpp
#include <PulseBrokerClient.h>

const int LEVEL_PIN = 34;   // level sensor (analog)
const int PUMP_PIN = 26;    // pump relay

PulseBrokerClient pb("pb_xxxxxxxxxxxxxxxx", "device-password");   // from Add device in the portal

float readLevel() { return analogRead(LEVEL_PIN) * 100.0f / 4095.0f; }   // 0 to 100 %
void onPump(const char* value) { digitalWrite(PUMP_PIN, strcmp(value, "ON") == 0); }

void setup() {
  pinMode(PUMP_PIN, OUTPUT);
  pb.wifi("YOUR_WIFI", "YOUR_WIFI_PASSWORD");
  pb.name("tank1");                                               // topics start with tank1/
  pb.reading("level", readLevel, 2000).unit("%").range(0, 100);   // tank1/level every 2 s
  pb.command("pump", onPump).options("ON", "OFF");                 // listens on tank1/cmd/pump
  pb.begin();
}

void loop() { pb.loop(); }
```

## Pico W example

The same sketch; only the pins and the ADC range change.

```cpp
#include <PulseBrokerClient.h>

const int LEVEL_PIN = 26;   // GP26 (A0), level sensor
const int PUMP_PIN = 15;    // GP15, pump relay

PulseBrokerClient pb("pb_xxxxxxxxxxxxxxxx", "device-password");

float readLevel() { return analogRead(LEVEL_PIN) * 100.0f / 1023.0f; }   // 10-bit ADC
void onPump(const char* value) { digitalWrite(PUMP_PIN, strcmp(value, "ON") == 0); }

void setup() {
  pinMode(PUMP_PIN, OUTPUT);
  pb.wifi("YOUR_WIFI", "YOUR_WIFI_PASSWORD");
  pb.name("tank1");
  pb.reading("level", readLevel, 2000).unit("%").range(0, 100);
  pb.command("pump", onPump).options("ON", "OFF");
  pb.begin();
}

void loop() { pb.loop(); }
```

## STM32 example

A W5500 module on SPI1 (SCK PA5, MISO PA6, MOSI PA7) with its CS on PA4. There is no WiFi; `ethernet()` names the CS pin.

```cpp
#include <PulseBrokerClient.h>

const int LEVEL_PIN = PA0;    // level sensor (analog)
const int PUMP_PIN = PB0;     // pump relay
const int ETH_CS_PIN = PA4;   // W5500 chip select

PulseBrokerClient pb("pb_xxxxxxxxxxxxxxxx", "device-password");

float readLevel() { return analogRead(LEVEL_PIN) * 100.0f / 1023.0f; }   // 10-bit ADC
void onPump(const char* value) { digitalWrite(PUMP_PIN, strcmp(value, "ON") == 0); }

void setup() {
  pinMode(PUMP_PIN, OUTPUT);
  pb.ethernet(ETH_CS_PIN);
  pb.name("tank1");
  pb.reading("level", readLevel, 2000).unit("%").range(0, 100);
  pb.command("pump", onPump).options("ON", "OFF");
  pb.begin();
}

void loop() { pb.loop(); }
```

The address comes from DHCP and the MAC address from the chip's unique ID (`mac()` sets your own). TLS uses BearSSL with about 17 KB of buffers; a sketch takes about 105 KB of flash and 31 KB of RAM on an F411. Randomness for TLS comes from the chip's random generator where it has one, mixed with ADC noise and timing; `entropy(fn)` adds a better source, such as a secure element.

More in [examples](examples): **TankLevel**, **PumpCommand** and **DoorEvent** each pick the right pins for ESP32, Pico W or STM32 by themselves. **BenchTest** tries every feature on a bare ESP32 with nothing wired.

## From a computer

The Node.js package, `pulsebroker-client`, has the same calls for your own code, plus a command to test the broker with nothing to set up:

```sh
npx pulsebroker-client send tank1/level 72 --user pb_xxxxxxxxxxxxxxxx --password 'device-password'
npx pulsebroker-client listen 'tank1/#' --user pb_xxxxxxxxxxxxxxxx --password 'device-password'
npx pulsebroker-client simulate --name tank1 --reading level=0:100:% --command pump=ON,OFF --user pb_xxxxxxxxxxxxxxxx --password 'device-password'
```

`simulate` acts as a device with made-up readings, so automations can be built before the hardware arrives. The package also has examples for a Raspberry Pi gateway to Modbus or serial gear, a script that checks devices answer their commands, and a company's own app that listens and reacts. See [node/README.md](node/README.md). Any MQTT client, Mosquitto's included, works with PulseBroker too.

## What it does for you

- **TLS** with Let's Encrypt's root certificates bundled, so the broker's certificate renewals never break a device.
- **Reconnects** with backoff from 1 s to 60 s, at least 30 s after a refused login. If the broker cuts the device off right after sign-in, it keeps backing off and logs a hint to check the device's role.
- **Online status:** `tank1/status` is `online` while connected and `offline` (retained) when the device drops.
- **Offline buffer:** readings taken while offline (64 by default) go out oldest first after reconnecting, with their original time.
- **Send limit:** at most 5 messages a second by default, the Free plan's limit. `maxRate()` raises it.
- **Self-description:** `tank1/meta` lists readings, units and command options, so the portal offers them by name.

A device whose role is Only send can't receive commands: the broker refuses them without an error the board can see, so leave commands out of its sketch.

Readings arrive as `{"value":72.5,"ts":1798683255}`. Command handlers get the value as text, such as `ON`.

**Commands that expire or want an answer.** A command can come as `{"value":"OFF","exp":1798800000,"id":"a1b2c3"}`, as a PulseBroker automation sends it when set to keep it for an offline device or to ask for a confirmation. The library skips a command whose `exp` (Unix seconds) has passed, once the board's clock is known, so a late command is never acted on. With an `id`, it answers on the same topic with `/ack` added, such as `tank1/cmd/pump/ack`: `{"id":"a1b2c3","ok":true}` after the handler runs. Call `pb.commandFailed("valve stuck")` inside the handler when the device couldn't do it, and the answer says so instead. An empty command (a kept one being cleared) runs nothing. A device set to Only listen still sends these answers; the broker allows that one message.

## Calls

| Call | What it does |
| --- | --- |
| `wifi(ssid, pass)` | WiFi network to join (ESP32, Pico W). |
| `ethernet(csPin)` | Ethernet module's CS pin (STM32). |
| `name("tank1")` | First part of every topic. Default: the username without `pb_`. |
| `reading(name, fn, everyMs)` | Publishes `fn()` on a schedule. Add `.unit("%")`, `.range(0, 100)`, `.onChange(0.5)`. |
| `command(name, handler)` | Runs `handler` for values sent to `<name>/cmd/<command>`. Add `.options("ON", "OFF")`. |
| `commandFailed(why)` | Inside a command handler: the device couldn't do it, so a sender that asked for a confirmation gets "couldn't" and the reason. |
| `event(name, values…)` | Declares something sent now and then, such as `event("button", "pressed")`, with up to four values. The portal then offers it, and its values, in automations before it first happens. Send it with `send("button", "pressed")`. Up to 4 events (`PBC_MAX_EVENTS`). |
| `send(name, value)` | Publishes now. A name with `/` is a full topic, such as `pump1/cmd/pump`. |
| `on(topic, handler)` | Listens to another device's topic in the same account. |
| `listenOnly()` | For a device whose role in the portal is Only listen. It sends nothing, not even `status` or `meta`; commands and `on()` still work. |
| `onLog(fn)`, `onStatus(fn)` | Status lines and changes, for Serial, an LED or a display. |
| `connected()`, `buffered()`, `dropped()`, `configErrors()` | State. |
| `server(host, port)`, `keepAlive(s)`, `maxRate(n)`, `caCert(pem)` | Another broker, keepalive, send rate, another root certificate. |

More slots: `pbc::Esp32Client<16, 8, 128>`, `pbc::PicoWClient<16, 8, 128>` or `pbc::Stm32EthClient<16, 8, 128>` (readings, commands and listeners, buffered readings). The library allocates nothing itself; the default client uses about 2.5 KB of RAM, plus the TLS buffers on STM32.

## Tests

```sh
test/host/run.sh    # the portable core on a PC, C++11, 14 and 17, warnings as errors
```
