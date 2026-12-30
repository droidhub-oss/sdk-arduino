#include "Core.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace droidhub {

namespace {

constexpr size_t kMaxPayload = 15 * 1024;
/** RPC and control frames. */
constexpr size_t kMaxFrame = 16 * 1024;
/** A data frame: 15 KiB of bytes is 20 KiB in base64, plus the topic and the recipients. */
constexpr size_t kMaxDataFrame = 32 * 1024;
/** Frames this small are sent and handled without checking for memory first. */
constexpr size_t kSmall = 4 * 1024;
/** What has to stay free around a large message, for the network stack and the sketch. */
constexpr size_t kHeadroom = 8 * 1024;
/** What one participant takes in memory. */
constexpr size_t kParticipantBytes = 200;
constexpr uint32_t kMinBackoffMs = 1000;
constexpr uint32_t kMaxBackoffMs = 60000;
constexpr uint32_t kMinTicketBackoffMs = 250;
constexpr uint32_t kMaxTicketBackoffMs = 5000;
/** How long after a drop a ticket still brings the connection back. */
constexpr uint32_t kTicketMs = 60000;
/** A call's local deadline past its own timeout: the relay answers first unless the link died. */
constexpr uint32_t kCallGraceMs = 3000;

bool oneOf(const char* code, std::initializer_list<const char*> codes) {
  return std::any_of(codes.begin(), codes.end(), [&](const char* c) { return std::strcmp(code, c) == 0; });
}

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

void appendBase64(std::string& out, const uint8_t* data, size_t length) {
  for (size_t i = 0; i < length; i += 3) {
    uint32_t n = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < length) n |= static_cast<uint32_t>(data[i + 1]) << 8;
    if (i + 2 < length) n |= data[i + 2];
    out += kB64[(n >> 18) & 63];
    out += kB64[(n >> 12) & 63];
    out += i + 1 < length ? kB64[(n >> 6) & 63] : '=';
    out += i + 2 < length ? kB64[n & 63] : '=';
  }
}

/** Whether these bytes are UTF-8. A text frame that isn't costs the connection: the relay's end must close it (RFC 6455). */
bool isUtf8(const uint8_t* s, size_t length) {
  for (size_t i = 0; i < length;) {
    const uint8_t c = s[i++];
    if (c < 0x80) continue;
    const int more = c >= 0xC2 && c <= 0xDF ? 1 : (c & 0xF0) == 0xE0 ? 2 : c >= 0xF0 && c <= 0xF4 ? 3 : 0;
    if (!more || length - i < static_cast<size_t>(more)) return false;
    // Not a longer form than needed, half a surrogate pair, or past U+10FFFF.
    if ((c == 0xE0 && s[i] < 0xA0) || (c == 0xED && s[i] > 0x9F) || (c == 0xF0 && s[i] < 0x90) || (c == 0xF4 && s[i] > 0x8F)) return false;
    for (int n = 0; n < more; n++) {
      if ((s[i++] & 0xC0) != 0x80) return false;
    }
  }
  return true;
}

bool isUtf8(const std::string& s) { return isUtf8(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

/** The letter after the backslash for a JSON escape; 0 for a byte that needs none; 'u' for \u00XX. */
char jsonEscape(uint8_t c) {
  switch (c) {
    case '"':
    case '\\':
      return static_cast<char>(c);
    case '\b':
      return 'b';
    case '\f':
      return 'f';
    case '\n':
      return 'n';
    case '\r':
      return 'r';
    case '\t':
      return 't';
    default:
      return c < 0x20 ? 'u' : 0;
  }
}

size_t escapedSize(const uint8_t* text, size_t length) {
  size_t size = length;
  for (size_t i = 0; i < length; i++) {
    const char e = jsonEscape(text[i]);
    if (e) size += e == 'u' ? 5 : 1;
  }
  return size;
}

void appendEscaped(std::string& out, const uint8_t* text, size_t length) {
  static const char hex[] = "0123456789abcdef";
  for (size_t i = 0; i < length; i++) {
    const char e = jsonEscape(text[i]);
    if (e) out += '\\';
    if (e == 'u') {
      out += "u00";
      out += hex[text[i] >> 4];
      out += hex[text[i] & 15];
    } else {
      out += e ? e : static_cast<char>(text[i]);
    }
  }
}

/**
 * What ArduinoJson reads: a text, or a message in parts, each freed once it's
 * read. One type for both, because each type puts another parser in flash.
 */
struct JsonSource {
  const char* at;
  const char* end;
  std::list<std::string>* parts;

  int read() {
    if (at == end) {
      if (!parts) return -1;
      if (at) parts->pop_front();
      if (parts->empty()) {
        *this = {nullptr, nullptr, nullptr};
        return -1;
      }
      at = parts->front().data();
      end = at + parts->front().size();
    }
    return static_cast<uint8_t>(*at++);
  }
  size_t readBytes(char* buffer, size_t length) {
    size_t n = 0;
    for (int c; n < length && (c = read()) >= 0; n++) buffer[n] = static_cast<char>(c);
    return n;
  }
};

int b64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

/** Base64, a piece at a time. */
struct Base64Decoder {
  uint32_t buffer = 0;
  int bits = 0;
  bool ended = false;

  bool add(const char* text, size_t length, std::string& out) {
    for (size_t i = 0; i < length && !ended; i++) {
      const char c = text[i];
      if (c == '\n' || c == '\r' || c == ' ') continue;
      const int v = b64Value(c);
      if (c == '=') ended = true;
      else if (v < 0) return false;
      if (ended) break;
      buffer = (buffer << 6) | static_cast<uint32_t>(v);
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        out += static_cast<char>((buffer >> bits) & 0xFF);
      }
    }
    return true;
  }
};

DeserializationError parse(JsonDocument& doc, const char* text, size_t length) {
  JsonSource source{text, text + length, nullptr};
  return deserializeJson(doc, source);
}

DeserializationError parse(JsonDocument& doc, std::list<std::string>& parts) {
  JsonSource source{nullptr, nullptr, &parts};
  return deserializeJson(doc, source);
}

}  // namespace

DeserializationError Message::json(JsonDocument& doc) const { return parse(doc, payload.data(), payload.size()); }

std::string trimKey(const std::string& key) {
  const size_t first = key.find_first_not_of(" \t\r\n");
  return first == std::string::npos ? std::string() : key.substr(first, key.find_last_not_of(" \t\r\n") - first + 1);
}

bool isKey(const std::string& key) { return key.rfind("dh_api_", 0) == 0 || key.rfind("dh_sk_", 0) == 0; }

std::string base64Encode(const uint8_t* data, size_t length) {
  std::string out;
  out.reserve((length + 2) / 3 * 4);
  appendBase64(out, data, length);
  return out;
}

bool base64Decode(const char* text, std::string& out) {
  const size_t length = std::strlen(text);
  out.clear();
  out.reserve(length / 4 * 3 + 3);
  return Base64Decoder().add(text, length, out);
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
    case Result::RoomPaused:
      return "room_paused";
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

void Core::configure(const std::string& key, const std::string& baseUrl, const std::string& board) {
  key_ = trimKey(key);
  baseUrl_ = baseUrl;
  while (!baseUrl_.empty() && baseUrl_.back() == '/') baseUrl_.pop_back();
  board_ = board;
}

void Core::setState(State state) {
  if (state == state_) return;
  state_ = state;
  for (auto& handler : stateHandlers_) handler(state);
}

bool Core::fits(size_t bytes) const {
  // volatile, or the compiler may drop the allocation and answer yes.
  void* volatile probe = std::malloc(bytes + kHeadroom);
  if (!probe) return false;
  std::free(probe);
  return true;
}

Result Core::write(const JsonDocument& doc) {
  if (!writer_) return Result::NotConnected;
  const size_t size = measureJson(doc);
  if (size > kMaxFrame || (size > kSmall && !fits(size))) return Result::TooLarge;
  std::string frame;
  frame.reserve(size);
  serializeJson(doc, frame);
  if (!isUtf8(frame)) return Result::InvalidRequest;
  return writer_(frame) ? Result::Ok : Result::NotConnected;
}

// ------------------------------------------------------------------ lifecycle

Result Core::connect(const std::string& roomId, const ConnectOptions& options, uint32_t now) {
  now_ = now;
  if (!isKey(key_)) return Result::InvalidKey;
  // A stream key knows its room; an API key reaches many, so it names one.
  if (roomId.empty() && key_.rfind("dh_sk_", 0) != 0) return Result::InvalidRequest;
  if (key_.rfind("dh_api_", 0) == 0 && options.identity.empty()) return Result::InvalidRequest;
  roomId_ = roomId;
  options_ = options;
  started_ = true;
  ended_ = false;
  backoffMs_ = kMinBackoffMs;
  reconnectDelayMs_ = kMinBackoffMs;
  token_.clear();
  ticket_.clear();
  phase_ = roomId_.empty() ? Phase::NeedWhoami : Phase::NeedGrant;
  setState(State::Connecting);
  return Result::Ok;
}

void Core::disconnect(uint32_t now) {
  now_ = now;
  if (!started_) return;
  // Say goodbye, so the ticket stops working: it's not a drop to come back from.
  if (helloSent_ && writer_) writer_("{\"t\":\"leave\"}");
  started_ = false;
  ended_ = true;
  helloSent_ = false;
  dropParts();
  phase_ = Phase::Idle;
  token_.clear();
  ticket_.clear();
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
  if (parse(doc, body, length)) return apiError(0, "", 0, 0, now);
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
  JsonObjectConst data = doc["data"];
  token_ = data["token"] | "";
  socketUrl_ = data["url"] | "";
  if (std::strcmp(data["kind"] | "", "websocket") != 0 || token_.empty() || socketUrl_.empty()) {
    token_.clear();
    for (auto& handler : errorHandlers_) handler("unsupported_transport", "This version of the library can't carry data the way this server asks. Update it.", 60);
    retryIn(60 * 1000, now);
    return;
  }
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
  if (length && !parse(doc, body, length)) {
    code = doc["error"]["code"] | code.c_str();
    message = doc["error"]["message"] | "";
  }
  uint32_t retry;
  if (status == 429) {
    retry = retryAfterSeconds ? retryAfterSeconds : 10;
  } else if (status == 401 || status == 403 || status == 404 || status == 400 || status == 426) {
    retry = 60;  // the key, the room, the options or this library's version: needs someone to change something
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
  if (!started_ || phase_ != Phase::Socket || (token_.empty() && ticket_.empty())) return;
  JsonDocument hello;
  hello["t"] = "hello";
  hello["v"] = 1;
  hello["sdk"] = DROIDHUB_SDK;
  if (!board_.empty()) hello["board"] = board_;
  if (!methods_.empty()) {
    JsonArray rpc = hello["rpc"].to<JsonArray>();
    for (auto& entry : methods_) rpc.add(entry.first);
  }
  if (!ticket_.empty()) hello["ticket"] = ticket_;
  else hello["token"] = token_;
  token_.clear();  // it joins once: without a ticket, the next socket needs a new grant
  errorDelay_ = false;
  ready_ = false;
  dropParts();
  helloSent_ = write(hello) == Result::Ok;
}

void Core::closed(uint32_t now) {
  now_ = now;
  helloSent_ = false;
  dropParts();
  if (!started_) return;
  if (phase_ != Phase::Socket) return;
  token_.clear();
  // Still waiting for the room (not back since the last drop): the minute runs from that drop.
  if (ready_) ticketUntil_ = now + kTicketMs;
  ready_ = false;
  linkDown(now);
  // An error frame said when to come back; any other close backs off.
  if (!errorDelay_) backoff();
  errorDelay_ = false;
  retryIn(reconnectDelayMs_, now);
}

void Core::backoff() {
  // Doubling, ±20 % jitter, so many clients don't reconnect in step: from 250 ms to 5 s with a ticket, which
  // only asks the relay, and from 1 s to 60 s when it takes a new grant from the API.
  const uint32_t jitter = backoffMs_ / 5;
  const uint32_t spread = jitter ? random_() % (2 * jitter + 1) : 0;
  reconnectDelayMs_ = backoffMs_ - jitter + spread;
  backoffMs_ = std::min(backoffMs_ * 2, ticket_.empty() ? kMaxBackoffMs : kMaxTicketBackoffMs);
}

void Core::dropTicket() {
  ticket_.clear();
  backoffMs_ = std::max(backoffMs_, kMinBackoffMs);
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
    if (!ticket_.empty() && static_cast<int32_t>(now - ticketUntil_) >= 0) dropTicket();
    phase_ = !ticket_.empty() ? Phase::NeedSocket : roomId_.empty() ? Phase::NeedWhoami : Phase::NeedGrant;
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
  const DeserializationError error = parse(frame, text, length);
  if (error == DeserializationError::NoMemory) return didntFit(length, now);
  if (error || !frame.is<JsonObject>()) return;
  std::string none;
  onFrame(frame, none, now);
}

void Core::receivedPart(const char* text, size_t length, bool first, bool last, uint32_t now) {
  now_ = now;
  if (first) {
    dropParts();
    inParts_ = true;
  }
  if (!inParts_) return;  // the rest of a message that isn't text
  partsSize_ += length;
  if (!skipping_ && length) {
    if (fits(length)) {
      parts_.emplace_back(text, length);
    } else {
      // Read past the rest of it: a message this board can't take doesn't cost it the connection.
      skipping_ = true;
      parts_.clear();
    }
  }
  if (!last) return;
  const size_t size = partsSize_;
  std::string bytes;
  bool fit = !skipping_ && takeBytes(bytes);
  JsonDocument frame;
  DeserializationError error;
  if (fit) {
    error = parse(frame, parts_);
    fit = error != DeserializationError::NoMemory;
  }
  dropParts();
  if (!fit) {
    frame.clear();
    return didntFit(size, now);
  }
  if (error || !frame.is<JsonObject>()) return;
  onFrame(frame, bytes, now);
}

/**
 * Decode a data message's base64 straight out of its parts, freeing them on
 * the way, and leave the rest of the message to the JSON parser: as a JSON
 * string, 15 KiB would need 48 KB for a moment, 32 of it in one piece. Raw,
 * `"b64":"` is always that field: inside a JSON string its quotes are escaped.
 * False when the bytes don't fit in memory.
 */
bool Core::takeBytes(std::string& bytes) {
  static const char key[] = "\"b64\":\"";
  if (parts_.empty() || parts_.front().compare(0, 11, "{\"t\":\"data\"") != 0) return true;
  size_t at = parts_.front().find(key);
  if (at == std::string::npos) return true;
  at += sizeof(key) - 1;
  const size_t most = (partsSize_ - at) / 4 * 3 + 3;
  if (!fits(most)) return false;
  bytes.reserve(most);
  std::string start = parts_.front().substr(0, at);
  Base64Decoder decoder;
  for (; !parts_.empty(); at = 0) {
    std::string& part = parts_.front();
    const size_t quote = part.find('"', at);
    const size_t end = quote == std::string::npos ? part.size() : quote;
    if (!decoder.add(part.data() + at, end - at, bytes)) {
      parts_.clear();  // not base64: nothing is left to parse, so the message is ignored
      return true;
    }
    if (quote != std::string::npos) {
      part.erase(0, quote);
      break;
    }
    parts_.pop_front();
  }
  parts_.push_front(std::move(start));
  return true;
}

void Core::dropParts() {
  parts_.clear();
  partsSize_ = 0;
  inParts_ = false;
  skipping_ = false;
}

/** A message from the room was too large for the memory this board has free: say so, and carry on without it. */
void Core::didntFit(size_t bytes, uint32_t now) {
  char what[96];
  std::snprintf(what, sizeof(what), "A message of %lu bytes didn't fit in this board's free memory.", static_cast<unsigned long>(bytes));
  if (phase_ == Phase::Socket && !ready_) {
    // It was the room itself (a crowded one): there's no connection without it. Try again when it may have changed.
    reconnectDelayMs_ = kMaxBackoffMs;
    errorDelay_ = true;
    for (auto& handler : errorHandlers_) handler("out_of_memory", what, kMaxBackoffMs / 1000);
    closed(now);
    return;
  }
  for (auto& handler : errorHandlers_) handler("out_of_memory", what, 0);
}

/** `bytes`: a data message's payload, when it came in parts and is decoded already. */
void Core::onFrame(JsonDocument& doc, std::string& bytes, uint32_t now) {
  JsonObjectConst frame = doc.as<JsonObjectConst>();
  const char* t = frame["t"] | "";
  if (std::strcmp(t, "ready") == 0) return onReady(frame, now);
  if (std::strcmp(t, "error") == 0) {
    const char* code = frame["code"] | "unavailable";
    const char* message = frame["message"] | "";
    // Another device connected with this identity and took its place, someone removed this one from the room,
    // or the key or the room is gone. Coming back by itself would start two devices evicting each other
    // forever, or undo what an admin did (LINK-3): end the connection; the app decides whether to connect again.
    if (oneOf(code, {"superseded", "removed", "revoked", "room_closed"})) {
      for (auto& handler : errorHandlers_) handler(code, message, 0);
      disconnect(now);
      return;
    }
    // A relay restarting, or one that lost the room: another copy takes the ticket right away.
    if (!ticket_.empty() && oneOf(code, {"shutting_down", "unavailable", "too_slow"})) {
      backoff();
      errorDelay_ = true;
      for (auto& handler : errorHandlers_) handler(code, message, (reconnectDelayMs_ + 999) / 1000);
      return;
    }
    dropTicket();
    uint32_t retry = frame["retry"] | 10;
    reconnectDelayMs_ = retry * 1000;
    errorDelay_ = true;
    for (auto& handler : errorHandlers_) handler(code, message, retry);
    return;
  }
  if (state_ != State::Connected && state_ != State::Reconnecting) return;
  if (std::strcmp(t, "data") == 0) return onData(doc, bytes, now);
  if (std::strcmp(t, "request") == 0) return onRequest(frame);
  if (std::strcmp(t, "result") == 0) return onResult(frame);
  if (std::strcmp(t, "refused") == 0) {
    const char* code = frame["code"] | "unavailable";
    const char* message = frame["message"] | "";
    for (auto& handler : errorHandlers_) handler(code, message, 0);
    return;
  }
  if (std::strcmp(t, "paused") == 0) return setPaused(frame["paused"]);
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
  // Gives the memory back too: clear() would keep what a crowded room took.
  std::vector<Participant>().swap(participants_);
  JsonArrayConst others = frame["participants"].as<JsonArrayConst>();
  const size_t crowd = others.size() * kParticipantBytes;
  if (crowd > kSmall && !fits(crowd)) return didntFit(measureJson(frame), now);
  ready_ = true;
  roomId_ = frame["room"] | "";
  identity_ = frame["identity"] | "";
  can_ = stringsFrom(frame["can"]);
  ticket_ = frame["ticket"] | "";
  participants_.reserve(others.size());
  for (JsonObjectConst p : others) participants_.push_back(participantFrom(p));
  backoffMs_ = ticket_.empty() ? kMinBackoffMs : kMinTicketBackoffMs;
  reconnectDelayMs_ = backoffMs_;
  // Before the state: a handler that hears "connected" can already see that nothing may be sent.
  setPaused(frame["paused"]);
  setState(State::Connected);
}

/** Null when the room isn't paused, an object when it is. */
void Core::setPaused(JsonVariantConst p) {
  PauseState paused;
  paused.active = !p.isNull();
  paused.at = p["at"] | "";
  paused.reason = p["reason"] | "";
  if (paused.active == paused_.active && paused.at == paused_.at && paused.reason == paused_.reason) return;
  paused_ = paused;
  for (auto& f : failsafes_) f.paused(paused_.active);
  for (auto& handler : pausedHandlers_) handler(paused_);
}

void Core::onData(JsonDocument& doc, std::string& bytes, uint32_t now) {
  JsonObjectConst frame = doc.as<JsonObjectConst>();
  Message message;
  message.topic = frame["topic"] | "";
  JsonVariantConst from = frame["from"];
  message.hasSender = from.is<const char*>();
  if (message.hasSender) message.from = from.as<const char*>();
  const bool text = frame["text"].is<const char*>();
  // With its size: bytes that happen to be text may hold zeros.
  JsonString value = frame[text ? "text" : "b64"].as<JsonString>();
  if (value.isNull()) return;
  if (!bytes.empty()) {
    message.payload = std::move(bytes);
  } else if (value.size() > kSmall && !fits(text ? value.size() : value.size() / 4 * 3)) {
    const size_t size = measureJson(frame);
    doc.clear();
    return didntFit(size, now);
  } else if (text) message.payload.assign(value.c_str(), value.size());
  else if (!base64Decode(value.c_str(), message.payload)) return;
  // The handlers get the memory back.
  doc.clear();
  auto range = topicHandlers_.equal_range(message.topic);
  // dh.* is the platform's own (v1 heartbeats and the like): only a handler for that exact topic sees it,
  // never "*" and never a failsafe, so it can't count as a command.
  if (message.topic.compare(0, 3, "dh.") == 0) {
    for (auto it = range.first; it != range.second; ++it) it->second(message);
    return;
  }
  // The failsafe sees input before the app's handlers, so `active()` is current inside them.
  const bool up = linkUp();
  for (auto& f : failsafes_) f.input(message.topic, message.from, message.hasSender, up, paused_.active, now);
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
  const Result sent = write(answer);
  if (sent != Result::TooLarge && sent != Result::InvalidRequest) return;
  // RPC-2: the caller hears that the answer can't be sent, instead of timing out.
  answer["payload"] = nullptr;
  answer["ok"] = false;
  answer["error"]["code"] = "rpc_error";
  answer["error"]["message"] = sent == Result::TooLarge ? "The answer is too large to send." : "The answer isn't UTF-8.";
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
  if (paused_.active) return Result::RoomPaused;
  return Result::Ok;
}

Result Core::sendPayload(const char* topic, const uint8_t* data, size_t length, bool text, const SendOptions& options) {
  Result ok = canSend(topic);
  if (ok != Result::Ok) return ok;
  if (length > kMaxPayload) return Result::TooLarge;
  if (!writer_) return Result::NotConnected;
  JsonDocument envelope;
  envelope["t"] = "data";
  envelope["topic"] = topic;
  if (!options.reliable) envelope["reliable"] = false;
  if (!options.to.empty()) {
    JsonArray to = envelope["to"].to<JsonArray>();
    for (auto& identity : options.to) to.add(identity);
  }
  // Base64 adds a third; JSON escapes can make text six times longer. A large text goes as whichever is shorter,
  // and text that isn't UTF-8 (a noisy serial line) as the bytes it is.
  const size_t b64 = (length + 2) / 3 * 4;
  size_t encoded = text ? escapedSize(data, length) : b64;
  if (text && ((encoded > kSmall && encoded > b64) || !isUtf8(data, length))) {
    text = false;
    encoded = b64;
  }
  // The payload is written straight into the frame, which is allocated once: a board sending 15 KiB has room for it once.
  const char* field = text ? ",\"text\":\"" : ",\"b64\":\"";
  const size_t size = measureJson(envelope) + std::strlen(field) + encoded + 1;
  if (size > kMaxDataFrame || (size > kSmall && !fits(size))) return Result::TooLarge;
  std::string frame;
  frame.reserve(size);
  serializeJson(envelope, frame);
  if (!isUtf8(frame)) return Result::InvalidRequest;
  frame.pop_back();  // the closing brace: the payload goes before it
  frame += field;
  if (text) appendEscaped(frame, data, length);
  else appendBase64(frame, data, length);
  frame += "\"}";
  return writer_(frame) ? Result::Ok : Result::NotConnected;
}

Result Core::Data::send(const char* topic, const char* text, const SendOptions& options) {
  if (!text) text = "";
  return core_.sendPayload(topic, reinterpret_cast<const uint8_t*>(text), std::strlen(text), true, options);
}

Result Core::Data::send(const char* topic, const std::string& text, const SendOptions& options) {
  return core_.sendPayload(topic, reinterpret_cast<const uint8_t*>(text.data()), text.size(), true, options);
}

Result Core::Data::send(const char* topic, const uint8_t* data, size_t length, const SendOptions& options) {
  return core_.sendPayload(topic, data, length, false, options);
}

Result Core::Data::send(const char* topic, const JsonDocument& doc, const SendOptions& options) {
  Result ok = core_.canSend(topic);
  if (ok != Result::Ok) return ok;
  const size_t size = measureJson(doc);
  if (size > kMaxPayload || (size > kSmall && !core_.fits(size))) return Result::TooLarge;
  std::string text;
  text.reserve(size);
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
  if (core_.paused_.active) return Result::RoomPaused;
  const uint32_t id = core_.nextCallId_++;
  JsonDocument frame;
  frame["t"] = "call";
  frame["id"] = id;
  frame["to"] = identity;
  frame["method"] = method;
  frame["payload"] = payload.as<JsonVariantConst>();
  frame["timeoutMs"] = timeoutMs;
  const Result sent = core_.write(frame);
  if (sent != Result::Ok) return sent;
  // The relay answers within timeoutMs; the grace covers a link that dies meanwhile.
  core_.calls_[id] = PendingCall{std::move(done), core_.now_ + timeoutMs + kCallGraceMs};
  return Result::Ok;
}

// -------------------------------------------------------------------- failsafe

Failsafe& Core::failsafe(const FailsafeOptions& options) {
  // Made before begin() it waits for the room like any other; made after end() it's closed.
  failsafes_.emplace_back(options, linkUp(), ended_, paused_.active, now_);
  return failsafes_.back();
}

}  // namespace droidhub
