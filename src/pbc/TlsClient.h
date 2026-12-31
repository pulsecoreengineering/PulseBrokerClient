// PulseBrokerClient - TLS over any Arduino Client (EthernetClient, a modem's
// client...), using the BearSSL sources that the ArduinoBearSSL library ships.
//
// Used on boards whose network stack has no TLS of its own. Compared with
// ArduinoBearSSL's own BearSSLClient, this one takes its randomness from the
// board (see Entropy in the transport), trusts only the bundled roots, and keeps
// all its buffers inside the object: no heap.
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.
#ifndef PULSEBROKERCLIENT_TLSCLIENT_H
#define PULSEBROKERCLIENT_TLSCLIENT_H

#include <Arduino.h>
#include <Client.h>
// ArduinoBearSSL.h first, so the build finds that library and the BearSSL sources it ships.
#include <ArduinoBearSSL.h>
#include <bearssl/bearssl.h>

#ifndef PBC_TLS_OUT_BUFFER
// Outgoing records hold up to this much data (plus 85 bytes of record overhead).
// The meta message is the largest thing the library sends.
#define PBC_TLS_OUT_BUFFER 2048
#endif

namespace pbc {

class TlsClient : public Client {
 public:
  typedef void (*EntropyFn)(uint8_t* out, size_t len);

  TlsClient() : net_(0), tas_(0), taCount_(0), entropy_(0), epoch_(0), started_(false), lastError_(0) {}

  void setClient(Client& net) { net_ = &net; }
  void setTrustAnchors(const br_x509_trust_anchor* tas, size_t count) {
    tas_ = tas;
    taCount_ = count;
  }
  void setEntropy(EntropyFn fn) { entropy_ = fn; }
  /** Seconds since 1970, used to check the certificate's dates. Must be set before connect(). */
  void setTime(uint32_t epoch) { epoch_ = epoch; }
  /** BearSSL's error code from the last failed connect (0 = none). */
  int lastError() const { return lastError_; }

  int connect(IPAddress, uint16_t) override { return 0; }  // the host name is needed for the certificate check

  int connect(const char* host, uint16_t port) override {
    stop();
    lastError_ = 0;
    if (!net_ || !tas_ || !entropy_ || !epoch_) return 0;
    if (!net_->connect(host, port)) return 0;

    br_ssl_client_init_full(&sc_, &xc_, tas_, taCount_);
    br_ssl_engine_set_buffers_bidi(&sc_.eng, in_, sizeof(in_), out_, sizeof(out_));
    uint8_t seed[48];
    entropy_(seed, sizeof(seed));
    br_ssl_engine_inject_entropy(&sc_.eng, seed, sizeof(seed));
    memset(seed, 0, sizeof(seed));
    br_x509_minimal_set_time(&xc_, epoch_ / 86400 + 719528, epoch_ % 86400);
    if (!br_ssl_client_reset(&sc_, host, 0)) return fail();
    started_ = true;

    // Handshake: done when the engine is ready for application data.
    uint32_t start = millis();
    for (;;) {
      unsigned st = br_ssl_engine_current_state(&sc_.eng);
      if (st & BR_SSL_CLOSED) return fail();
      if (st & (BR_SSL_SENDAPP | BR_SSL_RECVAPP)) return 1;
      if (pump() < 0) return fail();
      if ((uint32_t)(millis() - start) > 10000) return fail();
      yield();
    }
  }

  size_t write(uint8_t b) override { return write(&b, 1); }

  size_t write(const uint8_t* buf, size_t size) override {
    if (!started_) return 0;
    size_t done = 0;
    uint32_t start = millis();
    while (done < size) {
      unsigned st = br_ssl_engine_current_state(&sc_.eng);
      if (st & BR_SSL_CLOSED) break;
      if (st & BR_SSL_SENDAPP) {
        size_t room;
        unsigned char* app = br_ssl_engine_sendapp_buf(&sc_.eng, &room);
        size_t n = size - done < room ? size - done : room;
        memcpy(app, buf + done, n);
        br_ssl_engine_sendapp_ack(&sc_.eng, n);
        done += n;
        continue;
      }
      if (pump() < 0 || (uint32_t)(millis() - start) > 10000) break;
    }
    flush();
    return done;
  }

  int available() override {
    if (!started_) return 0;
    if (pump() < 0) return 0;
    if (!(br_ssl_engine_current_state(&sc_.eng) & BR_SSL_RECVAPP)) return 0;
    size_t len;
    br_ssl_engine_recvapp_buf(&sc_.eng, &len);
    return (int)len;
  }

  int read() override {
    uint8_t b;
    return read(&b, 1) == 1 ? b : -1;
  }

  int read(uint8_t* buf, size_t size) override {
    if (!available()) return -1;
    size_t len;
    unsigned char* app = br_ssl_engine_recvapp_buf(&sc_.eng, &len);
    size_t n = size < len ? size : len;
    memcpy(buf, app, n);
    br_ssl_engine_recvapp_ack(&sc_.eng, n);
    return (int)n;
  }

  int peek() override {
    if (!available()) return -1;
    size_t len;
    return br_ssl_engine_recvapp_buf(&sc_.eng, &len)[0];
  }

  void flush() override {
    if (!started_) return;
    br_ssl_engine_flush(&sc_.eng, 0);
    uint32_t start = millis();
    while (br_ssl_engine_current_state(&sc_.eng) & BR_SSL_SENDREC) {
      if (pump() < 0 || (uint32_t)(millis() - start) > 10000) return;
    }
  }

  void stop() override {
    if (started_) {
      br_ssl_engine_close(&sc_.eng);
      uint32_t start = millis();
      while ((br_ssl_engine_current_state(&sc_.eng) & BR_SSL_SENDREC) && (uint32_t)(millis() - start) < 500) {
        if (pump() < 0) break;
      }
      started_ = false;
    }
    if (net_) net_->stop();
  }

  uint8_t connected() override {
    if (!started_ || !net_) return 0;
    if (br_ssl_engine_current_state(&sc_.eng) & BR_SSL_CLOSED) return 0;
    return net_->connected() || net_->available() ? 1 : 0;
  }

  operator bool() override { return connected(); }

 private:
  int fail() {
    lastError_ = started_ ? br_ssl_engine_last_error(&sc_.eng) : -1;
    if (net_) net_->stop();
    started_ = false;
    return 0;
  }

  /**
   * Moves records between the engine and the socket without waiting:
   * sends what the engine has, reads what the socket has. -1 when the socket
   * or the session has closed.
   */
  int pump() {
    for (;;) {
      unsigned st = br_ssl_engine_current_state(&sc_.eng);
      if (st & BR_SSL_CLOSED) return -1;
      if (st & BR_SSL_SENDREC) {
        size_t len;
        unsigned char* rec = br_ssl_engine_sendrec_buf(&sc_.eng, &len);
        size_t n = net_->write(rec, len);
        if (n == 0) return net_->connected() ? 0 : -1;
        br_ssl_engine_sendrec_ack(&sc_.eng, n);
        continue;
      }
      if (st & BR_SSL_RECVAPP) return 1;
      if (st & BR_SSL_RECVREC) {
        int avail = net_->available();
        if (avail <= 0) return net_->connected() ? 0 : -1;
        size_t len;
        unsigned char* rec = br_ssl_engine_recvrec_buf(&sc_.eng, &len);
        size_t want = (size_t)avail < len ? (size_t)avail : len;
        int n = net_->read(rec, want);
        if (n <= 0) return net_->connected() ? 0 : -1;
        br_ssl_engine_recvrec_ack(&sc_.eng, (size_t)n);
        continue;
      }
      return 0;
    }
  }

  Client* net_;
  const br_x509_trust_anchor* tas_;
  size_t taCount_;
  EntropyFn entropy_;
  uint32_t epoch_;
  bool started_;
  int lastError_;
  br_ssl_client_context sc_;
  br_x509_minimal_context xc_;
  unsigned char in_[BR_SSL_BUFSIZE_INPUT];
  unsigned char out_[PBC_TLS_OUT_BUFFER + 85];
};

}  // namespace pbc

#endif
