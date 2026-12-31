// PumpCommand: switch a pump from a PulseBroker automation or an app.
//
// Wiring: a relay (or an LED to try it) on GPIO 26 (ESP32) or GP15 (Pico W).
// An automation such as "when tank1 level is above 90, send OFF to pump1 pump"
// switches it off. The portal offers ON and OFF because of options() below.

#include <PulseBrokerClient.h>

PulseBrokerClient pb("PASTE_DEVICE_USERNAME", "PASTE_DEVICE_PASSWORD");

#if defined(ARDUINO_ARCH_RP2040)
const int PUMP_PIN = 15;
#else
const int PUMP_PIN = 26;
#endif

void onPump(const char* value) {
  bool on = strcmp(value, "ON") == 0;
  digitalWrite(PUMP_PIN, on ? HIGH : LOW);
  Serial.printf("Pump %s\n", on ? "on" : "off");
}

float pumpState() { return digitalRead(PUMP_PIN); }  // 1 = running, 0 = stopped

void setup() {
  Serial.begin(115200);
  pinMode(PUMP_PIN, OUTPUT);
  pb.onLog([](const char* line) { Serial.println(line); });
  pb.wifi("YOUR_WIFI", "YOUR_WIFI_PASSWORD");
  pb.name("pump1");
  pb.command("pump", onPump).options("ON", "OFF");             // listens on pump1/cmd/pump
  pb.reading("running", pumpState, 60000).onChange(0.5f);       // reports the change, or once a minute
  pb.begin();
}

void loop() {
  pb.loop();
}
