#pragma once
#include <functional>
#include <map>

#include "WiFi.h"

namespace fake {
struct Request {
  std::string method, url, body;
  std::map<std::string, std::string> headers;
};
/** The API, as the test wants it: fills in the body and returns the status. */
inline std::function<int(const Request&, std::string&)> api;
}  // namespace fake

class HTTPClient {
 public:
  void setConnectTimeout(int32_t) {}
  void setTimeout(uint16_t) {}
  bool begin(WiFiClient&, const char* url) {
    request_.url = url;
    return true;
  }
  void addHeader(const char* name, const char* value) { request_.headers[name] = value; }
  void collectHeaders(const char**, size_t) {}
  int sendRequest(const char* method, uint8_t* body, size_t size) {
    request_.method = method;
    request_.body.assign(reinterpret_cast<const char*>(body), size);
    return fake::api(request_, answer_);
  }
  String getString() { return answer_; }
  String header(const char*) { return ""; }
  void end() {}
  static String errorToString(int) { return "failed"; }

 private:
  fake::Request request_;
  std::string answer_;
};
