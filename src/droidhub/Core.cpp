#include "Core.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace droidhub {

namespace {

constexpr size_t kMaxPayload = 15 * 1024;
constexpr size_t kMaxFrame = 16 * 1024;
constexpr uint32_t kMaxBackoffMs = 60000;
/** A call's local deadline past its own timeout: the relay answers first unless the link died. */
constexpr uint32_t kCallGraceMs = 3000;

bool validName(const char* s, size_t max) {
  if (!s || !*s) return false;
  size_t n = std::strlen(s);
  if (n > max) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
              c == ':' || c == '-';
    if (!ok) return false;
  }
  return true;
}

bool validTopic(const char* topic) {
  if (!topic || !*topic) return false;
  size_t n = std::strlen(topic);
  return n <= 128 && std::strncmp(topic, "dh.", 3) != 0;
}

const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int b64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

/**
 * The room's e-stop from a relay frame: null when clear, an object when
 * latched. Anything else can't say whether the room is e-stopped, so it counts
 * as e-stopped (fail safe, ESTOP-4). The relay reads the room's state, its
 * version included, and sends what its SDK made of it.
 */
Estop estopFrom(JsonVariantConst e) {
  Estop estop;
  if (e.isNull()) return estop;
  estop.active = true;
  if (!e.is<JsonObjectConst>()) {
    estop.reason = "This SDK can't read the room's safety state: update it.";
    return estop;
  }
  estop.at = e["at"] | "";
  estop.reason = e["reason"] | "";
  return estop;
}

}  // namespace

std::string base64Encode(const uint8_t* data, size_t length) {
  std::string out;
  out.reserve((length + 2) / 3 * 4);
  for (size_t i = 0; i < length; i += 3) {
    uint32_t n = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < length) n |= static_cast<uint32_t>(data[i + 1]) << 8;
    if (i + 2 < length) n |= data[i + 2];
    out += kB64[(n >> 18) & 63];
    out += kB64[(n >> 12) & 63];
    out += i + 1 < length ? kB64[(n >> 6) & 63] : '=';
    out += i + 2 < length ? kB64[n & 63] : '=';
  }
  return out;
}

bool base64Decode(const char* text, std::string& out) {
  out.clear();
  uint32_t buffer = 0;
  int bits = 0;
  for (const char* p = text; *p; p++) {
    if (*p == '=') break;
    if (*p == '\n' || *p == '\r' || *p == ' ') continue;
    int v = b64Value(*p);
    if (v < 0) return false;
    buffer = (buffer << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out += static_cast<char>((buffer >> bits) & 0xFF);
    }
  }
  return true;
}

const char* toString(State state) {
  switch (state) {
    case State::Disconnected:
      return "disconnected";
    case State::Connecting:
      return "connecting";
    case State::Connected:
      return "connected";
    case State::Reconnecting:
      return "reconnecting";
  }
  return "unknown";
}

const char* toString(Result result) {
  switch (result) {
    case Result::Ok:
      return "ok";
    case Result::NotConnected:
      return "not_connected";
    case Result::InsufficientCapability:
      return "insufficient_capability";
    case Result::Estopped:
      return "estopped";
    case Result::InvalidRequest:
      return "invalid_request";
    case Result::TooLarge:
      return "payload_too_large";
    case Result::InvalidKey:
      return "invalid_key";
  }
  return "unknown";
}

Core::Core() : random_([] { return static_cast<uint32_t>(std::rand()); }) {}

bool Core::can(const char* capability) const {
  return std::find(can_.begin(), can_.end(), capability) != can_.end();
}

void Core::configure(const std::string& key, const std::string& baseUrl, const std::string& relayUrl,
                     const std::string& board) {
  // A key pasted from the console often brings a space or a newline with it.
  const size_t first = key.find_first_not_of(" \t\r\n");
  key_ = first == std::string::npos ? std::string() : key.substr(first, key.find_last_not_of(" \t\r\n") - first + 1);
  baseUrl_ = baseUrl;
  while (!baseUrl_.empty() && baseUrl_.back() == '/') baseUrl_.pop_back();
  relayUrl_ = relayUrl;
  board_ = board;
}

void Core::setState(State state) {
  if (state == state_) return;
  state_ = state;
  for (auto& handler : stateHandlers_) handler(state);
}

bool Core::write(const JsonDocument& doc) {
  if (!writer_) return false;
  std::string frame;
  serializeJson(doc, frame);
  if (frame.size() > kMaxFrame) return false;
  return writer_(frame);
}

// ------------------------------------------------------------------ lifecycle

Result Core::connect(const std::string& roomId, const ConnectOptions& options, uint32_t now) {
  now_ = now;
  if (key_.rfind("dh_api_", 0) != 0 && key_.rfind("dh_sk_", 0) != 0) return Result::InvalidKey;
  // A stream key knows its room; an API key reaches many, so it names one.
  if (roomId.empty() && key_.rfind("dh_sk_", 0) != 0) return Result::InvalidRequest;
  if (key_.rfind("dh_api_", 0) == 0 && options.identity.empty()) return Result::InvalidRequest;
  roomId_ = roomId;
  options_ = options;
  started_ = true;
  ended_ = false;
  backoffMs_ = 1000;
  reconnectDelayMs_ = 1000;
  phase_ = roomId_.empty() ? Phase::NeedWhoami : Phase::NeedGrant;
  setState(State::Connecting);
  return Result::Ok;
}

void Core::disconnect(uint32_t now) {
  now_ = now;
  if (!started_) return;
  started_ = false;
  ended_ = true;
  helloSent_ = false;
  phase_ = Phase::Idle;
  grant_.clear();
  failCalls("not_connected", "The connection ended.");
  setState(State::Disconnected);
  for (auto& f : failsafes_) f.disconnected();
}

std::string pathSegment(const std::string& value) {
  static const char hex[] = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : value) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::strchr("-_.!~*'()", c)) {
      out += static_cast<char>(c);
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

bool Core::takeHttpRequest(HttpRequest& out) {
  if (phase_ != Phase::NeedWhoami && phase_ != Phase::NeedGrant) return false;
  out = HttpRequest();
  out.authorization = "Bearer " + key_;
  out.sdk = DROIDHUB_SDK;
  out.timeoutMs = httpTimeoutMs_;
  if (phase_ == Phase::NeedWhoami) {
    // The key's own room, as `dh.whoami()` tells a stream key.
    out.method = "GET";
    out.url = baseUrl_ + "/api/v2/key";
    phase_ = Phase::AwaitWhoami;
    return true;
  }
  // The connect grant, exactly as `dh.room(id).grant(options)` asks for it.
  JsonDocument body;
  if (!options_.identity.empty()) body["identity"] = options_.identity;
  JsonArray can = body["can"].to<JsonArray>();
  for (auto& c : options_.can) can.add(c);
  if (!options_.name.empty()) body["name"] = options_.name;
  out.method = "POST";
  out.url = baseUrl_ + "/api/v2/rooms/" + pathSegment(roomId_) + "/connect";
  serializeJson(body, out.body);
  phase_ = Phase::AwaitGrant;
  return true;
}

void Core::httpResponse(int status, const char* body, size_t length, uint32_t retryAfterSeconds, uint32_t now) {
  now_ = now;
  if (phase_ != Phase::AwaitWhoami && phase_ != Phase::AwaitGrant) return;
  if (status < 200 || status >= 300) return apiError(status, body, length, retryAfterSeconds, now);
  JsonDocument doc;
  if (deserializeJson(doc, body, length)) return apiError(0, "", 0, 0, now);
  if (phase_ == Phase::AwaitWhoami) {
    const char* room = doc["roomId"] | "";
    if (std::strcmp(doc["kind"] | "", "stream") != 0 || !*room) {
      for (auto& handler : errorHandlers_) handler("invalid_request", "connect() without a room needs a stream key.", 0);
      disconnect(now);
      return;
    }
    roomId_ = room;
    phase_ = Phase::NeedGrant;
    return;
  }
  grant_.assign(body, length);
  phase_ = Phase::NeedSocket;
}

/**
 * The API refused (or never answered) a request. Wait as long as the answer
 * deserves: the same answer again sooner would change nothing.
 */
void Core::apiError(int status, const char* body, size_t length, uint32_t retryAfterSeconds, uint32_t now) {
  std::string code = status == 0 ? "network_error" : "http_error";
  std::string message;
  JsonDocument doc;
  if (length && !deserializeJson(doc, body, length)) {
    code = doc["error"]["code"] | code.c_str();
    message = doc["error"]["message"] | "";
  }
  uint32_t retry;
  if (status == 429) {
    retry = retryAfterSeconds ? retryAfterSeconds : 10;
  } else if (status == 401 || status == 403 || status == 404 || status == 400) {
    retry = 60;  // the key, the room or the options: needs someone to change something
  } else if (status == 402) {
    retry = 15 * 60;  // usage_limit_reached, spend_cap_reached: a billing state, changed by a person, not a retry
  } else if (status == 409) {
    retry = retryAfterSeconds ? retryAfterSeconds : 30;  // a limit: room_full, too_many_connections...
  } else {
    backoff();  // no answer, or the API failed: back off
    retry = (reconnectDelayMs_ + 999) / 1000;
  }
  for (auto& handler : errorHandlers_) handler(code.c_str(), message.c_str(), retry);
  retryIn(retry * 1000, now);
}

void Core::retryIn(uint32_t ms, uint32_t now) {
  phase_ = Phase::Waiting;
  retryAt_ = now + ms;
}

bool Core::takeSocketRequest() {
  if (phase_ != Phase::NeedSocket) return false;
  phase_ = Phase::Socket;
  return true;
}

void Core::opened(uint32_t now) {
  now_ = now;
  if (!started_ || phase_ != Phase::Socket || grant_.empty()) return;
  JsonDocument hello;
  hello["t"] = "hello";
  hello["v"] = 1;
  hello["sdk"] = DROIDHUB_SDK;
  if (!board_.empty()) hello["board"] = board_;
  if (!methods_.empty()) {
    JsonArray rpc = hello["rpc"].to<JsonArray>();
    for (auto& entry : methods_) rpc.add(entry.first);
  }
  JsonDocument grant;
  if (deserializeJson(grant, grant_)) return;
  hello["grant"] = grant.as<JsonVariantConst>();
  // A grant joins once: the next socket gets a new one.
  grant_.clear();
  errorDelay_ = false;
  helloSent_ = write(hello);
}

void Core::closed(uint32_t now) {
  now_ = now;
  helloSent_ = false;
  if (!started_) return;
  if (phase_ != Phase::Socket) return;
  grant_.clear();
  linkDown(now);
  // An error frame said when to come back; any other close backs off.
  if (!errorDelay_) backoff();
  errorDelay_ = false;
  retryIn(reconnectDelayMs_, now);
}

void Core::backoff() {
  // 1 s doubling to 60 s, ±20 % jitter, so many clients don't reconnect in step.
  const uint32_t jitter = backoffMs_ / 5;
  const uint32_t spread = jitter ? random_() % (2 * jitter + 1) : 0;
  reconnectDelayMs_ = backoffMs_ - jitter + spread;
  backoffMs_ = std::min(backoffMs_ * 2, kMaxBackoffMs);
}

void Core::linkDown(uint32_t now) {
  (void)now;
  failCalls("not_connected", "The link dropped before the answer came.");
  if (state_ == State::Connected) setState(State::Reconnecting);
  for (auto& f : failsafes_) f.reconnecting();
}

void Core::failCalls(const char* code, const char* message) {
  auto calls = std::move(calls_);
  calls_.clear();
  for (auto& entry : calls) {
    RpcResult result;
    result.code = code;
    result.message = message;
    entry.second.done(result);
  }
}

void Core::tick(uint32_t now) {
  now_ = now;
  if (started_ && phase_ == Phase::Waiting && static_cast<int32_t>(now - retryAt_) >= 0) {
    phase_ = roomId_.empty() ? Phase::NeedWhoami : Phase::NeedGrant;
  }
  for (auto it = calls_.begin(); it != calls_.end();) {
    if (static_cast<int32_t>(now - it->second.deadline) >= 0) {
      RpcCallback done = std::move(it->second.done);
      it = calls_.erase(it);
      RpcResult result;
      result.code = "rpc_timeout";
      result.message = "No answer came back.";
      done(result);
    } else {
      ++it;
    }
  }
  for (auto it = failsafes_.begin(); it != failsafes_.end(); ++it) it->tick(now);
}

// --------------------------------------------------------------------- frames

void Core::received(const char* text, size_t length, uint32_t now) {
  now_ = now;
  JsonDocument frame;
  if (deserializeJson(frame, text, length)) return;
  if (!frame.is<JsonObject>()) return;
  onFrame(frame, now);
}

void Core::onFrame(JsonDocument& doc, uint32_t now) {
  JsonObjectConst frame = doc.as<JsonObjectConst>();
  const char* t = frame["t"] | "";
  if (std::strcmp(t, "ready") == 0) return onReady(frame, now);
  if (std::strcmp(t, "error") == 0) {
    const char* code = frame["code"] | "unavailable";
    const char* message = frame["message"] | "";
    // Another device connected with this identity and took its place. Taking it back would only start the
    // two evicting each other, forever: end the connection; the app decides whether to connect again.
    if (std::strcmp(code, "superseded") == 0) {
      for (auto& handler : errorHandlers_) handler(code, message, 0);
      disconnect(now);
      return;
    }
    uint32_t retry = frame["retry"] | 10;
    reconnectDelayMs_ = retry * 1000;
    errorDelay_ = true;
    for (auto& handler : errorHandlers_) handler(code, message, retry);
    return;
  }
  if (state_ != State::Connected && state_ != State::Reconnecting) return;
  if (std::strcmp(t, "data") == 0) return onData(frame, now);
  if (std::strcmp(t, "request") == 0) return onRequest(frame);
  if (std::strcmp(t, "result") == 0) return onResult(frame);
  if (std::strcmp(t, "refused") == 0) {
    const char* code = frame["code"] | "unavailable";
    const char* message = frame["message"] | "";
    for (auto& handler : errorHandlers_) handler(code, message, 0);
    return;
  }
  if (std::strcmp(t, "estop") == 0) {
    Estop estop = estopFrom(frame["estop"]);
    if (estop.active == estop_.active && estop.at == estop_.at && estop.reason == estop_.reason) return;
    estop_ = estop;
    for (auto& f : failsafes_) f.estop(estop.active);
    for (auto& handler : estopHandlers_) handler(estop_);
    return;
  }
  if (std::strcmp(t, "can") == 0) {
    can_ = stringsFrom(frame["can"]);
    for (auto& handler : canHandlers_) handler(can_);
    return;
  }
  if (std::strcmp(t, "joined") == 0 || std::strcmp(t, "left") == 0 || std::strcmp(t, "updated") == 0) {
    Participant p = participantFrom(frame["participant"]);
    auto existing = std::find_if(participants_.begin(), participants_.end(),
                                 [&](const Participant& q) { return q.identity == p.identity; });
    if (t[0] == 'l') {
      if (existing != participants_.end()) participants_.erase(existing);
      for (auto& f : failsafes_) f.participantLeft(p.identity);
      for (auto& handler : leftHandlers_) handler(p);
    } else {
      if (existing != participants_.end()) *existing = p;
      else participants_.push_back(p);
      for (auto& handler : (t[0] == 'j' ? joinedHandlers_ : updatedHandlers_)) handler(p);
    }
    return;
  }
  if (std::strcmp(t, "link") == 0) {
    const char* link = frame["state"] | "";
    if (std::strcmp(link, "reconnecting") == 0) {
      linkDown(now);
    } else if (std::strcmp(link, "connected") == 0 && state_ == State::Reconnecting) {
      setState(State::Connected);
    }
    return;
  }
}

void Core::onReady(JsonObjectConst frame, uint32_t now) {
  (void)now;
  roomId_ = frame["room"] | "";
  identity_ = frame["identity"] | "";
  can_ = stringsFrom(frame["can"]);
  Estop estop = estopFrom(frame["estop"]);
  const bool estopChanged = estop.active != estop_.active || estop.at != estop_.at;
  estop_ = estop;
  participants_.clear();
  for (JsonObjectConst p : frame["participants"].as<JsonArrayConst>()) participants_.push_back(participantFrom(p));
  backoffMs_ = 1000;
  reconnectDelayMs_ = 1000;
  setState(State::Connected);
  if (estopChanged) {
    for (auto& f : failsafes_) f.estop(estop_.active);
    for (auto& handler : estopHandlers_) handler(estop_);
  }
}

void Core::onData(JsonObjectConst frame, uint32_t now) {
  Message message;
  message.topic = frame["topic"] | "";
  JsonVariantConst from = frame["from"];
  message.hasSender = from.is<const char*>();
  if (message.hasSender) message.from = from.as<const char*>();
  if (frame["text"].is<const char*>()) {
    message.payload = frame["text"].as<const char*>();
  } else if (frame["b64"].is<const char*>()) {
    if (!base64Decode(frame["b64"].as<const char*>(), message.payload)) return;
  } else {
    return;
  }
  auto range = topicHandlers_.equal_range(message.topic);
  // dh.* is the platform's own (v1 heartbeats and the like): only a handler for that exact topic sees it,
  // never "*" and never a failsafe, so it can't count as a command.
  if (message.topic.compare(0, 3, "dh.") == 0) {
    for (auto it = range.first; it != range.second; ++it) it->second(message);
    return;
  }
  // The failsafe sees input before the app's handlers, so `active()` is current inside them.
  const bool up = linkUp();
  for (auto& f : failsafes_) f.input(message.topic, message.from, message.hasSender, up, estop_.active, now);
  for (auto it = range.first; it != range.second; ++it) it->second(message);
  auto all = topicHandlers_.equal_range("*");
  for (auto it = all.first; it != all.second; ++it) it->second(message);
}

void Core::onRequest(JsonObjectConst frame) {
  const std::string id = frame["id"] | "";
  const std::string method = frame["method"] | "";
  const std::string from = frame["from"] | "";
  if (id.empty()) return;
  JsonDocument answer;
  answer["t"] = "answer";
  answer["id"] = id;
  auto handler = methods_.find(method);
  if (handler == methods_.end()) {
    answer["ok"] = false;
    answer["error"]["code"] = "rpc_unknown_method";
    answer["error"]["message"] = std::string(identity_) + " doesn't handle " + method + ".";
    write(answer);
    return;
  }
  RpcRequest request(method, from, frame["payload"]);
  handler->second(request);
  if (request.failed()) {
    answer["ok"] = false;
    answer["error"]["code"] = request.code();
    answer["error"]["message"] = request.message();
  } else {
    answer["ok"] = true;
    answer["payload"] = request.answer().as<JsonVariantConst>();
  }
  write(answer);
}

void Core::onResult(JsonObjectConst frame) {
  if (!frame["id"].is<uint32_t>()) return;
  auto it = calls_.find(frame["id"].as<uint32_t>());
  if (it == calls_.end()) return;
  RpcCallback done = std::move(it->second.done);
  calls_.erase(it);
  RpcResult result;
  result.ok = frame["ok"] | false;
  if (result.ok) {
    result.payload = frame["payload"];
  } else {
    result.code = frame["error"]["code"] | "rpc_error";
    result.message = frame["error"]["message"] | "";
  }
  done(result);
}

Participant Core::participantFrom(JsonObjectConst p) {
  Participant participant;
  participant.identity = p["identity"] | "";
  participant.name = p["name"] | "";
  participant.can = stringsFrom(p["can"]);
  participant.video = p["video"] | "";
  return participant;
}

std::vector<std::string> Core::stringsFrom(JsonArrayConst a) {
  std::vector<std::string> out;
  for (JsonVariantConst v : a) {
    if (v.is<const char*>()) out.emplace_back(v.as<const char*>());
  }
  return out;
}

// ----------------------------------------------------------------------- data

Result Core::canSend(const char* topic) const {
  if (!validTopic(topic)) return Result::InvalidRequest;
  if (state_ != State::Connected) return Result::NotConnected;
  if (!can("data.publish")) return Result::InsufficientCapability;
  if (estop_.active) return Result::Estopped;
  return Result::Ok;
}

Result Core::sendPayload(const char* topic, const char* field, const std::string& value, const SendOptions& options) {
  JsonDocument frame;
  frame["t"] = "data";
  frame["topic"] = topic;
  frame[field] = value;
  if (!options.reliable) frame["reliable"] = false;
  if (!options.to.empty()) {
    JsonArray to = frame["to"].to<JsonArray>();
    for (auto& identity : options.to) to.add(identity);
  }
  return write(frame) ? Result::Ok : Result::NotConnected;
}

Result Core::Data::send(const char* topic, const char* text, const SendOptions& options) {
  return send(topic, std::string(text ? text : ""), options);
}

Result Core::Data::send(const char* topic, const std::string& text, const SendOptions& options) {
  Result ok = core_.canSend(topic);
  if (ok != Result::Ok) return ok;
  if (text.size() > kMaxPayload) return Result::TooLarge;
  return core_.sendPayload(topic, "text", text, options);
}

Result Core::Data::send(const char* topic, const uint8_t* data, size_t length, const SendOptions& options) {
  Result ok = core_.canSend(topic);
  if (ok != Result::Ok) return ok;
  if (length > kMaxPayload) return Result::TooLarge;
  return core_.sendPayload(topic, "b64", base64Encode(data, length), options);
}

Result Core::Data::send(const char* topic, const JsonDocument& doc, const SendOptions& options) {
  std::string text;
  serializeJson(doc, text);
  return send(topic, text, options);
}

void Core::Data::on(const char* topic, MessageHandler handler) {
  core_.topicHandlers_.emplace(topic ? topic : "*", std::move(handler));
}

// ------------------------------------------------------------------------ RPC

void Core::Rpc::handle(const char* method, RpcHandler handler) {
  if (!validName(method, 64)) return;
  const bool added = core_.methods_.find(method) == core_.methods_.end();
  core_.methods_[method] = std::move(handler);
  // Registered after joining: tell the relay. Before: the hello lists it.
  if (added && core_.helloSent_) {
    JsonDocument frame;
    frame["t"] = "handle";
    frame["method"] = method;
    core_.write(frame);
  }
}

Result Core::Rpc::call(const char* identity, const char* method, RpcCallback done, uint32_t timeoutMs) {
  JsonDocument none;
  return call(identity, method, none, std::move(done), timeoutMs);
}

Result Core::Rpc::call(const char* identity, const char* method, const JsonDocument& payload, RpcCallback done,
                       uint32_t timeoutMs) {
  if (!identity || !*identity || !validName(method, 64)) return Result::InvalidRequest;
  if (core_.state_ != State::Connected) return Result::NotConnected;
  if (!core_.can("data.publish")) return Result::InsufficientCapability;
  const uint32_t id = core_.nextCallId_++;
  JsonDocument frame;
  frame["t"] = "call";
  frame["id"] = id;
  frame["to"] = identity;
  frame["method"] = method;
  frame["payload"] = payload.as<JsonVariantConst>();
  frame["timeoutMs"] = timeoutMs;
  if (!core_.write(frame)) return Result::NotConnected;
  // The relay answers within timeoutMs; the grace covers a link that dies meanwhile.
  core_.calls_[id] = PendingCall{std::move(done), core_.now_ + timeoutMs + kCallGraceMs};
  return Result::Ok;
}

// -------------------------------------------------------------------- failsafe

Failsafe& Core::failsafe(const FailsafeOptions& options) {
  // Made before begin() it waits for the room like any other; made after end() it's closed.
  failsafes_.emplace_back(options, linkUp(), ended_, estop_.active, now_);
  return failsafes_.back();
}

}  // namespace droidhub
