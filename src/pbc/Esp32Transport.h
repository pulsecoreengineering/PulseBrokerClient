// PulseBrokerClient - ESP32: WiFi, TLS through WiFiClientSecure (mbedTLS),
// MQTT through PubSubClient, time through SNTP.
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.
#ifndef PULSEBROKERCLIENT_ESP32_H
#define PULSEBROKERCLIENT_ESP32_H

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <time.h>
#include <esp_random.h>
#include "Transport.h"
#include "Core.h"
#include "RootCerts.h"

namespace pbc {

class Esp32Transport : public Transport {
 public:
  Esp32Transport() : mqtt_(tls_), ssid_(0), wifiPass_(0), ca_(ROOT_CERTS), handler_(0), ctx_(0), lastState_(0) {}

  void wifi(const char* ssid, const char* password) {
    ssid_ = ssid;
    wifiPass_ = password;
  }
  /** Trust another root certificate (PEM), for a private hub with its own CA. */
  void caCert(const char* pem) { ca_ = pem; }

  void setMessageHandler(MessageFn fn, void* ctx) override {
    handler_ = fn;
    ctx_ = ctx;
    mqtt_.setCallback([this](char* topic, uint8_t* payload, unsigned int length) {
      if (handler_) handler_(ctx_, topic, payload, length);
    });
  }

  void networkBegin() override {
    if (ssid_) {
      WiFi.mode(WIFI_STA);
      WiFi.setAutoReconnect(true);
      if (wifiPass_ && *wifiPass_) {
        WiFi.begin(ssid_, wifiPass_);
      } else {
        WiFi.begin(ssid_);
      }
    }
    // SNTP starts by itself once the network is up; UTC, no daylight saving.
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    tls_.setCACert(ca_);
    tls_.setHandshakeTimeout(10);
    // One buffer for the largest message: the meta description plus its topic.
    mqtt_.setBufferSize(PBC_META_SIZE + TOPIC_LEN + 16);
  }

  bool networkUp() override { return WiFi.status() == WL_CONNECTED; }

  int connect(const ConnectOptions& o) override {
    mqtt_.setServer(o.host, o.port);
    mqtt_.setKeepAlive(o.keepAliveSeconds);
    mqtt_.setSocketTimeout(10);
    bool ok = mqtt_.connect(o.clientId, o.username, o.password, o.willTopic, 1, o.willRetain, o.willPayload, true);
    lastState_ = mqtt_.state();
    if (ok) return CONNECT_OK;
    if (lastState_ == MQTT_CONNECT_BAD_CREDENTIALS) return CONNECT_BAD_CREDENTIALS;
    if (lastState_ == MQTT_CONNECT_UNAUTHORIZED) return CONNECT_NOT_AUTHORISED;
    return CONNECT_NETWORK_FAILED;
  }
  bool connected() override { return mqtt_.connected(); }
  void disconnect() override {
    mqtt_.disconnect();
    tls_.stop();
  }
  bool publish(const char* topic, const char* payload, bool retain) override {
    return mqtt_.publish(topic, payload, retain);
  }
  bool subscribe(const char* filter) override { return mqtt_.subscribe(filter, 1); }
  void poll() override { mqtt_.loop(); }

  uint32_t millisNow() override { return millis(); }
  uint32_t epochNow() override {
    time_t now = time(0);
    return now > 1700000000 ? (uint32_t)now : 0;  // before Nov 2023 means SNTP hasn't answered yet
  }
  uint32_t random32() override { return esp_random(); }

  /** PubSubClient's last state code, for troubleshooting. */
  int lastState() const { return lastState_; }

 private:
  WiFiClientSecure tls_;
  PubSubClient mqtt_;
  const char* ssid_;
  const char* wifiPass_;
  const char* ca_;
  MessageFn handler_;
  void* ctx_;
  int lastState_;
};

// The transport is a base class listed first, so it exists before the core
// that keeps a reference to it.
struct Esp32TransportHolder {
  Esp32Transport net;
};

template <uint8_t MaxReadings = 8, uint8_t MaxCommands = 4, uint16_t BufferSize = 64>
class Esp32Client : private Esp32TransportHolder, public BasicClient<MaxReadings, MaxCommands, BufferSize> {
 public:
  Esp32Client(const char* username, const char* password)
      : Esp32TransportHolder(), BasicClient<MaxReadings, MaxCommands, BufferSize>(net, username, password) {}

  /** The WiFi network to join. Leave out when the sketch connects WiFi itself. */
  void wifi(const char* ssid, const char* password = "") { net.wifi(ssid, password); }
  /** Trust another root certificate (PEM), for a private hub with its own CA. */
  void caCert(const char* pem) { net.caCert(pem); }
  int lastMqttState() const { return net.lastState(); }
};

}  // namespace pbc

#endif
