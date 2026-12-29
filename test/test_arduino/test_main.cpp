// The Arduino class, on this computer: src/DroidHub.cpp against stand-ins for
// the Arduino core and the WebSockets library (test/stubs).
//   pio test -e arduino_host
#include <DroidHub.h>
#include <HTTPClient.h>
#include <unity.h>

namespace {

const char* kReady =
    R"({"t":"ready","room":"room_1","identity":"sensor-1","can":["data.publish"],"paused":null,"participants":[]})";

/** A board in a room, and everything it was asked for. */
struct Board {
  DroidHub dh;
  std::vector<fake::Request> requests;
  std::vector<std::string> errors;

  explicit Board(const char* key = "dh_sk_test") {
    fake::now = 1000;
    fake::relay = fake::Relay();
    fake::api = [this](const fake::Request& req, std::string& body) {
      requests.push_back(req);
      body = req.method == "GET"
                 ? R"({"kind":"stream","roomId":"room_1"})"
                 : R"({"data":{"kind":"websocket","url":"wss://relay.test/v1/connect?room=room_1","token":"t"},"transport":null,"room":{"id":"room_1"},"identity":"sensor-1","can":["data.publish"]})";
      return 200;
    };
    dh.onError([this](const char* code, const char*, uint32_t retry) { errors.push_back(std::string(code) + ":" + std::to_string(retry)); });
    begun = dh.begin(key);
    joined = dh.connect();
  }
  bool begun;
  droidhub::Result joined;

  /** Run the sketch's loop for a while. */
  void run(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10) {
      dh.loop();
      fake::now += 10;
    }
  }
  void join() {
    run(50);
    fake::relay.send(kReady);
    run(50);
    TEST_ASSERT_TRUE_MESSAGE(dh.connected(), "in the room");
  }
};

std::string textMessage(size_t size) {
  return R"({"t":"data","topic":"big","from":"app","text":")" + std::string(size, 'a') + "\"}";
}

}  // namespace

void test_a_key_with_spaces_around_it_works() {
  for (const char* key : {"dh_sk_test", " dh_sk_test", "\ndh_sk_test\r\n", "\t dh_sk_test "}) {
    Board b(key);
    TEST_ASSERT_TRUE_MESSAGE(b.begun, key);
    TEST_ASSERT_EQUAL(droidhub::Result::Ok, b.joined);
    b.run(20);
    TEST_ASSERT_EQUAL_STRING("Bearer dh_sk_test", b.requests.at(0).headers["Authorization"].c_str());
  }
  for (const char* key : {"", " ", "nope", "dh_sk", "x dh_sk_test"}) {
    Board b(key);
    TEST_ASSERT_FALSE_MESSAGE(b.begun, key);
    TEST_ASSERT_EQUAL(droidhub::Result::InvalidKey, b.joined);
  }
  DroidHub none;
  TEST_ASSERT_FALSE(none.begin(nullptr));
}

void test_the_largest_message_arrives_and_the_board_stays_connected() {
  Board b;
  size_t got = 0;
  b.dh.data.on("big", [&](const droidhub::Message& m) { got = m.length(); });
  b.join();
  // As the relay sends one: over 15 KiB with its envelope, so in several frames.
  fake::relay.send(textMessage(15 * 1024), 4096);
  b.run(200);
  TEST_ASSERT_TRUE_MESSAGE(b.dh.connected(), "still in the room");
  TEST_ASSERT_EQUAL_MESSAGE(1, fake::relay.accepted, "on the same socket");
  TEST_ASSERT_EQUAL(15 * 1024, got);
}

void test_removed_ends_the_connection_and_frees_the_socket() {
  for (const char* code : {"removed", "superseded"}) {
    Board b;
    b.join();
    fake::relay.send(std::string(R"({"t":"error","code":")") + code + R"(","message":"m","retry":30})");
    b.run(120 * 1000);
    TEST_ASSERT_EQUAL_STRING((std::string(code) + ":0").c_str(), b.errors.at(0).c_str());
    TEST_ASSERT_EQUAL(droidhub::State::Disconnected, b.dh.state());
    TEST_ASSERT_EQUAL_MESSAGE(1, fake::relay.accepted, "never rejoins by itself");
    TEST_ASSERT_FALSE_MESSAGE(fake::relay.open, "and closes its socket");
    // The sketch may still decide to come back.
    b.dh.connect();
    b.join();
    TEST_ASSERT_EQUAL(2, fake::relay.accepted);
    TEST_ASSERT_EQUAL_MESSAGE(0, fake::relay.leaked, "no socket left behind");
  }
}

void test_no_socket_is_left_behind() {
  // A TLS connection holds tens of KB: a few forgotten ones and the board is out of memory.
  Board b;
  fake::relay.silent = true;  // a relay that takes the connection and never answers
  b.run(60 * 1000);
  TEST_ASSERT_GREATER_THAN(2, fake::relay.accepted);
  TEST_ASSERT_EQUAL(0, fake::relay.leaked);
  fake::relay.silent = false;
  b.run(60 * 1000);
  b.join();
  // connect() again while in a room: the old socket goes when the new one opens.
  const int before = fake::relay.accepted;
  b.dh.connect("room_2");
  b.join();
  TEST_ASSERT_EQUAL(before + 1, fake::relay.accepted);
  TEST_ASSERT_EQUAL(0, fake::relay.leaked);
  // The library's Core takes disconnect() from inside a handler too.
  b.dh.data.on("stop", [&](const droidhub::Message&) { b.dh.disconnect(); });
  fake::relay.send(R"({"t":"data","topic":"stop","from":"app","text":"1"})");
  b.run(5000);
  TEST_ASSERT_EQUAL(droidhub::State::Disconnected, b.dh.state());
  TEST_ASSERT_FALSE(fake::relay.open);
}

void test_a_dropped_socket_still_rejoins() {
  Board b;
  b.join();
  fake::relay.send(std::string(16 * 1024, 'x'));  // more than the WebSockets library takes: it hangs up
  b.run(30);
  TEST_ASSERT_EQUAL(droidhub::State::Reconnecting, b.dh.state());
  b.run(2000);
  b.join();
  TEST_ASSERT_EQUAL(2, fake::relay.accepted);
  b.dh.disconnect();
  b.run(5000);
  TEST_ASSERT_EQUAL(2, fake::relay.accepted);
  TEST_ASSERT_FALSE(fake::relay.open);
  b.dh.connect();
  b.join();
  TEST_ASSERT_EQUAL(3, fake::relay.accepted);
  TEST_ASSERT_EQUAL(0, fake::relay.leaked);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_a_key_with_spaces_around_it_works);
  RUN_TEST(test_the_largest_message_arrives_and_the_board_stays_connected);
  RUN_TEST(test_removed_ends_the_connection_and_frees_the_socket);
  RUN_TEST(test_no_socket_is_left_behind);
  RUN_TEST(test_a_dropped_socket_still_rejoins);
  return UNITY_END();
}
