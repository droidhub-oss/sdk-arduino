// What the DroidHub Arduino library hands your code. Portable C++17: no Arduino here.
#pragma once

#include <ArduinoJson.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace droidhub {

/** The link to the room. */
enum class State : uint8_t {
  /** Not started, or disconnect() was called. */
  Disconnected,
  /** Joining: the socket is opening or waiting for the room. */
  Connecting,
  /** In the room: data, RPC and events flow. */
  Connected,
  /** Was in the room and lost it; reconnecting by itself. */
  Reconnecting,
};

/** What send() and call() report instead of throwing. */
enum class Result : uint8_t {
  Ok,
  /** Not in the room right now. */
  NotConnected,
  /** The key or the server doesn't allow it (data.publish). */
  InsufficientCapability,
  /** The room is paused: nobody can send data or call a method until it's resumed. */
  RoomPaused,
  /** A bad topic or method name. */
  InvalidRequest,
  /** Over 15 KiB, or more than this board has memory to send. */
  TooLarge,
  /** The key isn't a DroidHub key: it starts with neither dh_api_ nor dh_sk_. */
  InvalidKey,
};

const char* toString(State state);
const char* toString(Result result);

/** Whether the room is paused, since when and why: `if (dh.paused())`. */
struct PauseState {
  bool active = false;
  std::string at;
  /** Empty when none was given. */
  std::string reason;

  explicit operator bool() const { return active; }
};

/** Someone else in the room. */
struct Participant {
  std::string identity;
  std::string name;
  /** What their connection may do: "data.publish", "video.receive"... */
  std::vector<std::string> can;
  /** The name their video is published under; empty when they publish none. */
  std::string video;
};

/** A data message received in the room. */
struct Message {
  std::string topic;
  /** The sender's identity. Empty when a server sent it (see hasSender). */
  std::string from;
  /** False when a server sent it through the API. */
  bool hasSender = false;
  /** The bytes, as sent. May hold zero bytes; text() is NUL-terminated anyway. */
  std::string payload;

  const char* text() const { return payload.c_str(); }
  const uint8_t* data() const { return reinterpret_cast<const uint8_t*>(payload.data()); }
  size_t length() const { return payload.size(); }
  /** Parse the payload as JSON into `doc`. */
  DeserializationError json(JsonDocument& doc) const;
};

/** How to join a room: the same options as connect() in the JavaScript SDK. */
struct ConnectOptions {
  /**
   * Required with an API key. A stream key connects as its fixed identity (a
   * different one fails with identity_fixed), or as a made-up guest identity
   * when it has none.
   */
  std::string identity;
  /** What the connection may do. The relay carries data only, so this stays {"data.publish"}. */
  std::vector<std::string> can{"data.publish"};
  /** The name others see. */
  std::string name;
};

/** An HTTPS request the core wants made: the transport makes it and hands back the answer. */
struct HttpRequest {
  std::string method;
  std::string url;
  /** "Bearer dh_…": the key, exactly as every DroidHub SDK sends it. */
  std::string authorization;
  /** JSON, or empty for none. */
  std::string body;
  /** The DroidHub-SDK header every API request sends: "arduino/<version>". */
  std::string sdk;
  /** Give up on the request after this long without an answer. 0: no limit (or the platform's longest). */
  uint32_t timeoutMs = 60000;
};

struct SendOptions {
  /** Reliable messages arrive in order and are retried; lossy ones are faster and may drop. */
  bool reliable = true;
  /** Only these identities receive it. Empty: everyone in the room. */
  std::vector<std::string> to;
};

/** An RPC call to one of this connection's methods. Reply or fail before the handler returns. */
class RpcRequest {
 public:
  RpcRequest(const std::string& method, const std::string& from, JsonVariantConst payload)
      : method_(method), from_(from), payload_(payload) {}

  const std::string& method() const { return method_; }
  /** Who called. */
  const std::string& from() const { return from_; }
  /** What they sent (null when nothing). */
  JsonVariantConst payload() const { return payload_; }

  /**
   * The answer: fill it in (`req.reply()["percent"] = 87`). Leave it empty to
   * answer null. Every call returns the same answer, so fields add up.
   */
  JsonVariant reply() {
    if (replied_) return answer_.as<JsonVariant>();
    replied_ = true;
    return answer_.to<JsonVariant>();
  }
  /** Answer with an error: the caller gets a DroidHubError with this code. */
  void fail(const char* code, const char* message) {
    failed_ = true;
    code_ = code ? code : "rpc_error";
    message_ = message ? message : "";
  }

  bool failed() const { return failed_; }
  const std::string& code() const { return code_; }
  const std::string& message() const { return message_; }
  JsonDocument& answer() { return answer_; }

 private:
  const std::string& method_;
  const std::string& from_;
  JsonVariantConst payload_;
  JsonDocument answer_;
  bool replied_ = false;
  bool failed_ = false;
  std::string code_;
  std::string message_;
};

/** The outcome of rpc.call(). */
struct RpcResult {
  bool ok = false;
  /** The answer, when ok. */
  JsonVariantConst payload;
  /** Why it failed: "rpc_timeout", "rpc_unknown_method", "not_connected", or the handler's own code. */
  std::string code;
  std::string message;
};

using MessageHandler = std::function<void(const Message&)>;
using RpcHandler = std::function<void(RpcRequest&)>;
using RpcCallback = std::function<void(const RpcResult&)>;
using StateHandler = std::function<void(State)>;
using PausedHandler = std::function<void(const PauseState&)>;
using CapabilitiesHandler = std::function<void(const std::vector<std::string>&)>;
using ParticipantHandler = std::function<void(const Participant&)>;
/** The API or the relay refused the connection, the room refused a message, or one didn't fit in memory: a code, a message, and seconds until the next try (0: there's none). */
using ErrorHandler = std::function<void(const char* code, const char* message, uint32_t retrySeconds)>;

}  // namespace droidhub
