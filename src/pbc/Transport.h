// PulseBrokerClient - the board-specific part, kept as small as possible.
//
// The core (Core.h) holds every decision: when to connect, what to publish,
// what to buffer. A Transport only moves bytes for one board: bring the
// network up, open an MQTT session, publish, subscribe, and tell the time.
// A new board means a new Transport, never a change to the core.
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.
#ifndef PULSEBROKERCLIENT_TRANSPORT_H
#define PULSEBROKERCLIENT_TRANSPORT_H

#include <stdint.h>
#include <stddef.h>

namespace pbc {

struct ConnectOptions {
  const char* host;
  uint16_t port;
  const char* clientId;
  const char* username;
  const char* password;
  const char* willTopic;    // the library's <device>/status
  const char* willPayload;  // "offline"
  bool willRetain;
  uint16_t keepAliveSeconds;
};

// MQTT CONNACK codes, as PubSubClient's state() reports them.
enum ConnectResult {
  CONNECT_OK = 0,
  CONNECT_NETWORK_FAILED = -2,   // no TCP or TLS session (wrong address, certificate refused)
  CONNECT_BAD_CREDENTIALS = 4,   // wrong username or password
  CONNECT_NOT_AUTHORISED = 5     // account suspended, or the device was removed
};

class Transport {
 public:
  typedef void (*MessageFn)(void* ctx, const char* topic, const uint8_t* payload, unsigned int length);

  virtual ~Transport() {}

  /** Called once by the core; the transport calls fn for every incoming message. */
  virtual void setMessageHandler(MessageFn fn, void* ctx) = 0;

  /** Starts the network (WiFi, Ethernet, modem). Must not block. */
  virtual void networkBegin() = 0;
  virtual bool networkUp() = 0;

  /**
   * Opens the MQTT session. This is the one call allowed to block, for the
   * TLS handshake (about 1 to 3 seconds on an ESP32). Returns a ConnectResult.
   */
  virtual int connect(const ConnectOptions& options) = 0;
  virtual bool connected() = 0;
  virtual void disconnect() = 0;

  virtual bool publish(const char* topic, const char* payload, bool retain) = 0;
  virtual bool subscribe(const char* filter) = 0;

  /** Lets the MQTT client read incoming packets and send keepalives. */
  virtual void poll() = 0;

  virtual uint32_t millisNow() = 0;
  /** Seconds since 1970 (UTC), or 0 while the clock is not known yet. */
  virtual uint32_t epochNow() = 0;
  virtual uint32_t random32() = 0;
};

}  // namespace pbc

#endif
