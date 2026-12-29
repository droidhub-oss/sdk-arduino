#include "Failsafe.h"

#include <algorithm>

namespace droidhub {

const char* toString(FailsafeReason reason) {
  switch (reason) {
    case FailsafeReason::Timeout:
      return "timeout";
    case FailsafeReason::SenderLeft:
      return "sender_left";
    case FailsafeReason::Estop:
      return "estop";
    case FailsafeReason::Reconnecting:
      return "reconnecting";
    case FailsafeReason::Disconnected:
      return "disconnected";
  }
  return "unknown";
}

const char* toString(FailsafeState state) {
  switch (state) {
    case FailsafeState::Idle:
      return "idle";
    case FailsafeState::Active:
      return "active";
    case FailsafeState::Stopped:
      return "stopped";
  }
  return "unknown";
}

Failsafe::Failsafe(FailsafeOptions options, bool linkUp, bool disconnected, bool estopped, uint32_t now)
    : options_(std::move(options)) {
  (void)now;
  if (std::find(options_.topics.begin(), options_.topics.end(), "*") != options_.topics.end()) options_.topics.clear();
  // Already unsafe: start stopped, and say so once the caller has had a chance to listen.
  if (disconnected || !linkUp || estopped) {
    state_ = FailsafeState::Stopped;
    reason_ = disconnected ? FailsafeReason::Disconnected : !linkUp ? FailsafeReason::Reconnecting : FailsafeReason::Estop;
    // Like the JavaScript SDK, one made after disconnect() never announces: it's closed at once.
    if (disconnected) closed_ = true;
    else pendingStop_ = true;
  }
}

void Failsafe::input(const std::string& topic, const std::string& from, bool hasSender, bool linkUp, bool estopped,
                     uint32_t now) {
  if (closed_) return;
  if (!options_.topics.empty() && std::find(options_.topics.begin(), options_.topics.end(), topic) == options_.topics.end())
    return;
  // Nothing moves while the link is down or the room is e-stopped, whatever arrives.
  if (!linkUp || estopped) return;
  sender_ = hasSender ? from : std::string();
  hasSender_ = hasSender;
  timerOn_ = options_.timeoutMs > 0;
  deadline_ = now + options_.timeoutMs;
  if (state_ == FailsafeState::Active) return;
  const bool resumed = state_ == FailsafeState::Stopped;
  state_ = FailsafeState::Active;
  pendingStop_ = false;
  if (resumed) {
    for (auto& handler : resume_) handler();
  }
}

void Failsafe::tick(uint32_t now) {
  if (closed_) return;
  if (pendingStop_) {
    pendingStop_ = false;
    if (state_ == FailsafeState::Stopped) emitStop(reason_);
  }
  // Wrap-safe: millis() rolls over every 49.7 days.
  if (timerOn_ && static_cast<int32_t>(now - deadline_) >= 0) {
    timerOn_ = false;
    stop(FailsafeReason::Timeout);
  }
}

void Failsafe::estop(bool active) {
  if (active) stop(FailsafeReason::Estop);
}

void Failsafe::reconnecting() { stop(FailsafeReason::Reconnecting); }

void Failsafe::disconnected() {
  stop(FailsafeReason::Disconnected);
  closed_ = true;
}

void Failsafe::participantLeft(const std::string& identity) {
  if (hasSender_ && identity == sender_) stop(FailsafeReason::SenderLeft);
}

void Failsafe::stop(FailsafeReason reason) {
  if (closed_ || state_ == FailsafeState::Stopped) return;
  // Silence and a sender leaving only matter once input has started; the e-stop and the link always do.
  if ((reason == FailsafeReason::Timeout || reason == FailsafeReason::SenderLeft) && state_ != FailsafeState::Active) return;
  timerOn_ = false;
  sender_.clear();
  hasSender_ = false;
  state_ = FailsafeState::Stopped;
  reason_ = reason;
  emitStop(reason);
}

void Failsafe::emitStop(FailsafeReason reason) {
  for (auto& handler : stop_) handler(reason);
}

}  // namespace droidhub
