# PulseBrokerClient

Connect a device to [PulseBroker](https://mqtt.pulsecoreengineering.com) by declaring its readings and commands. The library handles the network, TLS, reconnecting, topic names, offline buffering and send limits. Made by PulseCore Engineering. MIT licence.

## Supported boards

| Board | Network | Status |
| --- | --- | --- |
| ESP32 (any with WiFi) | WiFi | Supported. Tested in the PulseMIRA simulator against the live broker; not yet on a real board. |
| Raspberry Pi Pico W, Pico 2 W | WiFi | Supported. Built and run in the PulseMIRA simulator (no network there); not yet on a real board. |
| STM32 F4 with a W5500 Ethernet module | Ethernet | In progress. |
| Node.js | Any | Planned, after the boards. |

Needs: PubSubClient. ESP32 uses the Espressif ESP32 core; Pico W uses the Raspberry Pi Pico core (arduino-pico), with the **W** board selected.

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

More in [examples](examples): **TankLevel**, **PumpCommand** and **DoorEvent**. Each picks the right pins for ESP32 or Pico W by itself.

## What it does for you

- **TLS** with Let's Encrypt's root certificates bundled, so the broker's certificate renewals never break a device.
- **Reconnects** with backoff from 1 s to 60 s, at least 30 s after a refused login.
- **Online status:** `tank1/status` is `online` while connected and `offline` (retained) when the device drops.
- **Offline buffer:** readings taken while offline (64 by default) go out oldest first after reconnecting, with their original time.
- **Send limit:** at most 5 messages a second by default, the Free plan's limit. `maxRate()` raises it.
- **Self-description:** `tank1/meta` lists readings, units and command options, so the portal offers them by name.

Readings arrive as `{"value":72.5,"ts":1798683255}`. Command handlers get the value as text, such as `ON`.

## Calls

| Call | What it does |
| --- | --- |
| `wifi(ssid, pass)` | Network to join. |
| `name("tank1")` | First part of every topic. Default: the username without `pb_`. |
| `reading(name, fn, everyMs)` | Publishes `fn()` on a schedule. Add `.unit("%")`, `.range(0, 100)`, `.onChange(0.5)`. |
| `command(name, handler)` | Runs `handler` for values sent to `<name>/cmd/<command>`. Add `.options("ON", "OFF")`. |
| `send(name, value)` | Publishes now. A name with `/` is a full topic, such as `pump1/cmd/pump`. |
| `on(topic, handler)` | Listens to another device's topic in the same account. |
| `onLog(fn)`, `onStatus(fn)` | Status lines and changes, for Serial, an LED or a display. |
| `connected()`, `buffered()`, `dropped()`, `configErrors()` | State. |
| `server(host, port)`, `keepAlive(s)`, `maxRate(n)`, `caCert(pem)` | Another broker, keepalive, send rate, another root certificate. |

More slots: `pbc::Esp32Client<16, 8, 128>` or `pbc::PicoWClient<16, 8, 128>` (readings, commands and listeners, buffered readings). The library allocates nothing itself; the default client uses about 2.5 KB of RAM.

## Tests

```sh
test/host/run.sh    # the portable core on a PC, C++11, 14 and 17, warnings as errors
```
