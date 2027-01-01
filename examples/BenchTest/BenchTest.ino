// BenchTest: try PulseBrokerClient on a bare ESP32, nothing wired (ESP32 only).
//
// Readings:  bench1/rssi (WiFi signal, dBm), bench1/heap (free memory, KB),
//            bench1/uptime (minutes), bench1/temp (chip temperature, C)
// Event:     press the BOOT button and bench1/button gets "pressed"
// Command:   bench1/cmd/led  ON or OFF switches the board's LED.
//            Anything else is refused with commandFailed(), so a sender that
//            asked for a confirmation sees "couldn't" and the reason.
//
// LED: GPIO 2, the blue LED on most ESP32 DevKit boards. Change LED_PIN if
// yours is elsewhere; with no LED, the Serial Monitor still shows each command.
// BOOT button: GPIO 0 on every ESP32 DevKit.

#include <PulseBrokerClient.h>

// --- fill these in ---------------------------------------------------------
const char* WIFI_SSID     = "YOUR_WIFI";
const char* WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";
PulseBrokerClient pb("PASTE_DEVICE_USERNAME", "PASTE_DEVICE_PASSWORD");

// 1 for a device whose role in the portal is "Only listen": no readings, no
// button, commands only. Leave 0 for "Send and listen".
#define LISTEN_ONLY 0

const int LED_PIN = 2;
const int BOOT_PIN = 0;

// --- readings ----------------------------------------------------------------
float readRssi()   { return WiFi.RSSI(); }
float readHeap()   { return ESP.getFreeHeap() / 1024.0f; }
float readUptime() { return millis() / 60000.0f; }
float readTemp()   { return temperatureRead(); }  // rough on the original ESP32; better on S2, S3, C3

// --- command -------------------------------------------------------------------
void onLed(const char* value) {
  Serial.printf("Command led = \"%s\"\n", value);
  if (strcmp(value, "ON") == 0) {
    digitalWrite(LED_PIN, HIGH);
  } else if (strcmp(value, "OFF") == 0) {
    digitalWrite(LED_PIN, LOW);
  } else {
    pb.commandFailed("led takes ON or OFF");  // the sender's --wait reports this
    Serial.println("  refused: led takes ON or OFF");
  }
}

// --- connection report -----------------------------------------------------------
unsigned onlineCount = 0;
void onStatus(pbc::Status s) {
  if (s == pbc::STATUS_ONLINE) {
    onlineCount++;
    Serial.printf(">>> Online (connection #%u), IP %s, signal %d dBm\n", onlineCount,
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\nBenchTest: PulseBrokerClient on ESP32");
  pinMode(LED_PIN, OUTPUT);
  pinMode(BOOT_PIN, INPUT_PULLUP);

  pb.onLog([](const char* line) { Serial.println(line); });  // connecting, online, retries, hints
  pb.onStatus(onStatus);
  pb.wifi(WIFI_SSID, WIFI_PASSWORD);
  pb.name("bench1");

#if LISTEN_ONLY
  pb.listenOnly();
#else
  pb.reading("rssi", readRssi, 5000).unit("dBm").onChange(3);          // only when it moves by 3 dBm
  pb.reading("heap", readHeap, 10000).unit("KB");
  pb.reading("uptime", readUptime, 60000).unit("min");
  pb.reading("temp", readTemp, 10000).unit("C").range(-10, 125);
  pb.event("button", "pressed");  // offered in automations before the first press
#endif
  pb.command("led", onLed).options("ON", "OFF");                        // bench1/cmd/led

  pb.begin();
  if (pb.configErrors()) Serial.println("Setup has mistakes; see the lines above.");
}

bool clockShown = false;
bool lastButton = HIGH;
uint32_t lastPressMs = 0;
uint32_t lastReportMs = 0;

void loop() {
  pb.loop();

  // The clock matters for readings' times and for skipping expired commands.
  if (!clockShown && time(nullptr) > 1700000000) {
    clockShown = true;
    Serial.println(">>> Clock set from the network");
  }

#if !LISTEN_ONLY
  bool button = digitalRead(BOOT_PIN);
  if (button == LOW && lastButton == HIGH && millis() - lastPressMs > 300) {
    lastPressMs = millis();
    bool sent = pb.send("button", "pressed");
    Serial.println(sent ? "BOOT pressed: sent bench1/button" : "BOOT pressed: not sent (offline or over the send limit)");
  }
  lastButton = button;
#endif

  if (millis() - lastReportMs > 30000) {  // a status line every 30 s
    lastReportMs = millis();
    Serial.printf("[%lus] %s, buffered %u, dropped %lu, heap %u KB\n", (unsigned long)(millis() / 1000),
                  pb.connected() ? "online" : "offline", pb.buffered(), (unsigned long)pb.dropped(),
                  (unsigned)(ESP.getFreeHeap() / 1024));
  }
}
