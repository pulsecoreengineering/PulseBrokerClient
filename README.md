# PulseBrokerClient

Connect a device to [PulseBroker](https://mqtt.pulsecoreengineering.com) with a few lines of setup. You declare readings and commands; the library does the rest.

```cpp
#include <PulseBrokerClient.h>

PulseBrokerClient pb("pb_xxxxxxxxxxxxxxxx", "device-password");   // from the portal's Add device

float readLevel() { return analogRead(34) * 100.0f / 4095.0f; }
void onPump(const char* value) { digitalWrite(26, strcmp(value, "ON") == 0); }

void setup() {
  pinMode(26, OUTPUT);
  pb.wifi("MyWiFi", "wifi-password");
  pb.name("tank1");                                          // topics start with tank1/
  pb.reading("level", readLevel, 2000).unit("%").range(0, 100);
  pb.command("pump", onPump).options("ON", "OFF");
  pb.begin();
}

void loop() { pb.loop(); }
```

Made by PulseCore Engineering. ESP32 and Raspberry Pi Pico W are supported now; STM32 is next, and a Node.js package with the same calls comes after them.

## Boards

| Board | Core | Notes |
| --- | --- | --- |
| ESP32 (all variants with WiFi) | Espressif ESP32 core 2.x or 3.x | TLS through mbedTLS. |
| Raspberry Pi Pico W, Pico 2 W | Earle Philhower's Raspberry Pi Pico core (arduino-pico) | Pick the **W** board, not plain Pico, so the WiFi chip is built in. TLS through BearSSL, which checks the certificate's dates, so the device connects only after its clock is set by NTP (a few seconds after WiFi joins). |

The same sketch builds on both; only the pin numbers differ.

## What it does for you

| Chore | How |
| --- | --- |
| WiFi | Joins and rejoins the network given to `wifi()`, without blocking `loop()`. |
| TLS | Trusts Let's Encrypt's root certificates (ISRG Root X1 and X2), bundled in the library, so the broker's certificate renewals never break a device. |
| Reconnect | Backoff from 1 s up to 60 s with random jitter. A refused login waits at least 30 s. |
| Topics | `tank1/level` for readings, `tank1/cmd/pump` for commands. PulseBroker keeps each account's topics apart by itself. |
| Name checks | Names with `+`, `#`, `$`, `/` or nothing in them are refused in setup, because the broker closes the connection of a device that publishes where it may not. |
| Online status | A last will marks `tank1/status` as `offline` (retained) when the device drops; `online` is sent on connect. |
| Offline buffer | Readings taken while offline wait in a fixed ring (64 by default) and go out oldest first after reconnecting. When it is full, the oldest is dropped and counted in `dropped()`. |
| Time | SNTP. Each reading carries `"ts"` (seconds since 1970, UTC) once the clock is known, including readings taken before it was. |
| Send rate | At most 5 messages a second by default, the Free plan's limit; `maxRate()` raises it for paid plans. The broker silently drops messages over the plan's rate. |
| Self-description | On connect, `tank1/meta` (retained) lists the readings, units, ranges and command options, so the portal can offer them by name. |

## Messages

- **Readings:** `{"value":72.5,"ts":1798683255}` on `<name>/<reading>`. `ts` is left out until the clock is known.
- **`send(name, number)`:** the same JSON, sent at once. **`send(name, "text")`:** the text as it is, so an automation can match it.
- **Commands and `on()`:** a handler gets the value as text, whether the sender wrote `ON` or `{"value":"ON"}`.
- A name with `/` in `send()` or `on()` is a full topic in the same account, such as `pump1/cmd/pump`.

## Calls

| Call | What it does |
| --- | --- |
| `PulseBrokerClient pb(user, pass)` | The device login from the portal. |
| `wifi(ssid, pass)` | Network to join. Leave out if the sketch connects WiFi itself. |
| `name("tank1")` | First part of every topic. Default: the username without `pb_`. |
| `reading(name, fn, everyMs)` | Calls `fn` on a schedule and publishes the value. `fn` returns `float`; NaN means "nothing this time". |
| `.unit("%")`, `.range(0, 100)`, `.onChange(0.5)` | Labels for the portal; publish only when the value moves by at least the given amount. |
| `command(name, handler)`, `.options("ON", "OFF")` | Runs `handler` for values arriving on `<name>/cmd/<command>`. |
| `on(topic, handler)` | Listens to another topic in the same account. |
| `send(name, value)` | Publishes now. Returns `false` when offline or over the rate; not buffered. |
| `onLog(fn)`, `onStatus(fn)` | Status lines and changes, for Serial, an LED or a display. |
| `connected()`, `status()`, `buffered()`, `dropped()`, `configErrors()` | State. |
| `server(host, port)`, `keepAlive(s)`, `maxRate(n)`, `caCert(pem)` | Another broker, keepalive (default 30 s), send rate, another root certificate. |

More readings, commands or buffer space: `pbc::Esp32Client<16, 8, 128> pb(user, pass);` on ESP32 or `pbc::PicoWClient<16, 8, 128> pb(user, pass);` on Pico W (readings, commands and listeners, buffered readings).

## Memory

The library allocates nothing: every table has a fixed size set at compile time. The default `PulseBrokerClient` uses about 2.5 KB of RAM. PubSubClient allocates its message buffer once, in `begin()`, and each board's WiFi and TLS stacks allocate inside the core as usual.

`loop()` returns at once, except while a connect's TLS handshake runs (about 1 to 3 seconds on an ESP32, a little longer on a Pico W, at most 10 s).

## Tests

```sh
test/host/run.sh    # the portable core on a PC, C++11, 14 and 17, warnings as errors
```

## Licence

MIT. See [LICENSE](LICENSE).
