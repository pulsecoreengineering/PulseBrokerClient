// Host tests for the PulseBrokerClient core: no board, no network.
// A fake transport records what the core publishes and lets each test
// control the network, the broker's answers and the clocks.
//
// Run: test/host/run.sh
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "../../src/pbc/Core.h"

static int failures = 0;
static int checks = 0;
#define CHECK(cond)                                                     \
  do {                                                                  \
    checks++;                                                           \
    if (!(cond)) {                                                      \
      failures++;                                                       \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
    }                                                                   \
  } while (0)
#define CHECK_STR(a, b)                                                                  \
  do {                                                                                   \
    checks++;                                                                            \
    std::string _a = (a), _b = (b);                                                      \
    if (_a != _b) {                                                                      \
      failures++;                                                                        \
      printf("  FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, _a.c_str(), _b.c_str()); \
    }                                                                                    \
  } while (0)

struct Msg {
  std::string topic, payload;
  bool retain;
};

class FakeTransport : public pbc::Transport {
 public:
  FakeTransport()
      : handler(0), ctx(0), net(true), conn(false), connectResult(0), connectCalls(0), now(1000), epoch(0),
        rnd(12345), publishOk(true), networkBegun(false) {}
  void setMessageHandler(MessageFn fn, void* c) override {
    handler = fn;
    ctx = c;
  }
  void networkBegin() override { networkBegun = true; }
  bool networkUp() override { return net; }
  int connect(const pbc::ConnectOptions& o) override {
    connectCalls++;
    last = o;
    willTopic = o.willTopic ? o.willTopic : "";
    willPayload = o.willPayload ? o.willPayload : "";
    clientId = o.clientId;
    host = o.host;
    if (connectResult == 0) conn = true;
    return connectResult;
  }
  bool connected() override { return conn; }
  void disconnect() override { conn = false; }
  bool publish(const char* topic, const char* payload, bool retain) override {
    if (!conn || !publishOk) return false;
    Msg m;
    m.topic = topic;
    m.payload = payload;
    m.retain = retain;
    sent.push_back(m);
    return true;
  }
  bool subscribe(const char* f) override {
    subs.push_back(f);
    return true;
  }
  void poll() override {}
  uint32_t millisNow() override { return now; }
  uint32_t epochNow() override { return epoch; }
  uint32_t random32() override {
    rnd = rnd * 1103515245u + 12345u;
    return rnd;
  }

  void deliver(const char* topic, const char* payload) {
    handler(ctx, topic, (const uint8_t*)payload, (unsigned)strlen(payload));
  }
  std::vector<Msg> take() {
    std::vector<Msg> out;
    out.swap(sent);
    return out;
  }
  std::vector<Msg> takeReadings(const std::string& prefix) {
    std::vector<Msg> out;
    for (size_t i = 0; i < sent.size(); i++)
      if (sent[i].topic.compare(0, prefix.size(), prefix) == 0) out.push_back(sent[i]);
    sent.clear();
    return out;
  }

  MessageFn handler;
  void* ctx;
  bool net, conn;
  int connectResult;
  int connectCalls;
  uint32_t now, epoch, rnd;
  bool publishOk, networkBegun;
  pbc::ConnectOptions last;
  std::string willTopic, willPayload, clientId, host;
  std::vector<Msg> sent;
  std::vector<std::string> subs;
};

typedef pbc::BasicClient<4, 2, 8> Client;

static float levelValue = 72.5f;
static float readLevel() { return levelValue; }
static float tempValue = 21.0f;
static float readTemp() { return tempValue; }
static std::string lastCommand;
static int commandCalls = 0;
static void onPump(const char* v) {
  lastCommand = v;
  commandCalls++;
}
static std::string lastHeard;
static void onHeard(const char* v) { lastHeard = v; }
static std::vector<std::string> logLines;
static void onLog(const char* l) { logLines.push_back(l); }

template <class C>
static void run(C& c, FakeTransport& t, uint32_t ms, uint32_t step = 100) {
  for (uint32_t x = 0; x < ms; x += step) {
    t.now += step;
    c.loop();
  }
}

// ---------------------------------------------------------------------------

static void testNamesAndTopics() {
  printf("names and topics\n");
  FakeTransport t;
  Client c(t, "pb_0123456789abcdef", "secret");
  CHECK_STR(c.name(), "0123456789abcdef");
  CHECK(c.name("tank1"));
  CHECK(!c.name("tank/1"));
  CHECK(!c.name("t+1"));
  CHECK(!c.name("#"));
  CHECK(!c.name("$SYS"));
  CHECK(!c.name(""));
  CHECK_STR(c.name(), "tank1");

  Client d(t, "someone", "x");
  CHECK_STR(d.name(), "someone");
}

static void testConnectAnnounce() {
  printf("connect: will, status, meta, subscriptions\n");
  FakeTransport t;
  Client c(t, "pb_abc", "secret");
  c.name("tank1");
  c.reading("level", readLevel, 2000).unit("%").range(0, 100);
  c.command("pump", onPump).options("ON", "OFF");
  c.on("tank2/level", onHeard);
  c.begin();
  CHECK(t.networkBegun);
  c.loop();
  CHECK(t.connectCalls == 1);
  CHECK_STR(t.willTopic, "tank1/status");
  CHECK_STR(t.willPayload, "offline");
  CHECK(t.last.willRetain);
  CHECK(t.last.keepAliveSeconds == 30);
  CHECK_STR(t.host, "mqtt.pulsecoreengineering.com");
  CHECK(t.last.port == 17513);
  CHECK_STR(std::string(t.last.username), "pb_abc");
  CHECK(c.status() == pbc::STATUS_ONLINE);
  CHECK(c.connected());

  std::vector<Msg> m = t.take();
  bool sawStatus = false, sawMeta = false;
  for (size_t i = 0; i < m.size(); i++) {
    if (m[i].topic == "tank1/status") {
      sawStatus = true;
      CHECK_STR(m[i].payload, "online");
      CHECK(m[i].retain);
    }
    if (m[i].topic == "tank1/meta") {
      sawMeta = true;
      CHECK(m[i].retain);
      CHECK_STR(m[i].payload,
                "{\"lib\":\"PulseBrokerClient\",\"v\":\"" PULSEBROKERCLIENT_VERSION
                "\",\"readings\":[{\"name\":\"level\",\"every\":2000,\"unit\":\"%\",\"min\":0,\"max\":100}],"
                "\"commands\":[{\"name\":\"pump\",\"options\":[\"ON\",\"OFF\"]}],\"events\":[]}");
    }
  }
  CHECK(sawStatus);
  CHECK(sawMeta);
  CHECK(t.subs.size() == 2);
  if (t.subs.size() == 2) {
    CHECK_STR(t.subs[0], "tank1/cmd/pump");
    CHECK_STR(t.subs[1], "tank2/level");
  }
}

static void testReadingsJson() {
  printf("readings: JSON, ts, schedule\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  c.name("tank1");
  c.reading("level", readLevel, 2000);
  levelValue = 72.5f;
  c.begin();
  c.loop();  // connects; first reading taken at once
  std::vector<Msg> m = t.takeReadings("tank1/level");
  CHECK(m.size() == 1);
  if (m.size() == 1) {
    CHECK_STR(m[0].payload, "{\"value\":72.5}");  // clock unknown: no ts
    CHECK(!m[0].retain);
  }
  t.epoch = 1767139200;  // 2026-12-31 00:00 UTC
  run(c, t, 1900);
  CHECK(t.takeReadings("tank1/level").empty());  // not due yet
  run(c, t, 200);
  m = t.takeReadings("tank1/level");
  CHECK(m.size() == 1);
  if (m.size() == 1) CHECK_STR(m[0].payload, "{\"value\":72.5,\"ts\":1767139200}");
}

static void testNumbers() {
  printf("number formatting\n");
  struct Case {
    float v;
    const char* want;
  } cases[] = {{0, "0"},         {1, "1"},           {72.5f, "72.5"},       {-3, "-3"},          {0.125f, "0.125"},
               {0.0004f, "0"},   {99.9996f, "100"},  {1234567.0f, "1234567"}, {-0.5f, "-0.5"},     {3e9f, "3e9"},
               {1.5e12f, "1.5e12"}};
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    char buf[32];
    pbc::Writer w(buf, sizeof(buf));
    w.putFloat(cases[i].v);
    CHECK(w.ok());
    CHECK_STR(buf, cases[i].want);
  }
  char buf[32];
  pbc::Writer w(buf, sizeof(buf));
  float nan = 0.0f / 0.0f;
  w.putFloat(nan);
  CHECK(!w.ok());

  char small[6];
  pbc::Writer s(small, sizeof(small));
  s.put("abcdefgh");
  CHECK(!s.ok());
  CHECK_STR(small, "abcde");

  char js[32];
  pbc::Writer j(js, sizeof(js));
  j.putJsonString("a\"b\\c\n");
  CHECK_STR(js, "\"a\\\"b\\\\c\\u000a\"");
}

static void testNameChecks() {
  printf("refused names never reach the broker\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  logLines.clear();
  c.onLog(onLog);
  CHECK(!c.reading("lev+el", readLevel, 1000).ok());
  CHECK(!c.reading("a/b", readLevel, 1000).ok());
  CHECK(!c.reading("", readLevel, 1000).ok());
  CHECK(!c.reading("cmd", readLevel, 1000).ok());
  CHECK(!c.reading("status", readLevel, 1000).ok());
  CHECK(!c.reading("meta", readLevel, 1000).ok());
  CHECK(!c.reading("x", 0, 1000).ok());
  CHECK(c.reading("level", readLevel, 1000).ok());
  CHECK(!c.reading("level", readTemp, 1000).ok());  // used twice
  CHECK(!c.command("p#", onPump).ok());
  CHECK(!c.on("a/+/b", onHeard));
  CHECK(!c.on("$SYS/x", onHeard));
  CHECK(!c.on("a//b", onHeard));
  CHECK(!c.on("/a", onHeard));
  CHECK(c.configErrors() == 13);
  CHECK(logLines.size() == 13);

  c.begin();
  c.loop();
  t.take();
  CHECK(!c.send("a+b", 1.0f));
  CHECK(!c.send("x/#", "ON"));
  CHECK(!c.send("$SYS/x", "ON"));
  CHECK(t.take().empty());
  CHECK(c.send("door", "opened"));
  CHECK(c.send("tank2/cmd/pump", "OFF"));
  std::vector<Msg> m = t.take();
  CHECK(m.size() == 2);
  if (m.size() == 2) {
    CHECK_STR(m[0].topic, "abc/door");
    CHECK_STR(m[0].payload, "opened");
    CHECK_STR(m[1].topic, "tank2/cmd/pump");
    CHECK_STR(m[1].payload, "OFF");
  }
}

static void testCapacity() {
  printf("capacity\n");
  FakeTransport t;
  pbc::BasicClient<2, 1, 4> c(t, "pb_abc", "s");
  CHECK(c.reading("a", readLevel, 1000).ok());
  CHECK(c.reading("b", readLevel, 1000).ok());
  CHECK(!c.reading("c", readLevel, 1000).ok());
  CHECK(c.command("x", onPump).ok());
  CHECK(!c.command("y", onPump).ok());
  CHECK(c.configErrors() == 2);
}

static void testCommands() {
  printf("commands and listeners\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  c.name("tank1");
  c.command("pump", onPump);
  c.on("tank2/level", onHeard);
  c.begin();
  c.loop();
  commandCalls = 0;
  t.deliver("tank1/cmd/pump", "ON");  // a portal rule sends plain text
  CHECK_STR(lastCommand, "ON");
  t.deliver("tank1/cmd/pump", "{\"value\":\"OFF\",\"ts\":1}");  // an app sends JSON
  CHECK_STR(lastCommand, "OFF");
  t.deliver("tank1/cmd/pump", " ON \r\n");
  CHECK_STR(lastCommand, "ON");
  t.deliver("tank1/cmd/pump", "{\"value\":\"say \\\"hi\\\"\"}");
  CHECK_STR(lastCommand, "say \"hi\"");
  t.deliver("tank1/cmd/fan", "ON");  // no such command
  t.deliver("tank9/cmd/pump", "ON");  // another device's
  CHECK(commandCalls == 4);
  t.deliver("tank2/level", "{\"value\":63.5,\"ts\":1767139200}");
  CHECK_STR(lastHeard, "63.5");
  std::string big(500, 'x');
  t.deliver("tank2/level", big.c_str());  // longer than the buffer: cut, not overrun
  CHECK(lastHeard.size() == PBC_MAX_PAYLOAD - 1);
}

static void testOfflineBuffer() {
  printf("offline buffer: kept, sent oldest first with their own times\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");  // buffer of 8
  c.name("tank1");
  c.reading("level", readLevel, 1000);
  t.epoch = 1767139200;
  c.begin();
  c.loop();
  t.take();
  // The network drops for 5 seconds; five readings are taken meanwhile.
  t.net = false;
  t.conn = false;
  for (int i = 1; i <= 5; i++) {
    levelValue = (float)i;
    t.now += 1000;
    t.epoch += 1;
    c.loop();
  }
  CHECK(c.status() == pbc::STATUS_NO_NETWORK);
  CHECK(c.buffered() == 5);
  CHECK(t.take().empty());
  t.net = true;
  t.now += 100;
  c.loop();  // reconnects and sends what it holds
  CHECK(c.connected());
  std::vector<Msg> m = t.takeReadings("tank1/level");
  // 5 tokens at most per second; status + meta took 2, so 3 now, 2 a second later.
  CHECK(m.size() == 3);
  run(c, t, 1000);
  std::vector<Msg> m2 = t.takeReadings("tank1/level");
  m.insert(m.end(), m2.begin(), m2.end());
  CHECK(m.size() >= 5);
  if (m.size() >= 5) {
    CHECK_STR(m[0].payload, "{\"value\":1,\"ts\":1767139201}");
    CHECK_STR(m[4].payload, "{\"value\":5,\"ts\":1767139205}");
  }
  CHECK(c.buffered() == 0);
}

static void testBufferOverflowAndLateClock() {
  printf("full buffer drops the oldest; readings before the clock get times worked back\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");  // buffer of 8
  c.name("t");
  c.reading("v", readLevel, 1000);
  t.net = false;  // no network from the start, clock unknown
  c.begin();
  for (int i = 1; i <= 10; i++) {
    levelValue = (float)i;
    t.now += 1000;
    c.loop();
  }
  CHECK(c.buffered() == 8);
  CHECK(c.dropped() == 2);
  t.net = true;
  t.epoch = 1767139300;  // clock known only now
  for (int i = 0; i < 30; i++) {
    t.now += 100;
    c.loop();
  }
  std::vector<Msg> m = t.takeReadings("t/v");
  CHECK(m.size() >= 8);
  if (m.size() >= 8) {
    // Value 3 was taken at now-ish minus 7.x s (readings 3..10, plus 3 s of draining).
    CHECK(m[0].payload.find("{\"value\":3,\"ts\":17671392") == 0);
    CHECK(m[7].payload.find("{\"value\":10,") == 0);
  }
}

static void testRateLimit() {
  printf("rate limit: never more than the plan allows\n");
  FakeTransport t;
  pbc::BasicClient<4, 1, 64> c(t, "pb_abc", "s");
  c.name("r");
  c.reading("a", readLevel, 100);
  c.reading("b", readLevel, 100);
  c.reading("c", readLevel, 100);
  c.reading("d", readLevel, 100);  // 40 readings a second wanted
  c.begin();
  c.loop();
  t.take();
  run(c, t, 10000, 10);
  size_t n = t.takeReadings("r/").size();
  // 5 per second for 10 s, plus at most the starting bucket.
  CHECK(n >= 45 && n <= 55);
  CHECK(c.dropped() > 0);  // the rest waited, then the buffer overflowed
}

static void testOnChange() {
  printf("onChange: only real changes are sent\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  c.name("t");
  c.reading("temp", readTemp, 1000).onChange(0.5f);
  tempValue = 21.0f;
  c.begin();
  c.loop();
  CHECK(t.takeReadings("t/temp").size() == 1);
  tempValue = 21.3f;
  run(c, t, 1000);
  CHECK(t.takeReadings("t/temp").empty());
  tempValue = 21.6f;
  run(c, t, 1000);
  CHECK(t.takeReadings("t/temp").size() == 1);
  tempValue = 0.0f / 0.0f;  // NaN: nothing sent
  run(c, t, 1000);
  CHECK(t.takeReadings("t/temp").empty());
  tempValue = 21.0f;
}

static void testBackoff() {
  printf("backoff: 1 s doubling to 60 s with jitter; long wait after a refused login\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  t.connectResult = pbc::CONNECT_NETWORK_FAILED;
  c.begin();
  c.loop();
  CHECK(t.connectCalls == 1);
  CHECK(c.status() == pbc::STATUS_WAITING_TO_RETRY);
  // Count attempts over 10 minutes: 1+2+4+8+16+32+60+60... with jitter in [half, full].
  run(c, t, 600000, 100);
  CHECK(t.connectCalls >= 12 && t.connectCalls <= 25);

  FakeTransport t2;
  Client d(t2, "pb_abc", "wrong");
  t2.connectResult = pbc::CONNECT_BAD_CREDENTIALS;
  d.begin();
  d.loop();
  CHECK(d.status() == pbc::STATUS_LOGIN_REFUSED);
  run(d, t2, 29000);
  CHECK(t2.connectCalls == 1);
  run(d, t2, 2000);
  CHECK(t2.connectCalls == 2);
  t2.connectResult = 0;
  run(d, t2, 70000);
  CHECK(d.connected());
}

static void testReconnectAfterDrop() {
  printf("a dropped session reconnects at once and announces again\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  c.name("x");
  c.command("pump", onPump);
  c.begin();
  c.loop();
  run(c, t, 15000);  // a session that lasted, then...
  t.take();
  t.subs.clear();
  t.conn = false;  // keepalive lost, WiFi still up
  t.now += 10;
  c.loop();
  CHECK(c.connected());
  CHECK(t.connectCalls == 2);
  CHECK(t.subs.size() == 1);
  std::vector<Msg> m = t.take();
  CHECK(!m.empty() && m[0].topic == "x/status" && m[0].payload == "online");
}

static void testEarlyDrop() {
  printf("cut off right after sign-in: back off and say why, not reconnect every second\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  c.name("x");
  c.onLog(onLog);
  logLines.clear();
  c.begin();
  c.loop();
  CHECK(t.connectCalls == 1);
  // The broker cuts the session on every sign-in, as it does for a
  // listen-only device that sends its status.
  for (int i = 0; i < 6000; i++) {  // 10 minutes
    if (t.conn && c.connected()) t.conn = false;
    t.now += 100;
    c.loop();
  }
  CHECK(t.connectCalls >= 10 && t.connectCalls <= 25);
  bool hinted = false;
  for (size_t i = 0; i < logLines.size(); i++)
    if (logLines[i].find("check the device's role") != std::string::npos) hinted = true;
  CHECK(hinted);

  // Once a session lasts, the wait starts from 1 s again.
  run(c, t, 70000);
  CHECK(c.connected());
  run(c, t, 15000);
  int before = t.connectCalls;
  t.conn = false;
  t.now += 10;
  c.loop();
  CHECK(t.connectCalls == before + 1);
  CHECK(c.connected());
}

static void testListenOnly() {
  printf("listen only: no will, status, meta or sends; commands still arrive\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  c.name("lamp");
  c.onLog(onLog);
  logLines.clear();
  CHECK(c.listenOnly());
  CHECK(c.isListenOnly());
  c.command("pump", onPump);
  c.on("tank1/level", onHeard);
  CHECK(c.configErrors() == 0);
  c.reading("level", readLevel, 1000);
  CHECK(c.configErrors() == 1);
  c.begin();
  c.loop();
  CHECK(c.connected());
  CHECK_STR(t.willTopic, "");
  CHECK(!t.last.willRetain);
  CHECK(t.take().empty());
  CHECK(t.subs.size() == 2);
  CHECK(!c.send("x", 1));
  CHECK(!c.send("tank1/cmd/pump", "ON"));
  CHECK(t.take().empty());
  size_t said = 0;
  for (size_t i = 0; i < logLines.size(); i++)
    if (logLines[i].find("listen-only") != std::string::npos) said++;
  CHECK(said >= 1);
  commandCalls = 0;
  t.deliver("lamp/cmd/pump", "OFF");
  CHECK(commandCalls == 1);
  CHECK_STR(lastCommand, "OFF");
  t.deliver("tank1/level", "{\"value\":40}");
  CHECK_STR(lastHeard, "40");

  // listenOnly() after a reading is a setup mistake too.
  FakeTransport t2;
  Client d(t2, "pb_abc", "s");
  d.reading("level", readLevel, 1000);
  CHECK(!d.listenOnly());
  CHECK(d.configErrors() == 1);
}


static Client* failing = 0;
static void onValve(const char* v) {
  lastCommand = v;
  commandCalls++;
  if (failing && !strcmp(v, "OPEN")) failing->commandFailed("valve \"stuck\"");
}

static void testExpiryAndConfirm() {
  printf("commands that expire, and commands the sender wants confirmed\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  c.name("tank1");
  c.command("pump", onPump);
  c.command("valve", onValve);
  c.onLog(onLog);
  failing = &c;
  c.begin();
  run(c, t, 1100);
  t.take();
  commandCalls = 0;
  // A plain command asks for nothing back.
  t.deliver("tank1/cmd/pump", "ON");
  CHECK(commandCalls == 1);
  CHECK(t.take().empty());
  // An empty message (a kept command being cleared) runs nothing.
  t.deliver("tank1/cmd/pump", "");
  CHECK(commandCalls == 1);
  // With an id: the handler runs, then the answer goes on <topic>/ack.
  t.deliver("tank1/cmd/pump", "{\"value\":\"OFF\",\"id\":\"a1b2c3d4e5f6\"}");
  CHECK(commandCalls == 2);
  CHECK_STR(lastCommand, "OFF");
  std::vector<Msg> out = t.take();
  CHECK(out.size() == 1);
  if (out.size() == 1) {
    CHECK_STR(out[0].topic, "tank1/cmd/pump/ack");
    CHECK_STR(out[0].payload, "{\"id\":\"a1b2c3d4e5f6\",\"ok\":true}");
    CHECK(!out[0].retain);
  }
  // A handler that says it couldn't: the answer says so, with the reason made safe for JSON.
  t.deliver("tank1/cmd/valve", "{\"value\":\"OPEN\",\"id\":\"v1\"}");
  out = t.take();
  CHECK(out.size() == 1 && out[0].payload == "{\"id\":\"v1\",\"ok\":false,\"error\":\"valve  stuck \"}");
  // commandFailed() outside a handler does nothing to the next answer.
  c.commandFailed("late");
  t.deliver("tank1/cmd/valve", "{\"value\":\"CLOSE\",\"id\":\"v2\"}");
  out = t.take();
  CHECK(out.size() == 1 && out[0].payload == "{\"id\":\"v2\",\"ok\":true}");
  // An id that isn't plain is ignored (no answer), the command still runs.
  commandCalls = 0;
  t.deliver("tank1/cmd/pump", "{\"value\":\"ON\",\"id\":\"a\\\"b\"}");
  CHECK(commandCalls == 1);
  CHECK(t.take().empty());
  // Expiry: unknown clock, so it runs.
  t.deliver("tank1/cmd/pump", "{\"value\":\"ON\",\"exp\":1700000000}");
  CHECK(commandCalls == 2);
  // Clock known: a passed "exp" is skipped (and answered as such), a future one runs.
  t.epoch = 1798800000u;
  logLines.clear();
  t.deliver("tank1/cmd/pump", "{\"value\":\"ON\",\"exp\":1798799999,\"id\":\"x9\"}");
  CHECK(commandCalls == 2);
  out = t.take();
  CHECK(out.size() == 1 && out[0].payload == "{\"id\":\"x9\",\"ok\":false,\"error\":\"expired before it arrived\"}");
  CHECK(!logLines.empty() && logLines.back().find("expired") != std::string::npos);
  t.deliver("tank1/cmd/pump", "{\"value\":\"OFF\",\"exp\":1798800060}");
  CHECK(commandCalls == 3);
  CHECK_STR(lastCommand, "OFF");
  t.deliver("tank1/cmd/pump", "{\"value\":\"ON\",\"exp\":1798799999000}");  // milliseconds
  CHECK(commandCalls == 3);
  // Plain text is never skipped.
  t.deliver("tank1/cmd/pump", "ON");
  CHECK(commandCalls == 4);
  failing = 0;
}

static void testListenOnlyConfirms() {
  printf("listen only: still answers a command that asks to be confirmed\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  c.name("lamp");
  c.listenOnly();
  c.command("pump", onPump);
  c.begin();
  run(c, t, 1100);
  t.take();
  t.deliver("lamp/cmd/pump", "{\"value\":\"ON\",\"id\":\"q1\"}");
  std::vector<Msg> out = t.take();
  CHECK(out.size() == 1 && out[0].topic == "lamp/cmd/pump/ack" && out[0].payload == "{\"id\":\"q1\",\"ok\":true}");
}

static void testRollover() {
  printf("millis() rollover at 49.7 days\n");
  FakeTransport t;
  t.now = 0xFFFFF000u;  // 4 s before the counter wraps
  Client c(t, "pb_abc", "s");
  c.name("t");
  c.reading("v", readLevel, 1000);
  c.begin();
  c.loop();
  t.take();
  run(c, t, 10000);
  size_t n = t.takeReadings("t/v").size();
  CHECK(n == 10);
}

static void testEvents() {
  printf("events: declared in meta with their values, sent with send()\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  c.name("bench1");
  c.reading("temp", readLevel, 10000).unit("C");
  CHECK(c.event("button", "pressed"));
  CHECK(c.event("door", "opened", "closed"));
  CHECK(c.event("alarm"));
  CHECK(!c.event("button", "again"));       // used twice
  CHECK(!c.event("temp", "x"));             // a reading's name
  CHECK(!c.event("status"));                // reserved
  CHECK(!c.event("a/b"));                   // not one level
  CHECK(!c.reading("door", readLevel, 1000).ok());  // an event's name
  CHECK(c.event("fourth"));
  CHECK(!c.event("fifth"));                 // PBC_MAX_EVENTS is 4
  CHECK(c.configErrors() == 6);
  char meta[PBC_META_SIZE];
  CHECK(c.buildMeta(meta, sizeof(meta)));
  CHECK(strstr(meta, ",\"events\":[{\"name\":\"button\",\"values\":[\"pressed\"]},"
                     "{\"name\":\"door\",\"values\":[\"opened\",\"closed\"]},{\"name\":\"alarm\"},"
                     "{\"name\":\"fourth\"}]}") != 0);
  c.begin();
  c.loop();
  t.take();
  CHECK(c.send("button", "pressed"));
  std::vector<Msg> m = t.take();
  CHECK(m.size() == 1 && m[0].topic == "bench1/button" && m[0].payload == "pressed");
  FakeTransport t2;
  Client l(t2, "pb_abc", "s");
  l.listenOnly();
  CHECK(!l.event("button", "pressed"));     // a listen-only device sends nothing
}

static void testMetaTooLarge() {
  printf("meta that doesn't fit is refused whole, not cut\n");
  FakeTransport t;
  Client c(t, "pb_abc", "s");
  c.reading("aaaaaaaaaaaaaaaaaaaaaa", readLevel, 1000).unit("abcdefg").range(-100000, 100000);
  char small[40];
  CHECK(!c.buildMeta(small, sizeof(small)));
  char ok[PBC_META_SIZE];
  CHECK(c.buildMeta(ok, sizeof(ok)));
}

int main() {
  testNamesAndTopics();
  testConnectAnnounce();
  testReadingsJson();
  testNumbers();
  testNameChecks();
  testCapacity();
  testCommands();
  testOfflineBuffer();
  testBufferOverflowAndLateClock();
  testRateLimit();
  testOnChange();
  testBackoff();
  testReconnectAfterDrop();
  testEarlyDrop();
  testListenOnly();
  testExpiryAndConfirm();
  testListenOnlyConfirms();
  testRollover();
  testMetaTooLarge();
  testEvents();
  printf("%d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
