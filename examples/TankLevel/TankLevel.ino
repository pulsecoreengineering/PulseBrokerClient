// TankLevel: send a tank's level to PulseBroker every 2 seconds.
//
// Wiring: a level sensor (or a potentiometer to try it) on GPIO 34 (ESP32),
// GP26 / A0 (Pico W) or PA0 (STM32, with a W5500 module, CS on PA4).
// In the PulseBroker portal, open Devices > Add device and paste the
// username and password it shows below. The level arrives on tank1/level as
// {"value":72.5,"ts":...}, ready for automations and dashboards.

#include <PulseBrokerClient.h>

PulseBrokerClient pb("PASTE_DEVICE_USERNAME", "PASTE_DEVICE_PASSWORD");

#if defined(ARDUINO_ARCH_RP2040)
const int LEVEL_PIN = 26;   // A0
const float ADC_FULL = 1023.0f;  // the Pico core reads 10 bits by default
#elif defined(ARDUINO_ARCH_STM32)
const int LEVEL_PIN = PA0;
const float ADC_FULL = 1023.0f;  // the STM32 core reads 10 bits by default
const int ETH_CS_PIN = PA4;
#else
const int LEVEL_PIN = 34;
const float ADC_FULL = 4095.0f;
#endif

float readLevel() {
  return analogRead(LEVEL_PIN) * 100.0f / ADC_FULL;  // 0 to 100 %
}

void setup() {
  Serial.begin(115200);
  pb.onLog([](const char* line) { Serial.println(line); });
#if defined(ARDUINO_ARCH_STM32)
  pb.ethernet(ETH_CS_PIN);   // W5500 module on SPI1
#else
  pb.wifi("YOUR_WIFI", "YOUR_WIFI_PASSWORD");
#endif
  pb.name("tank1");
  pb.reading("level", readLevel, 2000).unit("%").range(0, 100);
  pb.begin();
}

void loop() {
  pb.loop();
}
