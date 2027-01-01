// PulseBrokerClient - the portable core.
//
// Everything that is the same on every board lives here: the readings and
// commands a sketch declares, topic names, JSON, the offline buffer, the
// send-rate limit, reconnect backoff and the device's self-description.
// Fixed-size tables only: nothing is allocated, ever. Sizes are template
// parameters, so a sketch that needs more slots says so at compile time.
//
// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.
#ifndef PULSEBROKERCLIENT_CORE_H
#define PULSEBROKERCLIENT_CORE_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "Transport.h"

#define PULSEBROKERCLIENT_VERSION "0.1.0"

#ifndef PBC_DEFAULT_HOST
#define PBC_DEFAULT_HOST "mqtt.pulsecoreengineering.com"
#endif
#ifndef PBC_DEFAULT_PORT
#define PBC_DEFAULT_PORT 17513
#endif
#ifndef PBC_META_SIZE
#define PBC_META_SIZE 512  // largest <device>/meta message
#endif
#ifndef PBC_EARLY_DROP_MS
// A session the broker closes sooner than this after sign-in counts as
// refused, not lost: the device waits longer before trying again.
#define PBC_EARLY_DROP_MS 10000
#endif
#ifndef PBC_MAX_EVENTS
#define PBC_MAX_EVENTS 4  // events a sketch can declare with event()
#endif
#ifndef PBC_MAX_PAYLOAD
#define PBC_MAX_PAYLOAD 128  // largest incoming command or listened message kept
#endif

namespace pbc {

static const uint8_t NAME_LEN = 32;      // device name (first part of every topic)
static const uint8_t ITEM_LEN = 24;      // reading or command name
static const uint8_t UNIT_LEN = 8;
static const uint8_t OPTIONS_LEN = 40;   // command options, "ON|OFF"
static const uint8_t TOPIC_LEN = 96;
static const uint8_t PAYLOAD_LEN = 64;  // a reading's JSON

enum Status {
  STATUS_IDLE = 0,          // begin() not called yet
  STATUS_NO_NETWORK,        // waiting for WiFi, Ethernet or the modem
  STATUS_CONNECTING,
  STATUS_ONLINE,
  STATUS_WAITING_TO_RETRY,  // a connect failed; next try after the backoff
  STATUS_LOGIN_REFUSED      // the broker refused the username or password
};

inline const char* statusText(Status s) {
  switch (s) {
    case STATUS_IDLE: return "idle";
    case STATUS_NO_NETWORK: return "waiting for network";
    case STATUS_CONNECTING: return "connecting";
    case STATUS_ONLINE: return "online";
    case STATUS_WAITING_TO_RETRY: return "waiting to retry";
    case STATUS_LOGIN_REFUSED: return "login refused, check the device username and password";
  }
  return "?";
}

// ---------------------------------------------------------------------------
// Small helpers, all on caller-owned buffers.

/** Bounded copy that always ends with '\0'. Returns false when src was cut. */
inline bool copyText(char* dst, size_t size, const char* src) {
  if (!size) return false;
  size_t i = 0;
  for (; src && src[i] && i + 1 < size; i++) dst[i] = src[i];
  dst[i] = '\0';
  return !src || src[i] == '\0';
}

/**
 * A name the broker will accept as one topic level: not empty, and no
 * '+', '#', '$' (refused for accounts), '/', or control characters. The broker
 * closes the connection of a device that publishes where it may not, so bad
 * names are stopped here, before they leave the device.
 */
inline bool validLevel(const char* s, size_t maxLen) {
  if (!s || !*s) return false;
  size_t n = 0;
  for (const char* p = s; *p; p++, n++) {
    char c = *p;
    if (c == '+' || c == '#' || c == '$' || c == '/' || c == '|' || (unsigned char)c < 0x20) return false;
  }
  return n < maxLen;
}

/** A full topic for send() or on(): levels split by '/', each a valid level. */
inline bool validTopic(const char* s) {
  if (!s || !*s || *s == '$') return false;
  size_t n = 0;
  const char* levelStart = s;
  for (const char* p = s;; p++, n++) {
    if (*p == '/' || *p == '\0') {
      if (p == levelStart) return false;  // empty level: "a//b", "/a", "a/"
      if (!*p) break;
      levelStart = p + 1;
      continue;
    }
    char c = *p;
    if (c == '+' || c == '#' || (unsigned char)c < 0x20) return false;
  }
  return n < TOPIC_LEN;
}

/** Appends text, numbers and JSON pieces into a fixed buffer. ok() turns false on overflow. */
class Writer {
 public:
  Writer(char* buf, size_t size) : buf_(buf), size_(size), pos_(0), ok_(size > 0) {
    if (size_) buf_[0] = '\0';
  }
  Writer& put(char c) {
    if (pos_ + 1 < size_) {
      buf_[pos_++] = c;
      buf_[pos_] = '\0';
    } else {
      ok_ = false;
    }
    return *this;
  }
  Writer& put(const char* s) {
    while (s && *s) put(*s++);
    return *this;
  }
  Writer& putUInt(uint32_t v) {
    char tmp[11];
    int n = 0;
    do {
      tmp[n++] = (char)('0' + v % 10);
      v /= 10;
    } while (v);
    while (n) put(tmp[--n]);
    return *this;
  }
  Writer& putInt(int32_t v) {
    if (v < 0) {
      put('-');
      return putUInt((uint32_t)(-(int64_t)v));
    }
    return putUInt((uint32_t)v);
  }
  /**
   * A number with up to 3 decimals and no trailing zeros: 72.5, 0.125, -3.
   * No printf, so it works where printf has no float support (newlib-nano).
   * Values of 1e9 and above are written in exponent form. NaN and infinity
   * are not valid JSON and are refused (ok() turns false).
   */
  Writer& putFloat(float f) {
    if (f != f || f > 3.4e38f || f < -3.4e38f) {
      ok_ = false;
      return *this;
    }
    if (f < 0) {
      put('-');
      f = -f;
    }
    if (f >= 1e9f) {
      int e = 0;
      while (f >= 10.0f) {
        f /= 10.0f;
        e++;
      }
      writeFixed(f);
      put('e');
      return putInt(e);
    }
    return writeFixed(f);
  }
  /** A JSON string, quoted, with quotes, backslashes and control characters escaped. */
  Writer& putJsonString(const char* s) {
    put('"');
    for (; s && *s; s++) {
      unsigned char c = (unsigned char)*s;
      if (c == '"' || c == '\\') {
        put('\\');
        put((char)c);
      } else if (c < 0x20) {
        static const char hex[] = "0123456789abcdef";
        put("\\u00");
        put(hex[c >> 4]);
        put(hex[c & 15]);
      } else {
        put((char)c);
      }
    }
    return put('"');
  }
  bool ok() const { return ok_; }
  size_t length() const { return pos_; }

 private:
  Writer& writeFixed(float f) {
    // Round to 3 decimals in integer arithmetic.
    uint32_t whole = (uint32_t)f;
    uint32_t frac = (uint32_t)((f - (float)whole) * 1000.0f + 0.5f);
    if (frac >= 1000) {
      whole++;
      frac -= 1000;
    }
    putUInt(whole);
    if (frac) {
      put('.');
      char d[3] = {(char)('0' + frac / 100), (char)('0' + frac / 10 % 10), (char)('0' + frac % 10)};
      int last = 2;
      while (last > 0 && d[last] == '0') last--;
      for (int i = 0; i <= last; i++) put(d[i]);
    }
    return *this;
  }

  char* buf_;
  size_t size_;
  size_t pos_;
  bool ok_;
};

inline char* trimEnd(char* s) {
  size_t n = strlen(s);
  while (n && (s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == '\t')) s[--n] = '\0';
  return s;
}

/**
 * The value inside an incoming message. Rules in the portal send plain text
 * ("ON"); this library and apps send JSON ({"value":"ON"} or {"value":72.5}).
 * Both reach a handler as the same text: ON, 72.5. Works in place on buf.
 */
inline const char* extractValue(char* buf) {
  char* p = buf;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  if (*p != '{') return trimEnd(p);
  char* key = strstr(p, "\"value\"");
  if (!key) return trimEnd(p);
  char* q = key + 7;
  while (*q == ' ') q++;
  if (*q != ':') return trimEnd(p);
  q++;
  while (*q == ' ') q++;
  if (*q == '"') {
    char* start = ++q;
    char* w = q;
    for (; *q && *q != '"'; q++) {
      if (*q == '\\' && q[1]) q++;  // keep the escaped character, drop the backslash
      *w++ = *q;
    }
    *w = '\0';
    return start;
  }
  char* start = q;
  while (*q && *q != ',' && *q != '}' && *q != ' ') q++;
  *q = '\0';
  return start;
}

static const uint8_t ID_LEN = 33;  // a command's id, as the broker sends it (letters, digits, - and _)

/** Where the value of "key" starts in a small JSON object (key given with its quotes), or 0. */
inline const char* jsonField(const char* json, const char* key) {
  const char* k = strstr(json, key);
  if (!k) return 0;
  k += strlen(key);
  while (*k == ' ') k++;
  if (*k != ':') return 0;
  k++;
  while (*k == ' ') k++;
  return k;
}

/** "exp" as Unix seconds (milliseconds are understood too), or false when there is none. */
inline bool jsonExpiry(const char* json, uint32_t* out) {
  const char* p = jsonField(json, "\"exp\"");
  if (!p || *p < '0' || *p > '9') return false;
  uint64_t v = 0;
  for (uint8_t n = 0; *p >= '0' && *p <= '9'; p++, n++) {
    if (n >= 15) return false;
    v = v * 10u + (uint64_t)(*p - '0');
  }
  if (v >= 1000000000000ull) v /= 1000u;
  if (v > 0xFFFFFFFFull) return false;
  *out = (uint32_t)v;
  return true;
}

/** "id" copied into out when it's plain (letters, digits, - and _, shorter than ID_LEN). */
inline bool jsonId(const char* json, char* out) {
  const char* p = jsonField(json, "\"id\"");
  if (!p || *p != '"') return false;
  p++;
  uint8_t n = 0;
  for (; *p && *p != '"'; p++) {
    char ch = *p;
    bool plain = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    if (!plain || n + 1 >= ID_LEN) return false;
    out[n++] = ch;
  }
  if (*p != '"' || !n) return false;
  out[n] = '\0';
  return true;
}


// ---------------------------------------------------------------------------

template <uint8_t MaxReadings, uint8_t MaxCommands, uint16_t BufferSize>
class BasicClient {
  static_assert(MaxReadings > 0 && BufferSize > 0, "PulseBrokerClient needs at least one reading slot and one buffer slot");
 public:
  typedef float (*ReadFn)();
  typedef void (*CommandFn)(const char* value);
  typedef void (*ListenFn)(const char* value);
  typedef void (*StatusFn)(Status status);
  typedef void (*LogFn)(const char* line);

 private:
  struct Reading {
    char name[ITEM_LEN];
    char unit[UNIT_LEN];
    ReadFn fn;
    uint32_t everyMs;
    uint32_t lastRunMs;
    bool hasRun;
    bool hasRange;
    float lo, hi;
    float delta;
    bool hasSent;
    float lastQueued;
  };
  struct Command {
    char name[ITEM_LEN];
    char options[OPTIONS_LEN];
    CommandFn fn;
  };
  struct Listen {
    char topic[TOPIC_LEN];
    ListenFn fn;
  };
  struct Event {
    char name[ITEM_LEN];
    char values[OPTIONS_LEN];
  };
  struct Entry {
    float value;
    uint32_t takenMs;
    uint32_t takenEpoch;  // 0 when the clock wasn't known yet
    uint8_t reading;
  };

 public:

  /** What reading() returns, so labels can follow: .unit("%").range(0, 100). */
  class ReadingRef {
   public:
    explicit ReadingRef(void* slot) : slot_(slot) {}
    ReadingRef& unit(const char* u) {
      if (slot_) copyText(s()->unit, UNIT_LEN, u);
      return *this;
    }
    ReadingRef& range(float lo, float hi) {
      if (slot_) {
        s()->lo = lo;
        s()->hi = hi;
        s()->hasRange = true;
      }
      return *this;
    }
    /** Publish only when the value has moved by at least delta since the last one sent. */
    ReadingRef& onChange(float delta) {
      if (slot_) s()->delta = delta < 0 ? -delta : delta;
      return *this;
    }
    bool ok() const { return slot_ != 0; }

   private:
    typename BasicClient::Reading* s() { return static_cast<typename BasicClient::Reading*>(slot_); }
    void* slot_;
  };

  class CommandRef {
   public:
    explicit CommandRef(void* slot) : slot_(slot) {}
    /** The values the portal offers for this command, e.g. options("ON", "OFF"). */
    CommandRef& options(const char* a, const char* b = 0, const char* c = 0, const char* d = 0) {
      if (slot_) BasicClient::joinOptions(s()->options, a, b, c, d);
      return *this;
    }
    bool ok() const { return slot_ != 0; }

   private:
    typename BasicClient::Command* s() { return static_cast<typename BasicClient::Command*>(slot_); }
    void* slot_;
  };

  BasicClient(Transport& transport, const char* username, const char* password)
      : t_(transport),
        username_(username),
        password_(password),
        host_(PBC_DEFAULT_HOST),
        port_(PBC_DEFAULT_PORT),
        keepAlive_(30),
        ratePerSecond_(5),
        readingCount_(0),
        commandCount_(0),
        listenCount_(0),
        eventCount_(0),
        head_(0),
        count_(0),
        dropped_(0),
        status_(STATUS_IDLE),
        begun_(false),
        backoffMs_(0),
        nextAttemptMs_(0),
        onlineSinceMs_(0),
        listenOnly_(false),
        sendRefusedLogged_(false),
        tokensMilli_(0),
        lastRefillMs_(0),
        statusFn_(0),
        logFn_(0),
        configErrors_(0),
        inCommand_(false),
        failed_(false) {
    failWhy_[0] = '\0';
    // Default device name: the username without its "pb_" start.
    const char* n = username ? username : "";
    if (n[0] == 'p' && n[1] == 'b' && n[2] == '_') n += 3;
    if (!copyText(name_, NAME_LEN, n) || !validLevel(name_, NAME_LEN)) copyText(name_, NAME_LEN, "device");
    clientId_[0] = '\0';
  }

  // --- setup, before begin() ----------------------------------------------

  /** First part of every topic: name("tank1") gives tank1/level. */
  bool name(const char* deviceName) {
    if (!validLevel(deviceName, NAME_LEN)) return configError("device name not allowed");
    copyText(name_, NAME_LEN, deviceName);
    return true;
  }
  const char* name() const { return name_; }

  /** Another broker address, for testing or a private hub. */
  void server(const char* host, uint16_t port) {
    host_ = host;
    port_ = port;
  }
  /** Seconds between keepalives. "Goes offline" rules fire within about 1.5 of these. */
  void keepAlive(uint16_t seconds) { keepAlive_ = seconds < 5 ? 5 : seconds; }
  /** Messages per second this device may send. The Free plan allows 5. */
  void maxRate(uint8_t perSecond) { ratePerSecond_ = perSecond ? perSecond : 1; }

  /**
   * For a device whose role in the portal is "Only listen": it sends nothing,
   * not even its online status or description, because the broker cuts off a
   * listen-only device the moment it sends. Commands and on() still work.
   */
  bool listenOnly() {
    listenOnly_ = true;
    if (readingCount_) return configError("a listen-only device can't have readings");
    return true;
  }
  bool isListenOnly() const { return listenOnly_; }

  ReadingRef reading(const char* readingName, ReadFn fn, uint32_t everyMs) {
    if (listenOnly_) {
      configError("a listen-only device can't have readings");
      return ReadingRef(0);
    }
    if (!fn || !validLevel(readingName, ITEM_LEN) || !strcmp(readingName, "cmd") || !strcmp(readingName, "status") ||
        !strcmp(readingName, "meta")) {
      configError("reading name not allowed");
      return ReadingRef(0);
    }
    if (findReading(readingName) >= 0 || findEvent(readingName) >= 0 || readingCount_ >= MaxReadings) {
      configError(readingCount_ >= MaxReadings ? "too many readings; raise the first template number" : "reading name used twice");
      return ReadingRef(0);
    }
    Reading& r = readings_[readingCount_++];
    memset(&r, 0, sizeof(r));
    copyText(r.name, ITEM_LEN, readingName);
    r.fn = fn;
    r.everyMs = everyMs < 100 ? 100 : everyMs;
    return ReadingRef(&r);
  }

  /**
   * Call inside a command handler when the device couldn't do it. If the
   * sender asked for a confirmation, it gets "couldn't" with this reason
   * instead of "done", and the portal shows it as a problem.
   */
  void commandFailed(const char* why) {
    if (!inCommand_) return;
    failed_ = true;
    uint8_t n = 0;
    for (; why && *why && (size_t)n + 1 < sizeof(failWhy_); why++) {
      char ch = *why;
      failWhy_[n++] = (ch == '"' || ch == '\\' || (unsigned char)ch < 0x20) ? ' ' : ch;
    }
    failWhy_[n] = '\0';
  }

  CommandRef command(const char* commandName, CommandFn handler) {
    if (!handler || !validLevel(commandName, ITEM_LEN)) {
      configError("command name not allowed");
      return CommandRef(0);
    }
    if (findCommand(commandName) >= 0 || commandCount_ >= MaxCommands) {
      configError(commandCount_ >= MaxCommands ? "too many commands; raise the second template number" : "command name used twice");
      return CommandRef(0);
    }
    Command& c = commands_[commandCount_++];
    memset(&c, 0, sizeof(c));
    copyText(c.name, ITEM_LEN, commandName);
    c.fn = handler;
    return CommandRef(&c);
  }

  /**
   * Something the device sends now and then, not on a schedule, such as a
   * button press: event("button", "pressed"). Declaring it puts it in the
   * device's description, so the portal offers it (and its values) in
   * automations before it has ever happened. Send it with send("button", "pressed").
   */
  bool event(const char* eventName, const char* a = 0, const char* b = 0, const char* c = 0, const char* d = 0) {
    if (listenOnly_) return configError("a listen-only device can't send events");
    if (!validLevel(eventName, ITEM_LEN) || !strcmp(eventName, "cmd") || !strcmp(eventName, "status") ||
        !strcmp(eventName, "meta") || findReading(eventName) >= 0)
      return configError("event name not allowed");
    if (findEvent(eventName) >= 0 || eventCount_ >= PBC_MAX_EVENTS)
      return configError(eventCount_ >= PBC_MAX_EVENTS ? "too many events; raise PBC_MAX_EVENTS" : "event name used twice");
    Event& e = events_[eventCount_++];
    memset(&e, 0, sizeof(e));
    copyText(e.name, ITEM_LEN, eventName);
    joinOptions(e.values, a, b, c, d);
    return true;
  }

  /** Listens to a full topic in the same account, e.g. on("tank1/level", fn). */
  bool on(const char* topic, ListenFn handler) {
    if (!handler || !validTopic(topic)) return configError("listen topic not allowed");
    if (listenCount_ >= MaxCommands) return configError("too many listeners; raise the second template number");
    Listen& l = listens_[listenCount_++];
    copyText(l.topic, TOPIC_LEN, topic);
    l.fn = handler;
    if (t_.connected()) t_.subscribe(l.topic);
    return true;
  }

  void onStatus(StatusFn fn) { statusFn_ = fn; }
  void onLog(LogFn fn) { logFn_ = fn; }

  void begin() {
    // The client ID only has to be unique within the account; the broker keeps accounts apart.
    Writer w(clientId_, sizeof(clientId_));
    w.put(name_).put('-');
    w.putUInt(t_.random32() & 0xFFFF);
    t_.setMessageHandler(&BasicClient::messageTrampoline, this);
    t_.networkBegin();
    begun_ = true;
    uint32_t now = t_.millisNow();
    lastRefillMs_ = now;
    tokensMilli_ = (uint32_t)ratePerSecond_ * 1000;
    nextAttemptMs_ = now;
    setStatus(STATUS_NO_NETWORK);
    if (configErrors_) log("setup has errors; see the lines above");
  }

  /** Call from loop(). Returns quickly, except during a connect's TLS handshake. */
  void loop() {
    if (!begun_) return;
    uint32_t now = t_.millisNow();
    takeReadings(now);
    refill(now);

    if (!t_.networkUp()) {
      if (status_ == STATUS_ONLINE) t_.disconnect();
      setStatus(STATUS_NO_NETWORK);
      return;
    }
    if (!t_.connected()) {
      if (status_ == STATUS_ONLINE && (uint32_t)(now - onlineSinceMs_) < PBC_EARLY_DROP_MS) {
        // Cut off right after sign-in: most likely the device sent where its
        // role or topics don't allow. Trying again at once would only repeat it.
        log("the broker closed the connection right after sign-in; check the device's role and topics in the portal "
            "(a device that only listens needs listenOnly())");
        scheduleRetry(now);
      } else if (status_ == STATUS_ONLINE || status_ == STATUS_NO_NETWORK) {
        // Just lost the session, or the network just came back: try now.
        if (status_ == STATUS_ONLINE) log("connection lost");
        nextAttemptMs_ = now;
        setStatus(STATUS_WAITING_TO_RETRY);
      }
      if ((int32_t)(now - nextAttemptMs_) < 0) return;
      tryConnect();
      if (!t_.connected()) return;
    }
    // A session that has lasted is a good one: the next loss retries at once.
    if (backoffMs_ && (uint32_t)(now - onlineSinceMs_) >= PBC_EARLY_DROP_MS) backoffMs_ = 0;
    t_.poll();
    if (t_.connected()) drain();
  }

  /**
   * Sends a value now. A plain name goes under this device (send("door", 1)
   * gives <device>/door); a name with '/' is a full topic (send("tank1/cmd/pump", "OFF")).
   * Numbers go as {"value":...}; text goes as it is, so rules can match it.
   * Returns false when offline or over the send rate; send() is not buffered.
   */
  bool send(const char* nameOrTopic, float value) {
    char payload[PAYLOAD_LEN];
    Writer w(payload, sizeof(payload));
    w.put("{\"value\":").putFloat(value);
    uint32_t ts = t_.epochNow();
    if (ts) w.put(",\"ts\":").putUInt(ts);
    w.put('}');
    if (!w.ok()) return false;
    return sendRaw(nameOrTopic, payload);
  }
  bool send(const char* nameOrTopic, double value) { return send(nameOrTopic, (float)value); }
  bool send(const char* nameOrTopic, int value) { return send(nameOrTopic, (float)value); }
  bool send(const char* nameOrTopic, const char* text) { return sendRaw(nameOrTopic, text ? text : ""); }

  // --- state ---------------------------------------------------------------

  bool connected() { return status_ == STATUS_ONLINE && t_.connected(); }
  Status status() const { return status_; }
  /** Readings waiting in the offline buffer. */
  uint16_t buffered() const { return count_; }
  /** Readings dropped because the offline buffer was full. */
  uint32_t dropped() const { return dropped_; }
  /** Mistakes in setup (bad names, too many readings). 0 when all is well. */
  uint8_t configErrors() const { return configErrors_; }

  /** The <device>/meta message, as it will be sent. For tests and the portal snippet. */
  bool buildMeta(char* out, size_t size) const {
    Writer w(out, size);
    w.put("{\"lib\":\"PulseBrokerClient\",\"v\":\"" PULSEBROKERCLIENT_VERSION "\",\"readings\":[");
    for (uint8_t i = 0; i < readingCount_; i++) {
      const Reading& r = readings_[i];
      if (i) w.put(',');
      w.put("{\"name\":").putJsonString(r.name).put(",\"every\":").putUInt(r.everyMs);
      if (r.unit[0]) w.put(",\"unit\":").putJsonString(r.unit);
      if (r.hasRange) {
        w.put(",\"min\":").putFloat(r.lo).put(",\"max\":").putFloat(r.hi);
      }
      w.put('}');
    }
    w.put("],\"commands\":[");
    for (uint8_t i = 0; i < commandCount_; i++) {
      const Command& c = commands_[i];
      if (i) w.put(',');
      w.put("{\"name\":").putJsonString(c.name);
      if (c.options[0]) putOptions(w.put(",\"options\":"), c.options);
      w.put('}');
    }
    w.put("],\"events\":[");
    for (uint8_t i = 0; i < eventCount_; i++) {
      const Event& e = events_[i];
      if (i) w.put(',');
      w.put("{\"name\":").putJsonString(e.name);
      if (e.values[0]) putOptions(w.put(",\"values\":"), e.values);
      w.put('}');
    }
    w.put("]}");
    return w.ok();
  }

 private:
  bool configError(const char* what) {
    if (configErrors_ < 255) configErrors_++;
    log(what);
    return false;
  }

  void log(const char* line) {
    if (logFn_) logFn_(line);
  }

  void setStatus(Status s) {
    if (s == status_) return;
    status_ = s;
    if (logFn_) {
      char line[80];
      Writer w(line, sizeof(line));
      w.put("PulseBrokerClient: ").put(statusText(s));
      logFn_(line);
    }
    if (statusFn_) statusFn_(s);
  }

  int findReading(const char* n) const {
    for (uint8_t i = 0; i < readingCount_; i++)
      if (!strcmp(readings_[i].name, n)) return i;
    return -1;
  }
  int findEvent(const char* n) const {
    for (uint8_t i = 0; i < eventCount_; i++)
      if (!strcmp(events_[i].name, n)) return i;
    return -1;
  }
  /** "ON|OFF" from up to four values; empty if they don't fit. */
  static void joinOptions(char* out, const char* a, const char* b, const char* c, const char* d) {
    Writer w(out, OPTIONS_LEN);
    const char* all[4] = {a, b, c, d};
    for (int i = 0; i < 4; i++) {
      if (!all[i] || !validLevel(all[i], OPTIONS_LEN)) continue;
      if (w.length()) w.put('|');
      w.put(all[i]);
    }
    if (!w.ok()) out[0] = '\0';
  }
  /** "ON|OFF" as the JSON array ["ON","OFF"]. */
  static void putOptions(Writer& w, const char* joined) {
    w.put('[');
    char one[OPTIONS_LEN];
    uint8_t n = 0;
    bool first = true;
    for (const char* p = joined;; p++) {
      if (*p == '|' || *p == '\0') {
        one[n] = '\0';
        if (!first) w.put(',');
        w.putJsonString(one);
        first = false;
        n = 0;
        if (!*p) break;
      } else if (n + 1 < OPTIONS_LEN) {
        one[n++] = *p;
      }
    }
    w.put(']');
  }
  int findCommand(const char* n) const {
    for (uint8_t i = 0; i < commandCount_; i++)
      if (!strcmp(commands_[i].name, n)) return i;
    return -1;
  }

  bool topicFor(char* out, const char* a, const char* b = 0, const char* c = 0) const {
    Writer w(out, TOPIC_LEN);
    w.put(a);
    if (b) w.put('/').put(b);
    if (c) w.put('/').put(c);
    return w.ok();
  }

  // --- readings and the offline buffer ---------------------------------------

  void takeReadings(uint32_t now) {
    for (uint8_t i = 0; i < readingCount_; i++) {
      Reading& r = readings_[i];
      if (r.hasRun && (uint32_t)(now - r.lastRunMs) < r.everyMs) continue;
      r.hasRun = true;
      r.lastRunMs = now;
      float v = r.fn();
      if (v != v) continue;  // NaN: the sensor had nothing to give
      if (r.delta > 0 && r.hasSent) {
        float d = v - r.lastQueued;
        if (d < 0) d = -d;
        if (d < r.delta) continue;
      }
      r.hasSent = true;
      r.lastQueued = v;
      push(i, v, now);
    }
  }

  void push(uint8_t reading, float v, uint32_t now) {
    if (count_ == BufferSize) {  // full: the oldest reading makes room
      head_ = (uint16_t)((head_ + 1) % BufferSize);
      count_--;
      dropped_++;
    }
    Entry& e = buffer_[(head_ + count_) % BufferSize];
    e.reading = reading;
    e.value = v;
    e.takenMs = now;
    e.takenEpoch = t_.epochNow();
    count_++;
  }

  void refill(uint32_t now) {
    uint32_t elapsed = now - lastRefillMs_;
    lastRefillMs_ = now;
    uint32_t cap = (uint32_t)ratePerSecond_ * 1000;
    // elapsed ms * rate msg/s = milli-messages; capped so a long pause can't overflow.
    uint32_t add = elapsed > 60000 ? cap : elapsed * ratePerSecond_;
    tokensMilli_ = tokensMilli_ + add > cap ? cap : tokensMilli_ + add;
  }

  bool takeToken() {
    if (tokensMilli_ < 1000) return false;
    tokensMilli_ -= 1000;
    return true;
  }

  /** Sends buffered readings, oldest first, as fast as the rate limit allows. */
  void drain() {
    while (count_ && t_.connected()) {
      if (tokensMilli_ < 1000) return;
      const Entry& e = buffer_[head_];
      char topic[TOPIC_LEN];
      char payload[PAYLOAD_LEN];
      if (e.reading >= readingCount_ || !topicFor(topic, name_, readings_[e.reading].name) ||
          !readingPayload(payload, sizeof(payload), e)) {
        popFront();  // can't ever be sent; don't block the rest behind it
        continue;
      }
      if (!t_.publish(topic, payload, false)) return;  // try again next loop
      takeToken();
      popFront();
    }
  }

  void popFront() {
    head_ = (uint16_t)((head_ + 1) % BufferSize);
    count_--;
  }

  bool readingPayload(char* out, size_t size, const Entry& e) {
    Writer w(out, size);
    w.put("{\"value\":").putFloat(e.value);
    uint32_t ts = e.takenEpoch;
    if (!ts) {
      // Taken before the clock was known: work back from now, if now is known.
      uint32_t nowEpoch = t_.epochNow();
      uint32_t ageS = (t_.millisNow() - e.takenMs) / 1000;
      if (nowEpoch > ageS) ts = nowEpoch - ageS;
    }
    if (ts) w.put(",\"ts\":").putUInt(ts);
    w.put('}');
    return w.ok();
  }

  bool sendRaw(const char* nameOrTopic, const char* payload) {
    if (listenOnly_) {
      if (!sendRefusedLogged_) log("send() does nothing on a listen-only device");
      sendRefusedLogged_ = true;
      return false;
    }
    char topic[TOPIC_LEN];
    if (strchr(nameOrTopic ? nameOrTopic : "", '/')) {
      if (!validTopic(nameOrTopic)) return false;
      copyText(topic, TOPIC_LEN, nameOrTopic);
    } else {
      if (!validLevel(nameOrTopic, ITEM_LEN) || !topicFor(topic, name_, nameOrTopic)) return false;
    }
    if (!connected()) return false;
    refill(t_.millisNow());
    if (tokensMilli_ < 1000) return false;
    if (!t_.publish(topic, payload, false)) return false;
    takeToken();
    return true;
  }

  // --- connecting ------------------------------------------------------------

  void tryConnect() {
    setStatus(STATUS_CONNECTING);
    char statusTopic[TOPIC_LEN];
    topicFor(statusTopic, name_, "status");
    ConnectOptions o;
    o.host = host_;
    o.port = port_;
    o.clientId = clientId_;
    o.username = username_;
    o.password = password_;
    // A listen-only device has no will: the broker would drop it anyway.
    o.willTopic = listenOnly_ ? 0 : statusTopic;
    o.willPayload = listenOnly_ ? 0 : "offline";
    o.willRetain = !listenOnly_;
    o.keepAliveSeconds = keepAlive_;
    int rc = t_.connect(o);
    uint32_t now = t_.millisNow();
    if (rc == CONNECT_OK && t_.connected()) {
      // backoffMs_ is cleared once the session has lasted PBC_EARLY_DROP_MS (see loop()).
      onlineSinceMs_ = now;
      setStatus(STATUS_ONLINE);
      announce(statusTopic);
      return;
    }
    if (rc == CONNECT_BAD_CREDENTIALS || rc == CONNECT_NOT_AUTHORISED) {
      uint32_t wait = nextBackoff();
      if (wait < 30000) wait = 30000;  // a wrong password won't fix itself in a second
      nextAttemptMs_ = now + wait;
      setStatus(STATUS_LOGIN_REFUSED);
      return;
    }
    scheduleRetry(now);
  }

  // Backoff: 1 s, 2 s, 4 s ... up to 60 s, each with random jitter so a
  // whole site of devices doesn't come back at the same second.
  uint32_t nextBackoff() {
    backoffMs_ = backoffMs_ ? backoffMs_ * 2 : 1000;
    if (backoffMs_ > 60000) backoffMs_ = 60000;
    return backoffMs_ / 2 + t_.random32() % (backoffMs_ / 2 + 1);
  }
  void scheduleRetry(uint32_t now) {
    nextAttemptMs_ = now + nextBackoff();
    setStatus(STATUS_WAITING_TO_RETRY);
  }

  /** Online: say so, describe this device, and subscribe to its commands. */
  void announce(const char* statusTopic) {
    char topic[TOPIC_LEN];
    if (!listenOnly_) {
      t_.publish(statusTopic, "online", true);
      char meta[PBC_META_SIZE];
      if (buildMeta(meta, sizeof(meta)) && topicFor(topic, name_, "meta")) {
        t_.publish(topic, meta, true);
      } else {
        log("meta message too large; raise PBC_META_SIZE");
      }
      // status and meta count against the broker's rate limit too.
      takeToken();
      takeToken();
    }
    // One exact subscription per command, so the portal lists each one as a
    // device that listens (it doesn't offer wildcard subscriptions).
    for (uint8_t i = 0; i < commandCount_; i++)
      if (topicFor(topic, name_, "cmd", commands_[i].name)) t_.subscribe(topic);
    for (uint8_t i = 0; i < listenCount_; i++) t_.subscribe(listens_[i].topic);
  }

  // --- incoming --------------------------------------------------------------

  static void messageTrampoline(void* ctx, const char* topic, const uint8_t* payload, unsigned int length) {
    static_cast<BasicClient*>(ctx)->onMessage(topic, payload, length);
  }

  void onMessage(const char* topic, const uint8_t* payload, unsigned int length) {
    char buf[PBC_MAX_PAYLOAD];
    unsigned int n = length < sizeof(buf) - 1 ? length : (unsigned int)(sizeof(buf) - 1);
    memcpy(buf, payload, n);
    buf[n] = '\0';

    // <device>/cmd/<name>
    size_t nameLen = strlen(name_);
    if (!strncmp(topic, name_, nameLen) && !strncmp(topic + nameLen, "/cmd/", 5)) {
      int i = findCommand(topic + nameLen + 5);
      if (i >= 0) {
        runCommand(i, topic, buf);
        return;
      }
    }
    for (uint8_t i = 0; i < listenCount_; i++) {
      if (!strcmp(listens_[i].topic, topic)) {
        listens_[i].fn(extractValue(buf));
        return;
      }
    }
  }

  /**
   * A command as a portal automation or the Node tool sends it: plain text, or
   * {"value": .., "exp": .., "id": ..}. One whose "exp" has passed is skipped
   * (the clock must be known); one with an "id" is answered on <topic>/ack.
   */
  void runCommand(int i, const char* topic, char* buf) {
    if (!buf[0]) return;  // an empty message only clears a kept command
    const char* p = buf;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    char id[ID_LEN];
    bool hasId = false;
    if (*p == '{') {
      hasId = jsonId(p, id);
      uint32_t exp = 0;
      uint32_t now = t_.epochNow();
      if (jsonExpiry(p, &exp) && now && exp < now) {
        log("skipped a command that expired before it arrived");
        if (hasId) confirm(topic, id, "expired before it arrived");
        return;
      }
    }
    inCommand_ = true;
    failed_ = false;
    failWhy_[0] = '\0';
    commands_[i].fn(extractValue(buf));
    inCommand_ = false;
    if (hasId) confirm(topic, id, failed_ ? (failWhy_[0] ? failWhy_ : "failed") : 0);
  }

  /** {"id":"..","ok":true} on <command topic>/ack; a listen-only device may send this too. */
  void confirm(const char* topic, const char* id, const char* why) {
    char ack[TOPIC_LEN + 4];
    size_t n = strlen(topic);
    if (n + 4 >= sizeof(ack)) return;
    memcpy(ack, topic, n);
    memcpy(ack + n, "/ack", 5);
    char body[ID_LEN + sizeof(failWhy_) + 40];
    size_t w = 0;
    w = append(body, sizeof(body), w, "{\"id\":\"");
    w = append(body, sizeof(body), w, id);
    w = append(body, sizeof(body), w, why ? "\",\"ok\":false,\"error\":\"" : "\",\"ok\":true}");
    if (why) {
      w = append(body, sizeof(body), w, why);
      w = append(body, sizeof(body), w, "\"}");
    }
    if (!t_.publish(ack, body, false)) log("could not send the confirmation");
    takeToken();
  }

  static size_t append(char* out, size_t cap, size_t at, const char* text) {
    while (*text && at + 1 < cap) out[at++] = *text++;
    out[at] = '\0';
    return at;
  }

  Transport& t_;
  const char* username_;
  const char* password_;
  const char* host_;
  uint16_t port_;
  uint16_t keepAlive_;
  uint8_t ratePerSecond_;

  char name_[NAME_LEN];
  char clientId_[NAME_LEN + 8];

  Reading readings_[MaxReadings];
  uint8_t readingCount_;
  Command commands_[MaxCommands ? MaxCommands : 1];
  uint8_t commandCount_;
  Listen listens_[MaxCommands ? MaxCommands : 1];
  uint8_t listenCount_;
  Event events_[PBC_MAX_EVENTS ? PBC_MAX_EVENTS : 1];
  uint8_t eventCount_;

  Entry buffer_[BufferSize];
  uint16_t head_;
  uint16_t count_;
  uint32_t dropped_;

  Status status_;
  bool begun_;
  uint32_t backoffMs_;
  uint32_t nextAttemptMs_;
  uint32_t onlineSinceMs_;
  bool listenOnly_;
  bool sendRefusedLogged_;
  uint32_t tokensMilli_;
  uint32_t lastRefillMs_;
  StatusFn statusFn_;
  LogFn logFn_;
  uint8_t configErrors_;
  bool inCommand_;
  bool failed_;
  char failWhy_[48];
};

}  // namespace pbc

#endif
