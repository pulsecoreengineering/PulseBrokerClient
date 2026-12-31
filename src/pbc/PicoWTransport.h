// PulseBrokerClient - Raspberry Pi Pico W (and Pico 2 W) on the arduino-pico
// core: WiFi through the CYW43 chip, TLS through BearSSL, MQTT through
// PubSubClient, time through the core's NTP.
//
// BearSSL checks a certificate's dates, so the device must know the time
// before it can connect: networkUp() only says yes once NTP has answered.
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.
#ifndef PULSEBROKERCLIENT_PICOW_H
#define PULSEBROKERCLIENT_PICOW_H

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <time.h>
#include "Transport.h"
#include "Core.h"
#include "RootCerts.h"

namespace pbc {

class PicoWTransport : public Transport {
 public:
  PicoWTransport()
      : mqtt_(tls_),
        ssid_(0),
        wifiPass_(0),
        ca_(ROOT_CERTS),
        handler_(0),
        ctx_(0),
        lastState_(0),
        lastJoinMs_(0),
        joining_(false),
        ntpStarted_(false) {}

  void wifi(const char* ssid, const char* password) {
    ssid_ = ssid;
    wifiPass_ = password;
  }
  /** Trust another root certificate (PEM), for a private hub with its own CA. */
  void caCert(const char* pem) { ca_ = pem; }

  void setMessageHandler(MessageFn fn, void* ctx) override {
    handler_ = fn;
    ctx_ = ctx;
    // PubSubClient takes a plain function pointer on this core, so the
    // callback goes through the one transport that is active.
    active() = this;
    mqtt_.setCallback(&PicoWTransport::onMqtt);
  }

  void networkBegin() override {
    anchors_.append(ca_);
    tls_.setTrustAnchors(&anchors_);
    tls_.setTimeout(10000);
    mqtt_.setBufferSize(PBC_META_SIZE + TOPIC_LEN + 16);
    join();
  }

  /** WiFi joined and the clock set; rejoins WiFi every 10 s while it is down. */
  bool networkUp() override {
    if (WiFi.status() != WL_CONNECTED) {
      if (ssid_ && (uint32_t)(millis() - lastJoinMs_) >= 10000) join();
      return false;
    }
    if (!ntpStarted_) {
      NTP.begin("pool.ntp.org", "time.google.com");
      ntpStarted_ = true;
    }
    return epochNow() != 0;
  }

  int connect(const ConnectOptions& o) override {
    tls_.setX509Time(time(0));  // BearSSL checks the certificate's dates against this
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
    return now > 1700000000 ? (uint32_t)now : 0;  // before Nov 2023 means NTP hasn't answered yet
  }
  uint32_t random32() override { return rp2040.hwrand32(); }

  int lastState() const { return lastState_; }

 private:
  void join() {
    if (!ssid_) return;
    lastJoinMs_ = millis();
    WiFi.mode(WIFI_STA);
    // beginNoBlock returns at once; WiFi.status() reports when it has joined.
    if (wifiPass_ && *wifiPass_) {
      WiFi.beginNoBlock(ssid_, wifiPass_);
    } else {
      WiFi.beginNoBlock(ssid_);
    }
    joining_ = true;
  }

  static PicoWTransport*& active() {
    static PicoWTransport* one = 0;
    return one;
  }
  static void onMqtt(char* topic, uint8_t* payload, unsigned int length) {
    PicoWTransport* t = active();
    if (t && t->handler_) t->handler_(t->ctx_, topic, payload, length);
  }

  WiFiClientSecure tls_;
  BearSSL::X509List anchors_;
  PubSubClient mqtt_;
  const char* ssid_;
  const char* wifiPass_;
  const char* ca_;
  MessageFn handler_;
  void* ctx_;
  int lastState_;
  uint32_t lastJoinMs_;
  bool joining_;
  bool ntpStarted_;
};

struct PicoWTransportHolder {
  PicoWTransport net;
};

template <uint8_t MaxReadings = 8, uint8_t MaxCommands = 4, uint16_t BufferSize = 64>
class PicoWClient : private PicoWTransportHolder, public BasicClient<MaxReadings, MaxCommands, BufferSize> {
 public:
  PicoWClient(const char* username, const char* password)
      : PicoWTransportHolder(), BasicClient<MaxReadings, MaxCommands, BufferSize>(net, username, password) {}

  /** The WiFi network to join. Leave out when the sketch connects WiFi itself. */
  void wifi(const char* ssid, const char* password = "") { net.wifi(ssid, password); }
  /** Trust another root certificate (PEM), for a private hub with its own CA. */
  void caCert(const char* pem) { net.caCert(pem); }
  int lastMqttState() const { return net.lastState(); }
};

}  // namespace pbc

#endif
