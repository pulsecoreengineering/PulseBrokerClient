// DoorEvent: send "opened" and "closed" when a door switch changes.
//
// Wiring: a door switch between GND and GPIO 4 (ESP32), GP14 (Pico W)
// or PB1 (STM32, with a W5500 module, CS on PA4).
// Events go to door1/door as plain text, so an automation can match
// "door1 door is opened" and email you.

#include <PulseBrokerClient.h>

PulseBrokerClient pb("PASTE_DEVICE_USERNAME", "PASTE_DEVICE_PASSWORD");

#if defined(ARDUINO_ARCH_RP2040)
const int DOOR_PIN = 14;
#elif defined(ARDUINO_ARCH_STM32)
const int DOOR_PIN = PB1;
const int ETH_CS_PIN = PA4;
#else
const int DOOR_PIN = 4;
#endif
int lastDoor = -1;

void setup() {
  Serial.begin(115200);
  pinMode(DOOR_PIN, INPUT_PULLUP);
  pb.onLog([](const char* line) { Serial.println(line); });
#if defined(ARDUINO_ARCH_STM32)
  pb.ethernet(ETH_CS_PIN);   // W5500 module on SPI1
#else
  pb.wifi("YOUR_WIFI", "YOUR_WIFI_PASSWORD");
#endif
  pb.name("door1");
  pb.event("door", "opened", "closed");  // offered in automations before the door first moves
  pb.begin();
}

void loop() {
  pb.loop();
  int door = digitalRead(DOOR_PIN);  // HIGH = open (pulled up), LOW = closed
  if (door != lastDoor && pb.connected()) {
    if (pb.send("door", door == HIGH ? "opened" : "closed")) lastDoor = door;
  }
}
