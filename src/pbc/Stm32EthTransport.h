// PulseBrokerClient - STM32 with a W5500 (or W5100/W5200) Ethernet module on SPI.
// Network through the Ethernet library, TLS through BearSSL (TlsClient), MQTT
// through PubSubClient, time through NTP over UDP.
//
// Wiring: the module's SPI pins to the board's default SPI (SPI1 on most boards:
// SCK PA5, MISO PA6, MOSI PA7) and its CS pin to the pin given to ethernet().
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.
#ifndef PULSEBROKERCLIENT_STM32ETH_H
#define PULSEBROKERCLIENT_STM32ETH_H

#include <SPI.h>
#include <Ethernet.h>
#include <EthernetUdp.h>
#include <PubSubClient.h>
#include "Transport.h"
#include "Core.h"
#include "TlsClient.h"
#include "TrustAnchors.h"

namespace pbc {

/**
 * Randomness for TLS keys. Mixes the STM32's hardware random generator where
 * the chip has one (F2, F4 except F401/F411, F7, H7...), the low bits of the
 * ADC's internal temperature and reference channels, clock jitter, and the
 * chip's unique ID, through SHA-256. A sketch that has a better source (a secure
 * element, a noise diode) can hand it over with entropy().
 */
class Stm32Entropy {
 public:
  typedef void (*SourceFn)(uint8_t* out, size_t len);
  static SourceFn& extra() {
    static SourceFn fn = 0;
    return fn;
  }

  static void fill(uint8_t* out, size_t len) {
    static uint32_t counter = 0;
    size_t done = 0;
    while (done < len) {
      br_sha256_context h;
      br_sha256_init(&h);
      counter++;
      br_sha256_update(&h, &counter, sizeof(counter));
      mix(&h);
      uint8_t block[32];
      br_sha256_out(&h, block);
      size_t n = len - done < sizeof(block) ? len - done : sizeof(block);
      memcpy(out + done, block, n);
      done += n;
    }
  }

  static uint32_t random32() {
    uint32_t r;
    fill(reinterpret_cast<uint8_t*>(&r), sizeof(r));
    return r;
  }

 private:
  static void mix(br_sha256_context* h) {
#if defined(UID_BASE)
    br_sha256_update(h, reinterpret_cast<const void*>(UID_BASE), 12);
#endif
    uint32_t t = micros();
    br_sha256_update(h, &t, sizeof(t));
#if defined(RNG) && defined(RNG_CR_RNGEN) && defined(RCC_AHB2ENR_RNGEN)
    // The chip's true random generator. Needs its 48 MHz clock; if that isn't
    // running, DRDY never comes and the other sources carry on alone.
    RCC->AHB2ENR |= RCC_AHB2ENR_RNGEN;
    RNG->CR |= RNG_CR_RNGEN;
    for (int i = 0; i < 8; i++) {
      uint32_t start = micros();
      while (!(RNG->SR & RNG_SR_DRDY) && (uint32_t)(micros() - start) < 100) {
      }
      if (!(RNG->SR & RNG_SR_DRDY) || (RNG->SR & (RNG_SR_CECS | RNG_SR_SECS))) break;
      uint32_t v = RNG->DR;
      br_sha256_update(h, &v, sizeof(v));
    }
#endif
    // ADC noise and timing jitter: 64 samples of each internal channel, keeping the
    // time each read took as well as its value.
    for (int i = 0; i < 64; i++) {
      uint32_t a = micros();
#if defined(ATEMP)
      uint32_t v = (uint32_t)analogRead(ATEMP);
      br_sha256_update(h, &v, sizeof(v));
#endif
#if defined(AVREF)
      uint32_t r = (uint32_t)analogRead(AVREF);
      br_sha256_update(h, &r, sizeof(r));
#endif
      uint32_t b = micros() - a;
      br_sha256_update(h, &b, sizeof(b));
    }
    SourceFn fn = extra();
    if (fn) {
      uint8_t more[32];
      fn(more, sizeof(more));
      br_sha256_update(h, more, sizeof(more));
    }
    t = micros();
    br_sha256_update(h, &t, sizeof(t));
  }
};

/** A small NTP client over UDP: asks every 10 s until it has an answer, then every hour. */
class Stm32Ntp {
 public:
  Stm32Ntp() : started_(false), waiting_(false), baseEpoch_(0), baseMs_(0), askedMs_(0) {}

  void poll() {
    uint32_t now = millis();
    if (!started_) {
      started_ = udp_.begin(2390) == 1;
      if (!started_) return;
    }
    if (waiting_) {
      if (udp_.parsePacket() >= 48) {
        uint8_t p[48];
        udp_.read(p, sizeof(p));
        uint32_t secs1900 = ((uint32_t)p[40] << 24) | ((uint32_t)p[41] << 16) | ((uint32_t)p[42] << 8) | p[43];
        if (secs1900 > 2208988800UL) {
          baseEpoch_ = secs1900 - 2208988800UL;
          baseMs_ = now;
        }
        waiting_ = false;
      } else if ((uint32_t)(now - askedMs_) > 2000) {
        waiting_ = false;  // no answer; ask again on the next round
      }
      return;
    }
    uint32_t every = baseEpoch_ ? 3600000UL : 10000UL;
    if (askedMs_ && (uint32_t)(now - askedMs_) < every) return;
    askedMs_ = now ? now : 1;
    uint8_t p[48];
    memset(p, 0, sizeof(p));
    p[0] = 0x1B;  // version 3, client
    if (udp_.beginPacket("pool.ntp.org", 123) == 1) {
      udp_.write(p, sizeof(p));
      waiting_ = udp_.endPacket() == 1;
    }
  }

  uint32_t epoch() const {
    if (!baseEpoch_) return 0;
    return baseEpoch_ + (millis() - baseMs_) / 1000;
  }

 private:
  EthernetUDP udp_;
  bool started_;
  bool waiting_;
  uint32_t baseEpoch_;
  uint32_t baseMs_;
  uint32_t askedMs_;
};

class Stm32EthTransport : public Transport {
 public:
  Stm32EthTransport()
      : mqtt_(tls_), csPin_(-1), hasMac_(false), up_(false), lastDhcpMs_(0), triedDhcp_(false),
        tas_(TRUST_ANCHORS), taCount_(TRUST_ANCHOR_COUNT), handler_(0), ctx_(0), lastState_(0) {
    memset(mac_, 0, sizeof(mac_));
  }

  void ethernet(int csPin) { csPin_ = csPin; }
  void mac(const uint8_t m[6]) {
    memcpy(mac_, m, 6);
    hasMac_ = true;
  }
  void trustAnchors(const br_x509_trust_anchor* tas, size_t count) {
    tas_ = tas;
    taCount_ = count;
  }

  void setMessageHandler(MessageFn fn, void* ctx) override {
    handler_ = fn;
    ctx_ = ctx;
    active() = this;
    mqtt_.setCallback(&Stm32EthTransport::onMqtt);
  }

  void networkBegin() override {
    if (!hasMac_) macFromChip();
    if (csPin_ >= 0) Ethernet.init((uint8_t)csPin_);
    tls_.setClient(net_);
    tls_.setTrustAnchors(tas_, taCount_);
    tls_.setEntropy(&Stm32Entropy::fill);
    mqtt_.setBufferSize(PBC_META_SIZE + TOPIC_LEN + 16);
    lastDhcpMs_ = millis();
  }

  /**
   * Cable in, an address from DHCP, and the clock set. DHCP is tried when the
   * link is up, every 10 s until it answers, and may block up to about 5 s.
   */
  bool networkUp() override {
    uint32_t now = millis();
    if (!up_) {
      if (triedDhcp_ && (uint32_t)(now - lastDhcpMs_) < 10000) return false;
      if (triedDhcp_ && Ethernet.hardwareStatus() == EthernetNoHardware) return false;
      if (triedDhcp_ && Ethernet.linkStatus() == LinkOFF) return false;
      triedDhcp_ = true;
      lastDhcpMs_ = now;
      up_ = Ethernet.begin(mac_, 5000, 1000) == 1;
      if (!up_) return false;
    }
    if (Ethernet.linkStatus() == LinkOFF) return false;
    Ethernet.maintain();
    ntp_.poll();
    return ntp_.epoch() != 0;
  }

  int connect(const ConnectOptions& o) override {
    tls_.setTime(ntp_.epoch());
    net_.setConnectionTimeout(5000);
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
  uint32_t epochNow() override { return ntp_.epoch(); }
  uint32_t random32() override { return Stm32Entropy::random32(); }

  int lastState() const { return lastState_; }
  int lastTlsError() const { return tls_.lastError(); }

 private:
  /** A stable, locally administered MAC address made from the chip's unique ID. */
  void macFromChip() {
    uint8_t h[32];
    br_sha256_context c;
    br_sha256_init(&c);
#if defined(UID_BASE)
    br_sha256_update(&c, reinterpret_cast<const void*>(UID_BASE), 12);
#else
    uint32_t r = Stm32Entropy::random32();
    br_sha256_update(&c, &r, sizeof(r));
#endif
    br_sha256_out(&c, h);
    memcpy(mac_, h, 6);
    mac_[0] = (uint8_t)((mac_[0] & 0xFE) | 0x02);  // unicast, locally administered
  }

  static Stm32EthTransport*& active() {
    static Stm32EthTransport* one = 0;
    return one;
  }
  static void onMqtt(char* topic, uint8_t* payload, unsigned int length) {
    Stm32EthTransport* t = active();
    if (t && t->handler_) t->handler_(t->ctx_, topic, payload, length);
  }

  EthernetClient net_;
  TlsClient tls_;
  PubSubClient mqtt_;
  Stm32Ntp ntp_;
  int csPin_;
  uint8_t mac_[6];
  bool hasMac_;
  bool up_;
  uint32_t lastDhcpMs_;
  bool triedDhcp_;
  const br_x509_trust_anchor* tas_;
  size_t taCount_;
  MessageFn handler_;
  void* ctx_;
  int lastState_;
};

struct Stm32EthTransportHolder {
  Stm32EthTransport net;
};

template <uint8_t MaxReadings = 8, uint8_t MaxCommands = 4, uint16_t BufferSize = 64>
class Stm32EthClient : private Stm32EthTransportHolder, public BasicClient<MaxReadings, MaxCommands, BufferSize> {
 public:
  Stm32EthClient(const char* username, const char* password)
      : Stm32EthTransportHolder(), BasicClient<MaxReadings, MaxCommands, BufferSize>(net, username, password) {}

  /** The Ethernet module's chip-select pin. */
  void ethernet(int csPin) { net.ethernet(csPin); }
  /** A MAC address of your own. Default: one made from the chip's unique ID. */
  void mac(const uint8_t m[6]) { net.mac(m); }
  /** Other root certificates, as BearSSL trust anchors, for a private hub with its own CA. */
  void trustAnchors(const br_x509_trust_anchor* tas, size_t count) { net.trustAnchors(tas, count); }
  /** A better randomness source to mix in, such as a secure element. */
  void entropy(Stm32Entropy::SourceFn fn) { Stm32Entropy::extra() = fn; }
  int lastMqttState() const { return net.lastState(); }
  int lastTlsError() const { return net.lastTlsError(); }
};

}  // namespace pbc

#endif
