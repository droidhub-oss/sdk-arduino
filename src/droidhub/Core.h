// A DroidHub connection without any network code. It authenticates the way
// every DroidHub SDK does (the key as a Bearer token to API v2), asks for a
// connect grant, and holds the room connection over a WebSocket
// (PROTOCOL.md): HTTP requests and frames out, answers and frames in, timers
// on tick(). The Arduino class (DroidHub.h) does the networking; another
// platform can do its own.
#pragma once

#include <list>
#include <map>
#include <string>
#include <vector>

#include "Failsafe.h"
#include "Types.h"

#ifndef DROIDHUB_VERSION
#define DROIDHUB_VERSION "0.2.0"
#endif

/** What every API request sends as DroidHub-SDK, and the relay hello as sdk. */
#define DROIDHUB_SDK "arduino/" DROIDHUB_VERSION

namespace droidhub {

class Core {
 public:
  /** Writes one text frame to the socket; false if it couldn't. */
  using FrameWriter = std::function<bool(const std::string& frame)>;

  Core();
  virtual ~Core() = default;
  Core(const Core&) = delete;
  Core& operator=(const Core&) = delete;

  // ------------------------------------------------------------ the room

  /** Connected while in the room. */
  State state() const { return state_; }
  bool connected() const { return state_ == State::Connected; }
  /** The room's id, once connected. */
  const std::string& roomId() const { return roomId_; }
  /** This connection's identity in the room, once connected. */
  const std::string& identity() const { return identity_; }
  /** What this connection may do now ("data.publish", ...). Follows the server's changes. */
  const std::vector<std::string>& can() const { return can_; }
  bool can(const char* capability) const;
  /** Whether the room is paused. While it is, nobody can send data. */
  const PauseState& paused() const { return paused_; }
  /** Everyone else in the room right now. */
  const std::vector<Participant>& participants() const { return participants_; }

  // ------------------------------------------------------------ data

  class Data {
   public:
    explicit Data(Core& core) : core_(core) {}
    /** Send text (often JSON) on a topic. Needs data.publish; refused while the room is paused. */
    Result send(const char* topic, const char* text, const SendOptions& options = SendOptions());
    Result send(const char* topic, const std::string& text, const SendOptions& options = SendOptions());
    /** Send bytes on a topic. */
    Result send(const char* topic, const uint8_t* data, size_t length, const SendOptions& options = SendOptions());
    /** Send a JSON document on a topic. */
    Result send(const char* topic, const JsonDocument& doc, const SendOptions& options = SendOptions());
    /** Receive one topic, or every topic with "*". */
    void on(const char* topic, MessageHandler handler);

   private:
    Core& core_;
  };
  Data data{*this};

  // ------------------------------------------------------------ RPC

  class Rpc {
   public:
    explicit Rpc(Core& core) : core_(core) {}
    /** Answer `method` for anyone in the room who calls it. One handler per method. */
    void handle(const char* method, RpcHandler handler);
    /** Call `method` on the connection named `identity`; `done` gets the answer or the failure. */
    Result call(const char* identity, const char* method, const JsonDocument& payload, RpcCallback done,
                uint32_t timeoutMs = 10000);
    /** Call with no payload. */
    Result call(const char* identity, const char* method, RpcCallback done, uint32_t timeoutMs = 10000);

   private:
    Core& core_;
  };
  Rpc rpc{*this};

  // ------------------------------------------------------------ safety

  /**
   * For machines that move: stop after options.timeoutMs without input on
   * options.topics, when the sender leaves, on a pause and when the link
   * drops. It closes when the connection ends (disconnect(), `superseded`,
   * `removed`): after connecting again, make a new one.
   */
  Failsafe& failsafe(const FailsafeOptions& options = FailsafeOptions());

  // ------------------------------------------------------------ events

  void onState(StateHandler handler) { stateHandlers_.push_back(std::move(handler)); }
  void onPaused(PausedHandler handler) { pausedHandlers_.push_back(std::move(handler)); }
  void onCapabilities(CapabilitiesHandler handler) { canHandlers_.push_back(std::move(handler)); }
  void onParticipantJoined(ParticipantHandler handler) { joinedHandlers_.push_back(std::move(handler)); }
  void onParticipantLeft(ParticipantHandler handler) { leftHandlers_.push_back(std::move(handler)); }
  void onParticipantUpdated(ParticipantHandler handler) { updatedHandlers_.push_back(std::move(handler)); }
  /**
   * The API or the relay refused the connection (then it retries after
   * retrySeconds). With retry 0 nothing is retried: `superseded`, `removed`,
   * `revoked` and `room_closed` ended the connection, the room refused a message, or one that arrived
   * didn't fit in memory (`out_of_memory`).
   */
  void onError(ErrorHandler handler) { errorHandlers_.push_back(std::move(handler)); }

  // ------------------------------------------------------------ joining

  /**
   * The key (an API key or a stream key) and the API it belongs to, like
   * `new DroidHub({ key, baseUrl })`. `board` describes the client to the
   * relay.
   */
  void configure(const std::string& key, const std::string& baseUrl, const std::string& board);
  /**
   * Join a room, like `dh.room(roomId).connect(options)`. With an empty
   * roomId a stream key joins its own room (found with GET /api/v2/key).
   * Reconnects by itself until disconnect(), or until another connection takes
   * this identity (`superseded`), this one is removed (`removed`, `revoked`)
   * or the room is deleted (`room_closed`).
   */
  Result connect(const std::string& roomId, const ConnectOptions& options, uint32_t now);
  /** Leave for good: Disconnected, failsafes stop and close. */
  void disconnect(uint32_t now);
  bool started() const { return started_; }

  // ------------------------------------------------------------ for transports

  /** The next HTTPS request to make, once. Answer it with httpResponse(). */
  bool takeHttpRequest(HttpRequest& out);
  /** The answer: its status (0 when there was none), body and Retry-After seconds. */
  void httpResponse(int status, const char* body, size_t length, uint32_t retryAfterSeconds, uint32_t now);
  /** True once when it's time to open the socket to socketUrl(). */
  bool takeSocketRequest();
  /** True from takeSocketRequest() until that socket's close: the time to run the socket. */
  bool wantsSocket() const { return phase_ == Phase::Socket; }
  /** Where the connection travels, as the grant says. */
  const std::string& socketUrl() const { return socketUrl_; }
  /** How long an API request may go without an answer, in ms (default 60000; 0: no limit). */
  void setHttpTimeout(uint32_t ms) { httpTimeoutMs_ = ms; }
  uint32_t httpTimeout() const { return httpTimeoutMs_; }
  void setWriter(FrameWriter writer) { writer_ = std::move(writer); }
  /** The socket opened: say hello, with the grant's token or the last connection's ticket. */
  void opened(uint32_t now);
  /** The socket closed (or a heartbeat declared it dead). */
  void closed(uint32_t now);
  /** A text message arrived whole, in one frame. */
  void received(const char* text, size_t length, uint32_t now);
  /** One part of a text message the relay sent in several (WebSocket fragments). The last one completes it. */
  void receivedPart(const char* text, size_t length, bool first, bool last, uint32_t now);
  /** Run timers: failsafes, call timeouts, the hello deadline. Call often. */
  void tick(uint32_t now);
  /** How long the next attempt waits, after the last failure. */
  uint32_t reconnectDelayMs() const { return reconnectDelayMs_; }
  /** For jitter; defaults to rand(). */
  void setRandom(std::function<uint32_t()> random) { random_ = std::move(random); }

 protected:
  /** Whether `bytes` more fit in memory with room left to work in. Tests override it. */
  virtual bool fits(size_t bytes) const;

 private:
  struct PendingCall {
    RpcCallback done;
    uint32_t deadline;
  };

  enum class Phase : uint8_t { Idle, Waiting, NeedWhoami, AwaitWhoami, NeedGrant, AwaitGrant, NeedSocket, Socket };

  void setState(State state);
  void retryIn(uint32_t ms, uint32_t now);
  void setPaused(JsonVariantConst paused);
  void apiError(int status, const char* body, size_t length, uint32_t retryAfterSeconds, uint32_t now);
  Result write(const JsonDocument& doc);
  Result canSend(const char* topic) const;
  Result sendPayload(const char* topic, const uint8_t* data, size_t length, bool text, const SendOptions& options);
  bool takeBytes(std::string& bytes);
  void dropParts();
  void didntFit(size_t bytes, uint32_t now);
  void onFrame(JsonDocument& frame, std::string& bytes, uint32_t now);
  void onReady(JsonObjectConst frame, uint32_t now);
  void onData(JsonDocument& doc, std::string& bytes, uint32_t now);
  void onRequest(JsonObjectConst frame);
  void onResult(JsonObjectConst frame);
  void linkDown(uint32_t now);
  void failCalls(const char* code, const char* message);
  void backoff();
  void dropTicket();
  bool linkUp() const { return state_ == State::Connected; }
  static Participant participantFrom(JsonObjectConst p);
  static std::vector<std::string> stringsFrom(JsonArrayConst a);

  std::string key_;
  std::string baseUrl_;
  std::string socketUrl_;
  std::string board_;
  uint32_t httpTimeoutMs_ = 60000;
  std::string roomId_;
  ConnectOptions options_;
  Phase phase_ = Phase::Idle;
  uint32_t retryAt_ = 0;
  /** The grant's token for the next socket. It joins once. */
  std::string token_;
  /** Brings a dropped connection back without the API. Each works once, within a minute of the drop. */
  std::string ticket_;
  uint32_t ticketUntil_ = 0;
  bool started_ = false;
  bool helloSent_ = false;
  /** This socket has had its ready. */
  bool ready_ = false;
  bool ended_ = false;
  /** The error frame on this socket set reconnectDelayMs_. */
  bool errorDelay_ = false;
  /** The latest time the transport gave, for deadlines set between ticks. */
  uint32_t now_ = 0;
  State state_ = State::Disconnected;
  std::string identity_;
  std::vector<std::string> can_;
  PauseState paused_;
  std::vector<Participant> participants_;
  /** The message arriving in parts: what's here of it, its size so far, and whether it's being skipped. */
  std::list<std::string> parts_;
  size_t partsSize_ = 0;
  bool inParts_ = false;
  bool skipping_ = false;
  FrameWriter writer_;
  std::function<uint32_t()> random_;
  uint32_t backoffMs_ = 1000;
  uint32_t reconnectDelayMs_ = 1000;
  uint32_t nextCallId_ = 1;

  std::multimap<std::string, MessageHandler> topicHandlers_;
  std::map<std::string, RpcHandler> methods_;
  std::map<uint32_t, PendingCall> calls_;
  std::list<Failsafe> failsafes_;
  std::vector<StateHandler> stateHandlers_;
  std::vector<PausedHandler> pausedHandlers_;
  std::vector<CapabilitiesHandler> canHandlers_;
  std::vector<ParticipantHandler> joinedHandlers_;
  std::vector<ParticipantHandler> leftHandlers_;
  std::vector<ParticipantHandler> updatedHandlers_;
  std::vector<ErrorHandler> errorHandlers_;
};

/** A key without the spaces and newlines around it: one pasted from the console often brings some (AUTH-1). */
std::string trimKey(const std::string& key);
/** An API key or a stream key, by its prefix. */
bool isKey(const std::string& key);
std::string base64Encode(const uint8_t* data, size_t length);
/** A URL path segment, escaped as encodeURIComponent escapes it. */
std::string pathSegment(const std::string& value);
bool base64Decode(const char* text, std::string& out);

}  // namespace droidhub
