#include "DroidHub.h"

#if defined(ARDUINO) && defined(ESP32)

#include <HTTPClient.h>
#include <WiFiClientSecure.h>

#include "droidhub/Certs.h"

namespace {
/** How often to kick a Wi-Fi join that isn't coming back by itself. */
constexpr uint32_t kWifiRetryMs = 10000;
/** A socket that hasn't opened by now counts as failed. */
constexpr uint32_t kSocketOpenMs = 10000;

struct Url {
  bool tls = false;
  String host;
  uint16_t port = 0;
  String path;
};

/** Split "wss://host[:port]/path" (or ws://). */
bool parseUrl(const String& text, Url& out) {
  String url = text;
  if (url.startsWith("wss://")) {
    out.tls = true;
    url.remove(0, 6);
  } else if (url.startsWith("ws://")) {
    out.tls = false;
    url.remove(0, 5);
  } else {
    return false;
  }
  int slash = url.indexOf('/');
  String authority = slash < 0 ? url : url.substring(0, slash);
  out.path = slash < 0 ? String("/") : url.substring(slash);
  int colon = authority.lastIndexOf(':');
  if (colon > 0) {
    out.host = authority.substring(0, colon);
    out.port = static_cast<uint16_t>(authority.substring(colon + 1).toInt());
  } else {
    out.host = authority;
    out.port = out.tls ? 443 : 80;
  }
  return out.host.length() > 0;
}
}  // namespace

void DroidHub::wifi(const char* ssid, const char* password, const char* hostname) {
  manageWifi_ = true;
  ssid_ = ssid ? ssid : "";
  password_ = password ? password : "";
  hostname_ = hostname ? hostname : "";
  WiFi.mode(WIFI_STA);
  if (hostname_.length()) WiFi.setHostname(hostname_.c_str());
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid_.c_str(), password_.c_str());
  lastWifiTry_ = millis();
  logf("[droidhub] joining Wi-Fi %s\n", ssid_.c_str());
}

bool DroidHub::begin(const char* key, const char* baseUrl) {
  const std::string trimmed = droidhub::trimKey(key ? key : "");
  if (!droidhub::isKey(trimmed)) {
    logf("[droidhub] begin() takes an API key (dh_api_...) or a stream key (dh_sk_...)\n");
    return false;
  }
  configure(trimmed, baseUrl ? baseUrl : DROIDHUB_BASE_URL, relay_.c_str(), CONFIG_IDF_TARGET);
  // Arduino-ESP32's random() draws from the hardware RNG.
  setRandom([] { return static_cast<uint32_t>(random(0x7FFFFFFF)); });
  setWriter([this](const std::string& frame) {
    return socketOpen_ && ws_.sendTXT(reinterpret_cast<const uint8_t*>(frame.data()), frame.size());
  });
  ws_.onEvent([this](WStype_t type, uint8_t* payload, size_t length) { onSocket(type, payload, length); });
  return true;
}

droidhub::Result DroidHub::connect(const char* roomId, const droidhub::ConnectOptions& options) {
  // The relay may have been set after begin().
  setRelayUrl(relay_.c_str());
  droidhub::Result result = Core::connect(roomId ? roomId : "", options, millis());
  if (result != droidhub::Result::Ok) logf("[droidhub] connect() refused: %s\n", droidhub::toString(result));
  return result;
}

void DroidHub::disconnect() {
  closeSocket();
  Core::disconnect(millis());
}

/** Let go of the socket, open or half open. Whoever calls this has told the core, or is about to. */
void DroidHub::closeSocket() {
  closeReported_ = true;
  ws_.disconnect();
  closeReported_ = false;
  socketOpen_ = false;
}

void DroidHub::request(const droidhub::HttpRequest& req) {
  HTTPClient http;
  WiFiClientSecure secure;
  WiFiClient plain;
  // ERR-6. ESP32's HTTP client counts its timeout from the last data received,
  // not from the start, and waits 65.5 s at most (a 16-bit count): no limit
  // (0) means that.
  const uint32_t timeoutMs = req.timeoutMs == 0 || req.timeoutMs > 65535 ? 65535 : req.timeoutMs;
  http.setConnectTimeout(static_cast<int32_t>(timeoutMs));
  http.setTimeout(static_cast<uint16_t>(timeoutMs));
  bool begun;
  if (req.url.rfind("https://", 0) == 0) {
    secure.setCACert(caCert_ ? caCert_ : droidhub::kRootCAs);
    begun = http.begin(secure, req.url.c_str());
  } else {
    begun = http.begin(plain, req.url.c_str());
  }
  if (!begun) {
    httpResponse(0, "", 0, 0, millis());
    return;
  }
  http.addHeader("Authorization", req.authorization.c_str());
  http.addHeader("DroidHub-SDK", req.sdk.c_str());
  if (!req.body.empty()) http.addHeader("Content-Type", "application/json");
  const char* keep[] = {"Retry-After"};
  http.collectHeaders(keep, 1);
  // Blocks for the round trip (the link is down meanwhile, so the failsafe has already stopped).
  int status = http.sendRequest(req.method.c_str(), reinterpret_cast<uint8_t*>(const_cast<char*>(req.body.data())),
                                req.body.size());
  String body = status > 0 ? http.getString() : String();
  uint32_t retryAfter = static_cast<uint32_t>(http.header("Retry-After").toInt());
  http.end();
  if (status <= 0) logf("[droidhub] %s %s failed: %s\n", req.method.c_str(), req.url.c_str(), HTTPClient::errorToString(status).c_str());
  else if (status >= 300) logf("[droidhub] %s %s answered %d\n", req.method.c_str(), req.url.c_str(), status);
  httpResponse(status > 0 ? status : 0, body.c_str(), body.length(), retryAfter, millis());
}

void DroidHub::openSocket() {
  Url url;
  if (!parseUrl(String(relayUrl().c_str()), url)) {
    logf("[droidhub] the relay URL starts with wss:// or ws://\n");
    closed(millis());
    return;
  }
  logf("[droidhub] connecting %s://%s:%u%s\n", url.tls ? "wss" : "ws", url.host.c_str(), url.port, url.path.c_str());
  socketStartedAt_ = millis();
  // begin() forgets the client's last connection without freeing it.
  closeSocket();
  // begin() resets the client's retry timer, so it connects on the next ws_.loop().
  if (url.tls) {
    ws_.beginSslWithCA(url.host.c_str(), url.port, url.path.c_str(), caCert_ ? caCert_ : droidhub::kRootCAs);
  } else {
    ws_.begin(url.host.c_str(), url.port, url.path.c_str());
  }
  ws_.setReconnectInterval(5000);
  // Ping every 3 s; a pong later than 2 s is a miss, and two in a row drop the
  // socket. A pong queues behind everything the relay has written, so a late
  // one means a dead or backed-up link: reconnecting discards the backlog
  // instead of replaying stale commands. The timeout must stay under the
  // interval, or a miss is never counted.
  ws_.enableHeartbeat(3000, 2000, 2);
}

void DroidHub::onSocket(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      socketOpen_ = true;
      closeReported_ = false;
      logf("[droidhub] socket open\n");
      opened(millis());
      break;
    case WStype_DISCONNECTED:
      if (socketOpen_) logf("[droidhub] socket closed\n");
      socketOpen_ = false;
      // A Wi-Fi drop or disconnect() already reported this close.
      if (closeReported_) closeReported_ = false;
      else closed(millis());
      break;
    case WStype_TEXT:
      received(reinterpret_cast<const char*>(payload), length, millis());
      break;
    // The relay sends a message over 15 KiB in parts: the WebSocket library hangs up on a frame that large.
    case WStype_FRAGMENT_TEXT_START:
    case WStype_FRAGMENT:
    case WStype_FRAGMENT_FIN:
      receivedPart(reinterpret_cast<const char*>(payload), length, type == WStype_FRAGMENT_TEXT_START, type == WStype_FRAGMENT_FIN, millis());
      break;
    default:
      break;
  }
}

void DroidHub::watchWifi() {
  const bool up = WiFi.status() == WL_CONNECTED;
  if (up != wifiUp_) {
    wifiUp_ = up;
    if (up) {
      // Power save off: the lowest control latency. Set on every join.
      WiFi.setSleep(false);
      WiFi.setAutoReconnect(true);
      logf("[droidhub] Wi-Fi up, %s\n", WiFi.localIP().toString().c_str());
    } else {
      logf("[droidhub] Wi-Fi down\n");
      lastWifiTry_ = millis();
      // Stop now rather than when the socket notices, seconds later.
      if (socketOpen_) {
        closed(millis());
        closeSocket();
      }
    }
  }
  if (manageWifi_ && !up && millis() - lastWifiTry_ > kWifiRetryMs) {
    lastWifiTry_ = millis();
    // The driver refuses reconnect() while it still counts a join as in
    // progress, which after a failed join can last forever: restart the radio.
    if (!WiFi.reconnect()) {
      logf("[droidhub] Wi-Fi join stuck, restarting the radio\n");
      WiFi.mode(WIFI_OFF);
      delay(100);
      WiFi.mode(WIFI_STA);
      if (hostname_.length()) WiFi.setHostname(hostname_.c_str());
      WiFi.begin(ssid_.c_str(), password_.c_str());
    }
  }
}

void DroidHub::loop() {
  watchWifi();
  if (wifiUp_) {
    droidhub::HttpRequest req;
    if (takeHttpRequest(req)) request(req);
    if (takeSocketRequest()) openSocket();
    // Only while this grant's socket is wanted: the client never reconnects on its own with a used grant.
    if (wantsSocket()) {
      ws_.loop();
      if (!socketOpen_ && wantsSocket() && millis() - socketStartedAt_ > kSocketOpenMs) {
        logf("[droidhub] the relay didn't answer\n");
        closed(millis());
      }
      // The connection ended here first (removed, superseded, no answer): don't leave its socket open.
      if (!wantsSocket()) closeSocket();
    }
  }
  tick(millis());
}

#endif
