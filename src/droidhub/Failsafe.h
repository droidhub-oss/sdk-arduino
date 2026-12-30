// Tells a machine when to stop moving. A port of the JavaScript SDK's
// conn.failsafe(): the same reasons, the same once-per-stop rule.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace droidhub {

/** Why a machine should stop. */
enum class FailsafeReason : uint8_t {
  /** No input for timeoutMs. */
  Timeout,
  /** The connection sending the input left the room. */
  SenderLeft,
  /** The room was paused. */
  Paused,
  /** The link dropped (or hasn't come up yet); it's reconnecting. */
  Reconnecting,
  /** disconnect() was called. */
  Disconnected,
};

/** Idle until the first input, active while input arrives, stopped from a stop until input comes back. */
enum class FailsafeState : uint8_t { Idle, Active, Stopped };

const char* toString(FailsafeReason reason);
const char* toString(FailsafeState state);

struct FailsafeOptions {
  /** Topics whose messages count as input. Empty: every topic. */
  std::vector<std::string> topics;
  /**
   * Stop when no input arrives for this long. Senders keep a machine moving by
   * sending at least this often. 0 turns the timer off.
   */
  uint32_t timeoutMs = 500;
};

class Failsafe {
 public:
  using StopHandler = std::function<void(FailsafeReason)>;
  using ResumeHandler = std::function<void()>;

  /** Link: true while the connection is in the room and not reconnecting. */
  Failsafe(FailsafeOptions options, bool linkUp, bool disconnected, bool paused, uint32_t now);

  FailsafeState state() const { return state_; }
  /** Why it stopped, while it's stopped. */
  FailsafeReason reason() const { return reason_; }
  bool active() const { return state_ == FailsafeState::Active; }
  bool closed() const { return closed_; }

  /**
   * Stop the actuators. Fires once per stop: on silence or the sender leaving
   * while active, and on the room being paused or the link dropping at any time. A
   * failsafe made before the connection is in the room starts stopped and
   * fires on the next loop.
   */
  void onStop(StopHandler handler) { stop_.push_back(std::move(handler)); }
  /** Input arrived again after a stop, with the link up and the room not paused. */
  void onResume(ResumeHandler handler) { resume_.push_back(std::move(handler)); }
  /** Stop watching. disconnect() closes it too. */
  void close() { closed_ = true; }

  // Fed by the library.
  void input(const std::string& topic, const std::string& from, bool hasSender, bool linkUp, bool paused, uint32_t now);
  void tick(uint32_t now);
  void paused(bool active);
  void reconnecting();
  void disconnected();
  void participantLeft(const std::string& identity);

 private:
  void stop(FailsafeReason reason);
  void emitStop(FailsafeReason reason);

  FailsafeOptions options_;
  FailsafeState state_ = FailsafeState::Idle;
  FailsafeReason reason_ = FailsafeReason::Timeout;
  bool closed_ = false;
  bool timerOn_ = false;
  uint32_t deadline_ = 0;
  /** Who sent the input keeping it active; empty when a server sent it. */
  std::string sender_;
  bool hasSender_ = false;
  /** A stop decided at construction, announced on the first tick. */
  bool pendingStop_ = false;
  std::vector<StopHandler> stop_;
  std::vector<ResumeHandler> resume_;
};

}  // namespace droidhub
