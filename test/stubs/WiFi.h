#pragma once
#include "Arduino.h"

enum { WL_CONNECTED = 3, WL_DISCONNECTED = 6 };
enum { WIFI_OFF = 0, WIFI_STA = 1 };

class WiFiClient {};

struct FakeAddress {
  String toString() const { return "192.0.2.1"; }
};

class FakeWiFi {
 public:
  int state = WL_CONNECTED;
  int status() const { return state; }
  void mode(int) {}
  void setHostname(const char*) {}
  void setAutoReconnect(bool) {}
  void setSleep(bool) {}
  void begin(const char*, const char*) {}
  bool reconnect() { return true; }
  int RSSI() const { return -50; }
  FakeAddress localIP() const { return {}; }
};
inline FakeWiFi WiFi;
