// DroidHub for microcontrollers: join a DroidHub room from an ESP32 for
// control. Receive commands on topics, send data, answer and make RPC calls,
// follow the e-stop, and stop safely when commands stop.
//
//   #include <DroidHub.h>
//   DroidHub dh;
//
//   void setup() {
//     dh.wifi("my-network", "password");
//     dh.data.on("drive", [](const droidhub::Message& m) { ... });
//     dh.begin("dh_sk_...");     // like new DroidHub({ key })
//     dh.connect();              // like dh.room(id).connect(); a stream key knows its room
//   }
//   void loop() { dh.loop(); }
//
// It authenticates the way every DroidHub SDK does, with an API key or a
// stream key. There's no WebRTC on the chip: the connection travels over a
// WebSocket to the DroidHub data relay, which holds it in the room.
#pragma once

#include "droidhub/Core.h"
#include "droidhub/Failsafe.h"
#include "droidhub/Types.h"

#if defined(ARDUINO) && defined(ESP32)

#include <Arduino.h>
#include <WebSocketsClient.h>
#include <WiFi.h>

#ifndef DROIDHUB_BASE_URL
/** The DroidHub API, as in the other SDKs. */
#define DROIDHUB_BASE_URL "https://platform.droidhub.cloud"
#endif

#ifndef DROIDHUB_RELAY
/** The data relay that carries the connection. */
#define DROIDHUB_RELAY "wss://relay.droidhub.cloud/v1/connect"
#endif

class DroidHub : public droidhub::Core {
 public:
  DroidHub() = default;

  /**
   * Optional: let the library join and keep a Wi-Fi network, with a radio
   * restart when a join gets stuck. Skip it if your sketch manages Wi-Fi
   * itself. Either way the library turns Wi-Fi power save off, for low
   * latency, and stops failsafes the moment the network drops.
   */
  void wifi(const char* ssid, const char* password, const char* hostname = nullptr);

  /**
   * The key, like `new DroidHub({ key, baseUrl })`: an API key (dh_api_…) or
   * a stream key (dh_sk_…), and the API it belongs to. Nothing connects yet.
   */
  bool begin(const char* key, const char* baseUrl = DROIDHUB_BASE_URL);

  /**
   * Join a room, like `dh.room(roomId).connect(options)`. A stream key joins
   * its own room when roomId is null; an API key names the room and an
   * identity. Connects in the background and reconnects by itself, with a new
   * grant each time, until disconnect(), or until the connection is removed
   * from the room or another one takes its identity. Call loop() often.
   */
  droidhub::Result connect(const char* roomId = nullptr, const droidhub::ConnectOptions& options = droidhub::ConnectOptions());

  /** Leave for good: state Disconnected, failsafes stop and close. */
  void disconnect();

  /** Run the library: Wi-Fi, the API calls, the socket, timers and handlers. Call it every loop(), without long delays. */
  void loop();

  /** Where the connection travels: the hosted relay, or your own ("ws://192.168.1.20:8787/v1/connect"). Before connect(). */
  void setRelay(const char* url) { relay_ = url ? url : DROIDHUB_RELAY; }

  /** The CAs for HTTPS and wss://, in PEM. Default: ISRG Root X1 and X2 (Let's Encrypt). */
  void setCACert(const char* pem) { caCert_ = pem; }

  /** Log what the library does (connecting, errors) to a Print, such as Serial. */
  void setLog(Print& out) { log_ = &out; }

 private:
  void request(const droidhub::HttpRequest& req);
  void openSocket();
  void closeSocket();
  void onSocket(WStype_t type, uint8_t* payload, size_t length);
  void watchWifi();
  template <typename... Args>
  void logf(const char* format, Args... args) {
    if (log_) log_->printf(format, args...);
  }

  WebSocketsClient ws_;
  bool socketOpen_ = false;
  bool closeReported_ = false;
  uint32_t socketStartedAt_ = 0;
  String relay_ = DROIDHUB_RELAY;
  const char* caCert_ = nullptr;
  Print* log_ = nullptr;

  bool manageWifi_ = false;
  String ssid_;
  String password_;
  String hostname_;
  bool wifiUp_ = false;
  uint32_t lastWifiTry_ = 0;
};

#endif
