// DoorEvent: send "opened" and "closed" when a door switch changes.
//
// Wiring: a door switch between GPIO 4 (ESP32) or GP14 (Pico W) and GND.
// Events go to door1/door as plain text, so an automation can match
// "door1 door is opened" and email you.

#include <PulseBrokerClient.h>

PulseBrokerClient pb("PASTE_DEVICE_USERNAME", "PASTE_DEVICE_PASSWORD");

#if defined(ARDUINO_ARCH_RP2040)
const int DOOR_PIN = 14;
#else
const int DOOR_PIN = 4;
#endif
int lastDoor = -1;

void setup() {
  Serial.begin(115200);
  pinMode(DOOR_PIN, INPUT_PULLUP);
  pb.onLog([](const char* line) { Serial.println(line); });
  pb.wifi("YOUR_WIFI", "YOUR_WIFI_PASSWORD");
  pb.name("door1");
  pb.begin();
}

void loop() {
  pb.loop();
  int door = digitalRead(DOOR_PIN);  // HIGH = open (pulled up), LOW = closed
  if (door != lastDoor && pb.connected()) {
    if (pb.send("door", door == HIGH ? "opened" : "closed")) lastDoor = door;
  }
}
