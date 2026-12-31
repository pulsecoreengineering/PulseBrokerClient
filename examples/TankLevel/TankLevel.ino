// TankLevel: send a tank's level to PulseBroker every 2 seconds.
//
// Wiring: a level sensor (or a potentiometer to try it) on GPIO 34.
// In the PulseBroker portal, open Devices > Add device and paste the
// username and password it shows below. The level arrives on tank1/level as
// {"value":72.5,"ts":...}, ready for automations and dashboards.

#include <PulseBrokerClient.h>

PulseBrokerClient pb("PASTE_DEVICE_USERNAME", "PASTE_DEVICE_PASSWORD");

float readLevel() {
  return analogRead(34) * 100.0f / 4095.0f;  // 0 to 100 %
}

void setup() {
  Serial.begin(115200);
  pb.onLog([](const char* line) { Serial.println(line); });
  pb.wifi("YOUR_WIFI", "YOUR_WIFI_PASSWORD");
  pb.name("tank1");
  pb.reading("level", readLevel, 2000).unit("%").range(0, 100);
  pb.begin();
}

void loop() {
  pb.loop();
}
