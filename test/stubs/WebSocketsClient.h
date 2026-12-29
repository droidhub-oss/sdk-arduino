// The WebSockets library's client (links2004/WebSockets), with the network
// replaced by the test and these of its rules kept, since the library has to
// live with them:
//   - a frame over 15 KiB (WEBSOCKETS_MAX_DATA_SIZE) closes the socket before
//     the app sees anything (WebSockets.cpp, handleWebsocket);
//   - a message in several frames reaches the app frame by frame, as
//     WStype_FRAGMENT_TEXT_START, WStype_FRAGMENT and WStype_FRAGMENT_FIN;
//   - begin() forgets a socket that's still open, without freeing it.
#pragma once
#include <deque>
#include <functional>
#include <vector>

#include "Arduino.h"

typedef enum {
  WStype_ERROR,
  WStype_DISCONNECTED,
  WStype_CONNECTED,
  WStype_TEXT,
  WStype_BIN,
  WStype_FRAGMENT_TEXT_START,
  WStype_FRAGMENT_BIN_START,
  WStype_FRAGMENT,
  WStype_FRAGMENT_FIN,
  WStype_PING,
  WStype_PONG,
} WStype_t;

namespace fake {
struct Relay {
  struct Frame {
    bool continuation;
    std::string payload;
    bool fin;
  };
  bool open = false;
  /** Accept the connection and never answer the WebSocket handshake. */
  bool silent = false;
  int accepted = 0;
  int leaked = 0;
  std::deque<Frame> toClient;
  std::vector<std::string> fromClient;

  /** One message in frames of at most `size` bytes. */
  void send(const std::string& message, size_t size = SIZE_MAX) {
    for (size_t at = 0; at == 0 || at < message.size(); at += size) {
      std::string piece = message.substr(at, size);
      toClient.push_back({at > 0, piece, at + piece.size() >= message.size()});
      if (size == SIZE_MAX) break;
    }
  }
};
inline Relay relay;
}  // namespace fake

class WebSocketsClient {
 public:
  using Event = std::function<void(WStype_t, uint8_t*, size_t)>;

  void onEvent(Event event) { event_ = std::move(event); }
  void begin(const char*, uint16_t, const char*) {
    if (fake::relay.open) fake::relay.leaked++;
    fake::relay.open = false;
    begun_ = true;
  }
  void beginSslWithCA(const char* host, uint16_t port, const char* path, const char*) { begin(host, port, path); }
  void setReconnectInterval(unsigned long) {}
  void enableHeartbeat(uint32_t, uint32_t, uint8_t) {}
  bool sendTXT(const uint8_t* payload, size_t length) {
    if (!fake::relay.open) return false;
    fake::relay.fromClient.emplace_back(reinterpret_cast<const char*>(payload), length);
    return true;
  }
  void disconnect() {
    if (fake::relay.open) close();
  }
  void loop() {
    if (!begun_) return;
    if (!fake::relay.open) {
      fake::relay.open = true;
      fake::relay.accepted++;
      fake::relay.toClient.clear();
      if (!fake::relay.silent) event_(WStype_CONNECTED, nullptr, 0);
      return;
    }
    // One frame a pass, as the library reads them.
    if (fake::relay.toClient.empty()) return;
    fake::Relay::Frame frame = fake::relay.toClient.front();
    fake::relay.toClient.pop_front();
    if (frame.payload.size() > 15 * 1024) return close();
    WStype_t type = frame.continuation ? (frame.fin ? WStype_FRAGMENT_FIN : WStype_FRAGMENT)
                                       : (frame.fin ? WStype_TEXT : WStype_FRAGMENT_TEXT_START);
    event_(type, reinterpret_cast<uint8_t*>(&frame.payload[0]), frame.payload.size());
  }

 private:
  void close() {
    fake::relay.open = false;
    event_(WStype_DISCONNECTED, nullptr, 0);
  }
  Event event_;
  bool begun_ = false;
};
