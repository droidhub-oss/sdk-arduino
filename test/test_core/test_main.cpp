// The protocol core and the failsafe, on this computer: frames in, frames
// out, a hand-turned clock. The failsafe cases are the JavaScript SDK's.
//   pio test -e native
#include <unity.h>

#include <string>
#include <vector>

#include "droidhub/Core.h"

using namespace droidhub;

namespace {

std::string grantJson(const char* token = "t1") {
  return std::string(R"({"transport":{"kind":"livekit","url":"wss://media.test","token":")") + token +
         R"("},"room":{"id":"room_1"},"identity":"rover-1","can":["data.publish"],"video":null,"expiresAt":"2099-01-01T00:00:00Z"})";
}

struct Harness {
  Core core;
  std::vector<std::string> out;
  std::vector<HttpRequest> requests;
  uint32_t now = 1000;
  int grants = 0;

  Harness(const char* rpcMethod = nullptr, const char* key = "dh_sk_test", const char* room = "room_1") {
    core.configure(key, "https://dh.test/", "wss://relay.test/v1/connect", "esp32c6");
    core.setRandom([] { return 0u; });
    core.setWriter([this](const std::string& frame) {
      out.push_back(frame);
      return true;
    });
    if (rpcMethod) core.rpc.handle(rpcMethod, [](RpcRequest& req) { req.reply()["percent"] = 87; });
    if (room) core.connect(room, ConnectOptions(), now);
  }

  /** The request the core wants made, if any. */
  bool take() {
    HttpRequest req;
    if (!core.takeHttpRequest(req)) return false;
    requests.push_back(req);
    return true;
  }
  void answer(int status, const std::string& body, uint32_t retryAfter = 0) {
    core.httpResponse(status, body.data(), body.size(), retryAfter, now);
  }
  /** Serve the grant request and open the socket. */
  void open() {
    TEST_ASSERT_TRUE_MESSAGE(take(), "a grant request");
    answer(200, grantJson(("t" + std::to_string(++grants)).c_str()));
    TEST_ASSERT_TRUE_MESSAGE(core.takeSocketRequest(), "a socket request");
    core.opened(now);
  }
  void feed(const std::string& frame) { core.received(frame.data(), frame.size(), now); }
  void ready(const char* can = "[\"data.publish\"]", const char* estop = "null") {
    open();
    feed(std::string("{\"t\":\"ready\",\"room\":\"room_1\",\"identity\":\"rover-1\",\"can\":") + can + ",\"estop\":" + estop +
         ",\"participants\":[{\"identity\":\"pilot\",\"name\":\"Pilot\",\"can\":[\"data.publish\"],\"video\":null}]}");
  }
  /** After a close: wait out the delay, then join again with a new grant. */
  void rejoin() {
    advance(core.reconnectDelayMs());
    ready();
  }
  void advance(uint32_t ms) {
    now += ms;
    core.tick(now);
  }
  void input(const char* topic = "drive", const char* from = "pilot") {
    std::string sender = from ? std::string("\"") + from + "\"" : "null";
    feed(std::string("{\"t\":\"data\",\"topic\":\"") + topic + "\",\"from\":" + sender + ",\"text\":\"{}\"}");
  }
  JsonDocument last() {
    JsonDocument doc;
    deserializeJson(doc, out.back());
    return doc;
  }
};

struct Watch {
  std::vector<std::string> seen;
  Failsafe* f;
  Watch(Core& core, FailsafeOptions options = FailsafeOptions()) : f(&core.failsafe(options)) {
    f->onStop([this](FailsafeReason r) { seen.push_back(std::string("stop:") + toString(r)); });
    f->onResume([this] { seen.push_back("resume"); });
  }
  std::string joined() const {
    std::string s;
    for (auto& x : seen) s += (s.empty() ? "" : ",") + x;
    return s;
  }
};

FailsafeOptions opts(uint32_t timeoutMs, std::vector<std::string> topics = {}) {
  FailsafeOptions o;
  o.timeoutMs = timeoutMs;
  o.topics = std::move(topics);
  return o;
}

}  // namespace

// ------------------------------------------------------------------ protocol

void test_auth_is_the_js_sdks_and_the_hello_carries_the_grant() {
  Harness h("battery");
  h.open();
  // The API sees the key exactly as every SDK sends it.
  TEST_ASSERT_EQUAL(1, h.requests.size());
  TEST_ASSERT_EQUAL_STRING("POST", h.requests[0].method.c_str());
  TEST_ASSERT_EQUAL_STRING("https://dh.test/api/v2/rooms/room_1/connect", h.requests[0].url.c_str());
  TEST_ASSERT_EQUAL_STRING("Bearer dh_sk_test", h.requests[0].authorization.c_str());
  TEST_ASSERT_EQUAL_STRING("{\"can\":[\"data.publish\"]}", h.requests[0].body.c_str());
  // VER-2 and ERR-6: it names the SDK, and gives up after 60 s by default.
  TEST_ASSERT_EQUAL_STRING("arduino/" DROIDHUB_VERSION, h.requests[0].sdk.c_str());
  TEST_ASSERT_EQUAL_UINT32(60000, h.requests[0].timeoutMs);
  TEST_ASSERT_EQUAL_STRING("wss://relay.test/v1/connect", h.core.relayUrl().c_str());
  // The relay gets the grant, never the key.
  JsonDocument hello = h.last();
  TEST_ASSERT_EQUAL_STRING("hello", hello["t"]);
  TEST_ASSERT_EQUAL(1, hello["v"].as<int>());
  TEST_ASSERT_TRUE(hello["key"].isNull());
  TEST_ASSERT_TRUE(h.out.back().find("dh_sk_test") == std::string::npos);
  TEST_ASSERT_EQUAL_STRING("t1", hello["grant"]["transport"]["token"]);
  TEST_ASSERT_EQUAL_STRING("room_1", hello["grant"]["room"]["id"]);
  TEST_ASSERT_EQUAL_STRING("arduino/" DROIDHUB_VERSION, hello["sdk"]);
  TEST_ASSERT_EQUAL_STRING("esp32c6", hello["board"]);
  TEST_ASSERT_EQUAL_STRING("battery", hello["rpc"][0]);
  TEST_ASSERT_EQUAL(State::Connecting, h.core.state());
}

void test_http_timeout_is_set_per_client() {
  Harness h(nullptr, "dh_sk_test", nullptr);
  h.core.setHttpTimeout(5000);
  h.core.connect("room_1", ConnectOptions(), h.now);
  TEST_ASSERT_TRUE(h.take());
  TEST_ASSERT_EQUAL_UINT32(5000, h.requests[0].timeoutMs);
  h.answer(0, "");
  h.core.setHttpTimeout(0);
  h.advance(5000);  // past the backoff after no answer
  TEST_ASSERT_TRUE(h.take());
  TEST_ASSERT_EQUAL_UINT32(0, h.requests[1].timeoutMs);
}

void test_ready_puts_the_connection_in_the_room() {
  Harness h;
  std::vector<State> states;
  h.core.onState([&](State s) { states.push_back(s); });
  h.ready();
  TEST_ASSERT_EQUAL(State::Connected, h.core.state());
  TEST_ASSERT_EQUAL_STRING("room_1", h.core.roomId().c_str());
  TEST_ASSERT_EQUAL_STRING("rover-1", h.core.identity().c_str());
  TEST_ASSERT_TRUE(h.core.can("data.publish"));
  TEST_ASSERT_FALSE(h.core.estop().active);
  TEST_ASSERT_EQUAL(1, h.core.participants().size());
  TEST_ASSERT_EQUAL_STRING("Pilot", h.core.participants()[0].name.c_str());
  TEST_ASSERT_EQUAL(1, states.size());
}

void test_data_reaches_topic_and_star_handlers() {
  Harness h;
  h.ready();
  std::vector<Message> drive, all;
  h.core.data.on("drive", [&](const Message& m) { drive.push_back(m); });
  h.core.data.on("*", [&](const Message& m) { all.push_back(m); });
  h.feed(R"({"t":"data","topic":"drive","from":"pilot","text":"{\"l\":60}"})");
  h.feed(R"({"t":"data","topic":"blob","from":null,"b64":"/wAB"})");
  TEST_ASSERT_EQUAL(1, drive.size());
  TEST_ASSERT_EQUAL_STRING("pilot", drive[0].from.c_str());
  TEST_ASSERT_TRUE(drive[0].hasSender);
  JsonDocument doc;
  TEST_ASSERT_FALSE(drive[0].json(doc));
  TEST_ASSERT_EQUAL(60, doc["l"].as<int>());
  TEST_ASSERT_EQUAL(2, all.size());
  TEST_ASSERT_FALSE(all[1].hasSender);
  TEST_ASSERT_EQUAL(3, all[1].length());
  TEST_ASSERT_EQUAL_HEX8(0xFF, all[1].data()[0]);
  TEST_ASSERT_EQUAL_HEX8(0x01, all[1].data()[2]);
}

void test_reserved_topics_reach_only_their_own_handler() {
  Harness h;
  h.ready();
  std::vector<std::string> exact, all;
  h.core.data.on("dh.hb", [&](const Message& m) { exact.push_back(m.topic); });
  h.core.data.on("*", [&](const Message& m) { all.push_back(m.topic); });
  Watch w(h.core, opts(40, {"*"}));
  h.feed(R"({"t":"data","topic":"dh.hb","from":"robot","text":"1"})");
  TEST_ASSERT_EQUAL(1, exact.size());
  TEST_ASSERT_EQUAL_MESSAGE(0, all.size(), "\"*\" doesn't see dh.*");
  TEST_ASSERT_EQUAL_MESSAGE(FailsafeState::Idle, w.f->state(), "a dh.* message isn't failsafe input");
  h.feed(R"({"t":"data","topic":"drive","from":"pilot","text":"1"})");
  TEST_ASSERT_EQUAL(1, all.size());
  TEST_ASSERT_EQUAL(FailsafeState::Active, w.f->state());
}

void test_superseded_ends_the_connection() {
  Harness h;
  h.ready();
  std::string code;
  uint32_t retry = 99;
  h.core.onError([&](const char* c, const char*, uint32_t r) {
    code = c;
    retry = r;
  });
  h.feed(R"({"t":"error","code":"superseded","message":"another device took this identity","retry":10})");
  h.core.closed(h.now);
  TEST_ASSERT_EQUAL_STRING("superseded", code.c_str());
  TEST_ASSERT_EQUAL(0, retry);
  TEST_ASSERT_EQUAL(State::Disconnected, h.core.state());
  h.advance(60 * 1000);
  TEST_ASSERT_FALSE_MESSAGE(h.take(), "no rejoin: two devices with one identity would evict each other forever");
}

void test_data_before_ready_is_ignored() {
  Harness h;
  int count = 0;
  h.core.data.on("*", [&](const Message&) { count++; });
  h.open();
  h.feed(R"({"t":"data","topic":"drive","from":"pilot","text":"x"})");
  TEST_ASSERT_EQUAL(0, count);
}

void test_send_checks_then_writes_the_frame() {
  Harness h;
  TEST_ASSERT_EQUAL(Result::NotConnected, h.core.data.send("telemetry", "1"));
  h.ready("[\"video.receive\"]");
  TEST_ASSERT_EQUAL(Result::InsufficientCapability, h.core.data.send("telemetry", "1"));
  h.feed(R"({"t":"can","can":["data.publish"]})");
  TEST_ASSERT_EQUAL(Result::InvalidRequest, h.core.data.send("dh.rpc", "1"));
  TEST_ASSERT_EQUAL(Result::InvalidRequest, h.core.data.send("", "1"));
  TEST_ASSERT_EQUAL(Result::TooLarge, h.core.data.send("t", std::string(15 * 1024 + 1, 'x')));

  SendOptions lossy;
  lossy.reliable = false;
  lossy.to = {"pilot"};
  TEST_ASSERT_EQUAL(Result::Ok, h.core.data.send("telemetry", "{\"battery\":11.7}", lossy));
  JsonDocument f = h.last();
  TEST_ASSERT_EQUAL_STRING("data", f["t"]);
  TEST_ASSERT_EQUAL_STRING("telemetry", f["topic"]);
  TEST_ASSERT_EQUAL_STRING("{\"battery\":11.7}", f["text"]);
  TEST_ASSERT_FALSE(f["reliable"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("pilot", f["to"][0]);

  const uint8_t bytes[] = {1, 2, 3};
  TEST_ASSERT_EQUAL(Result::Ok, h.core.data.send("raw", bytes, 3));
  f = h.last();
  TEST_ASSERT_EQUAL_STRING("AQID", f["b64"]);
  TEST_ASSERT_TRUE(f["reliable"].isNull());

  JsonDocument doc;
  doc["x"] = 1;
  TEST_ASSERT_EQUAL(Result::Ok, h.core.data.send("json", doc));
  TEST_ASSERT_EQUAL_STRING("{\"x\":1}", h.last()["text"]);

  h.feed(R"({"t":"estop","estop":{"at":"t","reason":"stop"}})");
  TEST_ASSERT_EQUAL(Result::Estopped, h.core.data.send("telemetry", "1"));
}

void test_rpc_request_is_answered() {
  Harness h("battery");
  h.core.rpc.handle("fail", [](RpcRequest& req) {
    TEST_ASSERT_EQUAL_STRING("pilot", req.from().c_str());
    req.fail("busy", "Calibrating.");
  });
  h.ready();
  size_t before = h.out.size();
  h.core.rpc.handle("late", [](RpcRequest&) {});
  TEST_ASSERT_EQUAL(before + 1, h.out.size());
  TEST_ASSERT_EQUAL_STRING("handle", h.last()["t"]);
  TEST_ASSERT_EQUAL_STRING("late", h.last()["method"]);

  h.feed(R"({"t":"request","id":"r1","method":"battery","from":"pilot","payload":null})");
  JsonDocument a = h.last();
  TEST_ASSERT_EQUAL_STRING("answer", a["t"]);
  TEST_ASSERT_EQUAL_STRING("r1", a["id"]);
  TEST_ASSERT_TRUE(a["ok"].as<bool>());
  TEST_ASSERT_EQUAL(87, a["payload"]["percent"].as<int>());

  h.feed(R"({"t":"request","id":"r2","method":"fail","from":"pilot","payload":{"x":1}})");
  a = h.last();
  TEST_ASSERT_FALSE(a["ok"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("busy", a["error"]["code"]);

  h.feed(R"({"t":"request","id":"r3","method":"late","from":"pilot"})");
  a = h.last();
  TEST_ASSERT_TRUE(a["ok"].as<bool>());
  TEST_ASSERT_TRUE(a["payload"].isNull());

  h.feed(R"({"t":"request","id":"r4","method":"nope","from":"pilot"})");
  TEST_ASSERT_EQUAL_STRING("rpc_unknown_method", h.last()["error"]["code"]);
}

void test_rpc_call_result_timeout_and_link_drop() {
  Harness h;
  int okCalls = 0;
  std::string failure;
  TEST_ASSERT_EQUAL(Result::NotConnected, h.core.rpc.call("pilot", "ack", [](const RpcResult&) {}));
  h.ready();
  JsonDocument payload;
  payload["seq"] = 3;
  TEST_ASSERT_EQUAL(Result::Ok, h.core.rpc.call("pilot", "ack", payload, [&](const RpcResult& r) {
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_EQUAL(4, r.payload["seq"].as<int>());
    okCalls++;
  }, 500));
  JsonDocument c = h.last();
  TEST_ASSERT_EQUAL_STRING("call", c["t"]);
  TEST_ASSERT_EQUAL_STRING("pilot", c["to"]);
  TEST_ASSERT_EQUAL(500, c["timeoutMs"].as<int>());
  const uint32_t id = c["id"];
  h.feed(std::string("{\"t\":\"result\",\"id\":") + std::to_string(id) + ",\"ok\":true,\"payload\":{\"seq\":4}}");
  TEST_ASSERT_EQUAL(1, okCalls);

  h.core.rpc.call("pilot", "ack", [&](const RpcResult& r) { failure = r.code; }, 100);
  h.advance(3099);
  TEST_ASSERT_EQUAL_STRING("", failure.c_str());
  h.advance(2);
  TEST_ASSERT_EQUAL_STRING("rpc_timeout", failure.c_str());

  h.core.rpc.call("pilot", "ack", [&](const RpcResult& r) { failure = r.code; });
  h.core.closed(h.now);
  TEST_ASSERT_EQUAL_STRING("not_connected", failure.c_str());
}

void test_room_events() {
  Harness h;
  h.ready();
  std::vector<std::string> seen;
  h.core.onEstop([&](const Estop& e) { seen.push_back(e.active ? "estop:" + e.reason : "estop:clear"); });
  h.core.onCapabilities([&](const std::vector<std::string>& can) { seen.push_back("can:" + std::to_string(can.size())); });
  h.core.onParticipantJoined([&](const Participant& p) { seen.push_back("joined:" + p.identity); });
  h.core.onParticipantLeft([&](const Participant& p) { seen.push_back("left:" + p.identity); });
  h.core.onParticipantUpdated([&](const Participant& p) { seen.push_back("updated:" + p.identity); });
  h.core.onState([&](State s) { seen.push_back(std::string("state:") + toString(s)); });
  h.feed(R"({"t":"estop","estop":{"at":"t","reason":"drill"}})");
  h.feed(R"({"t":"estop","estop":{"at":"t","reason":"drill"}})");
  h.feed(R"({"t":"estop","estop":null})");
  h.feed(R"({"t":"can","can":[]})");
  h.feed(R"({"t":"joined","participant":{"identity":"guest_1","name":null,"can":[],"video":null}})");
  h.feed(R"({"t":"updated","participant":{"identity":"guest_1","name":null,"can":["data.publish"],"video":null}})");
  h.feed(R"({"t":"left","participant":{"identity":"guest_1"}})");
  h.feed(R"({"t":"link","state":"reconnecting"})");
  h.feed(R"({"t":"link","state":"connected"})");
  const char* expected[] = {"estop:drill", "estop:clear", "can:0", "joined:guest_1", "updated:guest_1", "left:guest_1",
                            "state:reconnecting", "state:connected"};
  TEST_ASSERT_EQUAL(8, seen.size());
  for (size_t i = 0; i < 8; i++) TEST_ASSERT_EQUAL_STRING(expected[i], seen[i].c_str());
  TEST_ASSERT_EQUAL(1, h.core.participants().size());
}

void test_estop_at_join_emits_once() {
  // ESTOP-3: handlers come before the join here, so a room already e-stopped says so.
  Harness h;
  std::vector<std::string> seen;
  h.core.onEstop([&](const Estop& e) { seen.push_back(e.active ? "estop:" + e.reason : "estop:clear"); });
  h.ready("[\"data.publish\"]", R"({"at":"t","reason":"drill"})");
  TEST_ASSERT_EQUAL(1, seen.size());
  TEST_ASSERT_EQUAL_STRING("estop:drill", seen[0].c_str());
  TEST_ASSERT_TRUE(h.core.estop().active);
}

void test_an_estop_it_cant_read_fails_safe() {
  // ESTOP-4: an e-stop that's neither null nor an object can't say the room is clear.
  Harness h;
  h.ready("[\"data.publish\"]", "true");
  TEST_ASSERT_TRUE(h.core.estop().active);
  TEST_ASSERT_TRUE(h.core.estop().reason.find("update") != std::string::npos);
  TEST_ASSERT_EQUAL(Result::Estopped, h.core.data.send("telemetry", "{}"));
  h.feed(R"({"t":"estop","estop":null})");
  TEST_ASSERT_FALSE(h.core.estop().active);
  h.feed(R"({"t":"estop","estop":"latched"})");
  TEST_ASSERT_TRUE(h.core.estop().active);
  h.feed(R"({"t":"estop","estop":{"at":"t","reason":"drill"}})");
  TEST_ASSERT_EQUAL_STRING("drill", h.core.estop().reason.c_str());
}

void test_errors_set_the_retry_and_backoff_grows_then_resets() {
  Harness h;
  std::string code;
  uint32_t retry = 0;
  h.core.onError([&](const char* c, const char*, uint32_t r) {
    code = c;
    retry = r;
  });
  h.open();
  h.feed(R"({"t":"error","code":"grant_rejected","message":"expired","retry":1})");
  h.core.closed(h.now);
  TEST_ASSERT_EQUAL_STRING("grant_rejected", code.c_str());
  TEST_ASSERT_EQUAL(1, retry);
  TEST_ASSERT_EQUAL(1000, h.core.reconnectDelayMs());
  h.advance(999);
  TEST_ASSERT_FALSE(h.take());
  h.advance(1);
  TEST_ASSERT_TRUE_MESSAGE(h.take(), "a refused grant: a new one a second later");
  h.answer(200, grantJson("t9"));
  // Closes without an error back off: 1 s, 2 s, 4 s... (no jitter with random() = 0: -20 %).
  uint32_t expected[] = {800, 1600, 3200, 6400, 12800, 25600, 48000, 48000};
  for (uint32_t want : expected) {
    TEST_ASSERT_TRUE(h.core.takeSocketRequest());
    h.core.closed(h.now);
    TEST_ASSERT_EQUAL(want, h.core.reconnectDelayMs());
    h.advance(want);
    TEST_ASSERT_TRUE(h.take());
    h.answer(200, grantJson());
  }
  TEST_ASSERT_TRUE(h.core.takeSocketRequest());
  h.core.opened(h.now);
  h.feed(R"({"t":"ready","room":"room_1","identity":"rover-1","can":["data.publish"],"estop":null,"participants":[]})");
  h.core.closed(h.now);
  TEST_ASSERT_EQUAL(800, h.core.reconnectDelayMs());
}

void test_link_drop_and_end() {
  Harness h;
  h.ready();
  h.core.closed(h.now);
  TEST_ASSERT_EQUAL(State::Reconnecting, h.core.state());
  h.rejoin();
  TEST_ASSERT_EQUAL(State::Connected, h.core.state());
  h.core.disconnect(h.now);
  TEST_ASSERT_EQUAL(State::Disconnected, h.core.state());
  size_t before = h.out.size();
  h.core.opened(h.now);
  h.advance(120000);
  TEST_ASSERT_EQUAL(before, h.out.size());
  TEST_ASSERT_FALSE(h.take());
}

void test_a_stream_key_finds_its_room() {
  Harness h(nullptr, "dh_sk_test", nullptr);
  TEST_ASSERT_EQUAL(Result::Ok, h.core.connect("", ConnectOptions(), h.now));
  TEST_ASSERT_TRUE(h.take());
  TEST_ASSERT_EQUAL_STRING("GET", h.requests[0].method.c_str());
  TEST_ASSERT_EQUAL_STRING("https://dh.test/api/v2/key", h.requests[0].url.c_str());
  TEST_ASSERT_EQUAL_STRING("Bearer dh_sk_test", h.requests[0].authorization.c_str());
  h.answer(200, R"({"kind":"stream","orgId":"o","roomId":"room 1/x","keyId":"k","identity":"rover-1","can":["data.publish"],"expiresAt":null})");
  TEST_ASSERT_TRUE(h.take());
  TEST_ASSERT_EQUAL_STRING("https://dh.test/api/v2/rooms/room%201%2Fx/connect", h.requests[1].url.c_str());

  // An API key behind a room-less connect() is a mistake: say so and stop.
  Harness a(nullptr, "dh_sk_test", nullptr);
  std::string code;
  a.core.onError([&](const char* c, const char*, uint32_t) { code = c; });
  a.core.connect("", ConnectOptions(), a.now);
  a.take();
  a.answer(200, R"({"kind":"api","orgId":"o","keyId":"k","scopes":[]})");
  TEST_ASSERT_EQUAL_STRING("invalid_request", code.c_str());
  TEST_ASSERT_EQUAL(State::Disconnected, a.core.state());
}

void test_connect_checks_like_the_js_sdk() {
  Harness bad(nullptr, "nope", nullptr);
  TEST_ASSERT_EQUAL(Result::InvalidKey, bad.core.connect("room_1", ConnectOptions(), bad.now));
  TEST_ASSERT_EQUAL_STRING("invalid_key", toString(Result::InvalidKey));
  TEST_ASSERT_FALSE(bad.take());
  Harness api(nullptr, " dh_api_test\n", nullptr);
  TEST_ASSERT_EQUAL_MESSAGE(Result::InvalidRequest, api.core.connect("", ConnectOptions(), api.now), "an API key names a room");
  TEST_ASSERT_EQUAL_MESSAGE(Result::InvalidRequest, api.core.connect("room_1", ConnectOptions(), api.now), "and an identity");
  ConnectOptions options;
  options.identity = "rover-1";
  options.name = "Rover";
  TEST_ASSERT_EQUAL(Result::Ok, api.core.connect("room_1", options, api.now));
  TEST_ASSERT_TRUE(api.take());
  TEST_ASSERT_EQUAL_STRING("Bearer dh_api_test", api.requests[0].authorization.c_str());
  TEST_ASSERT_EQUAL_STRING("{\"identity\":\"rover-1\",\"can\":[\"data.publish\"],\"name\":\"Rover\"}", api.requests[0].body.c_str());
}

void test_api_refusals_wait_as_long_as_they_deserve() {
  Harness h;
  std::vector<std::string> errors;
  h.core.onError([&](const char* c, const char*, uint32_t retry) { errors.push_back(std::string(c) + ":" + std::to_string(retry)); });
  struct Case {
    int status;
    const char* body;
    uint32_t retryAfter;
    const char* expected;
  } cases[] = {
      {401, R"({"error":{"code":"unauthorized","message":"nope"}})", 0, "unauthorized:60"},
      {403, R"({"error":{"code":"identity_fixed","message":"x"}})", 0, "identity_fixed:60"},
      {402, R"({"error":{"code":"usage_limit_reached","message":"used up"}})", 0, "usage_limit_reached:900"},
      {409, R"({"error":{"code":"room_full","message":"full"}})", 0, "room_full:30"},
      {429, R"({"error":{"code":"rate_limited","message":"slow"}})", 5, "rate_limited:5"},
      {503, "Service Unavailable", 0, "http_error:1"},
      {0, "", 0, "network_error:2"},
  };
  for (auto& c : cases) {
    TEST_ASSERT_TRUE(h.take());
    h.answer(c.status, c.body, c.retryAfter);
    TEST_ASSERT_EQUAL_STRING(c.expected, errors.back().c_str());
    TEST_ASSERT_FALSE_MESSAGE(h.core.takeSocketRequest(), "no socket without a grant");
    uint32_t wait = static_cast<uint32_t>(std::stoul(errors.back().substr(errors.back().find(':') + 1))) * 1000;
    h.advance(wait - 1);
    TEST_ASSERT_FALSE(h.take());
    h.advance(1);
  }
  TEST_ASSERT_EQUAL(State::Connecting, h.core.state());
}

void test_every_connection_gets_a_new_grant() {
  Harness h;
  h.ready();
  TEST_ASSERT_EQUAL_STRING("t1", h.last()["grant"]["transport"]["token"]);
  h.core.closed(h.now);
  // The used grant is never sent again: a socket opened before a new grant sends nothing.
  size_t before = h.out.size();
  h.core.opened(h.now);
  TEST_ASSERT_EQUAL(before, h.out.size());
  h.rejoin();
  TEST_ASSERT_EQUAL(2, h.requests.size());
  TEST_ASSERT_EQUAL_STRING("POST", h.requests[1].method.c_str());
  TEST_ASSERT_EQUAL_STRING("t2", h.last()["grant"]["transport"]["token"]);
}

void test_base64_round_trip() {
  const uint8_t all[] = {0, 1, 2, 250, 251, 252, 253, 254, 255, 'a'};
  for (size_t n = 0; n <= sizeof(all); n++) {
    std::string back;
    TEST_ASSERT_TRUE(base64Decode(base64Encode(all, n).c_str(), back));
    TEST_ASSERT_EQUAL(n, back.size());
    if (n) TEST_ASSERT_EQUAL_MEMORY(all, back.data(), n);
  }
  std::string out;
  TEST_ASSERT_FALSE(base64Decode("!!", out));
}

// ------------------------------------------------------------------ failsafe

void test_failsafe_timeout_and_resume() {
  Harness h;
  h.ready();
  Watch w(h.core, opts(40));
  h.advance(80);
  TEST_ASSERT_EQUAL(FailsafeState::Idle, w.f->state());
  TEST_ASSERT_EQUAL(0, w.seen.size());
  h.input();
  TEST_ASSERT_EQUAL(FailsafeState::Active, w.f->state());
  h.advance(20);
  h.input();
  h.advance(25);
  TEST_ASSERT_EQUAL(FailsafeState::Active, w.f->state());
  h.advance(20);
  TEST_ASSERT_EQUAL_STRING("stop:timeout", w.joined().c_str());
  TEST_ASSERT_EQUAL(FailsafeReason::Timeout, w.f->reason());
  h.feed(R"({"t":"estop","estop":{"at":"t","reason":"x"}})");
  TEST_ASSERT_EQUAL_STRING("stop:timeout", w.joined().c_str());
  h.feed(R"({"t":"estop","estop":null})");
  h.input();
  TEST_ASSERT_EQUAL_STRING("stop:timeout,resume", w.joined().c_str());
  w.f->close();
  h.advance(80);
  TEST_ASSERT_EQUAL(2, w.seen.size());
}

void test_failsafe_topics() {
  Harness h;
  h.ready();
  Watch w(h.core, opts(40, {"drive"}));
  h.input("telemetry");
  TEST_ASSERT_EQUAL(FailsafeState::Idle, w.f->state());
  h.input("drive");
  h.advance(20);
  h.input("telemetry");
  h.advance(25);
  TEST_ASSERT_EQUAL_STRING("stop:timeout", w.joined().c_str());
}

void test_failsafe_active_before_handlers_and_sender_left() {
  Harness h;
  h.ready();
  Watch w(h.core, opts(0));
  FailsafeState inHandler = FailsafeState::Idle;
  h.core.data.on("drive", [&](const Message&) { inHandler = w.f->state(); });
  h.input("drive", "pilot");
  TEST_ASSERT_EQUAL(FailsafeState::Active, inHandler);
  h.advance(1000);
  TEST_ASSERT_EQUAL(FailsafeState::Active, w.f->state());
  h.feed(R"({"t":"left","participant":{"identity":"viewer"}})");
  TEST_ASSERT_EQUAL(FailsafeState::Active, w.f->state());
  h.feed(R"({"t":"left","participant":{"identity":"pilot"}})");
  TEST_ASSERT_EQUAL_STRING("stop:sender_left", w.joined().c_str());
}

void test_failsafe_server_input_has_no_sender() {
  Harness h;
  h.ready();
  Watch w(h.core, opts(0));
  h.input("drive", nullptr);
  h.feed(R"({"t":"left","participant":{"identity":"pilot"}})");
  TEST_ASSERT_EQUAL(FailsafeState::Active, w.f->state());
  TEST_ASSERT_EQUAL(0, w.seen.size());
}

void test_failsafe_estop() {
  Harness h;
  h.ready();
  Watch w(h.core);
  h.feed(R"({"t":"estop","estop":{"at":"t","reason":"x"}})");
  TEST_ASSERT_EQUAL_STRING("stop:estop", w.joined().c_str());
  h.input();
  TEST_ASSERT_EQUAL(FailsafeState::Stopped, w.f->state());
  h.feed(R"({"t":"estop","estop":null})");
  TEST_ASSERT_EQUAL(FailsafeState::Stopped, w.f->state());
  h.input();
  TEST_ASSERT_EQUAL_STRING("stop:estop,resume", w.joined().c_str());
}

void test_failsafe_link_drop_and_gateway_reconnecting() {
  Harness h;
  h.ready();
  Watch w(h.core);
  h.input();
  h.core.closed(h.now);
  TEST_ASSERT_EQUAL_STRING("stop:reconnecting", w.joined().c_str());
  h.input();
  TEST_ASSERT_EQUAL(FailsafeState::Stopped, w.f->state());
  h.rejoin();
  TEST_ASSERT_EQUAL(FailsafeState::Stopped, w.f->state());
  h.input();
  TEST_ASSERT_EQUAL_STRING("stop:reconnecting,resume", w.joined().c_str());
  // The gateway's own room link dropping counts the same.
  h.feed(R"({"t":"link","state":"reconnecting"})");
  TEST_ASSERT_EQUAL_STRING("stop:reconnecting,resume,stop:reconnecting", w.joined().c_str());
}

void test_failsafe_end_stops_for_good() {
  Harness h;
  h.ready();
  Watch w(h.core);
  h.input();
  h.core.disconnect(h.now);
  h.input();
  TEST_ASSERT_EQUAL_STRING("stop:disconnected", w.joined().c_str());
  TEST_ASSERT_TRUE(w.f->closed());
}

void test_failsafe_made_before_the_room_starts_stopped() {
  Harness h;
  Watch w(h.core);
  TEST_ASSERT_EQUAL(FailsafeState::Stopped, w.f->state());
  TEST_ASSERT_EQUAL(FailsafeReason::Reconnecting, w.f->reason());
  TEST_ASSERT_EQUAL(0, w.seen.size());
  h.advance(1);
  TEST_ASSERT_EQUAL_STRING("stop:reconnecting", w.joined().c_str());
  h.ready();
  h.input();
  TEST_ASSERT_EQUAL_STRING("stop:reconnecting,resume", w.joined().c_str());
}

void test_failsafe_made_in_an_estopped_room() {
  Harness h;
  h.ready("[\"data.publish\"]", "{\"at\":\"t\",\"reason\":\"x\"}");
  Watch w(h.core);
  TEST_ASSERT_EQUAL(FailsafeReason::Estop, w.f->reason());
  h.advance(1);
  TEST_ASSERT_EQUAL_STRING("stop:estop", w.joined().c_str());
}

void test_failsafe_many_on_one_device() {
  Harness h;
  h.ready();
  Watch a(h.core, opts(0)), b(h.core, opts(0));
  h.input();
  TEST_ASSERT_EQUAL(FailsafeState::Active, a.f->state());
  TEST_ASSERT_EQUAL(FailsafeState::Active, b.f->state());
}

void test_failsafe_survives_millis_rollover() {
  Harness h;
  h.now = 0xFFFFFFF0u;
  h.ready();
  Watch w(h.core, opts(40));
  h.input();
  h.advance(30);
  TEST_ASSERT_EQUAL(FailsafeState::Active, w.f->state());
  h.advance(20);
  TEST_ASSERT_EQUAL_STRING("stop:timeout", w.joined().c_str());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_auth_is_the_js_sdks_and_the_hello_carries_the_grant);
  RUN_TEST(test_a_stream_key_finds_its_room);
  RUN_TEST(test_connect_checks_like_the_js_sdk);
  RUN_TEST(test_api_refusals_wait_as_long_as_they_deserve);
  RUN_TEST(test_every_connection_gets_a_new_grant);
  RUN_TEST(test_http_timeout_is_set_per_client);
  RUN_TEST(test_ready_puts_the_connection_in_the_room);
  RUN_TEST(test_data_reaches_topic_and_star_handlers);
  RUN_TEST(test_reserved_topics_reach_only_their_own_handler);
  RUN_TEST(test_superseded_ends_the_connection);
  RUN_TEST(test_data_before_ready_is_ignored);
  RUN_TEST(test_send_checks_then_writes_the_frame);
  RUN_TEST(test_rpc_request_is_answered);
  RUN_TEST(test_rpc_call_result_timeout_and_link_drop);
  RUN_TEST(test_room_events);
  RUN_TEST(test_estop_at_join_emits_once);
  RUN_TEST(test_an_estop_it_cant_read_fails_safe);
  RUN_TEST(test_errors_set_the_retry_and_backoff_grows_then_resets);
  RUN_TEST(test_link_drop_and_end);
  RUN_TEST(test_base64_round_trip);
  RUN_TEST(test_failsafe_timeout_and_resume);
  RUN_TEST(test_failsafe_topics);
  RUN_TEST(test_failsafe_active_before_handlers_and_sender_left);
  RUN_TEST(test_failsafe_server_input_has_no_sender);
  RUN_TEST(test_failsafe_estop);
  RUN_TEST(test_failsafe_link_drop_and_gateway_reconnecting);
  RUN_TEST(test_failsafe_end_stops_for_good);
  RUN_TEST(test_failsafe_made_before_the_room_starts_stopped);
  RUN_TEST(test_failsafe_made_in_an_estopped_room);
  RUN_TEST(test_failsafe_many_on_one_device);
  RUN_TEST(test_failsafe_survives_millis_rollover);
  return UNITY_END();
}
