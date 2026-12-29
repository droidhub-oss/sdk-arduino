// Just enough Arduino to compile src/DroidHub.cpp on a computer and drive it
// from a test: a hand-turned clock, a network that does what the test says.
#pragma once

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifndef CONFIG_IDF_TARGET
#define CONFIG_IDF_TARGET "host"
#endif

namespace fake {
inline uint32_t now = 1000;
}

inline uint32_t millis() { return fake::now; }
inline void delay(uint32_t ms) { fake::now += ms; }
inline long random(long) { return 0; }

class String {
 public:
  String(const char* s = "") : s_(s ? s : "") {}
  String(const std::string& s) : s_(s) {}
  const char* c_str() const { return s_.c_str(); }
  size_t length() const { return s_.size(); }
  bool startsWith(const char* p) const { return s_.rfind(p, 0) == 0; }
  void remove(size_t from, size_t count) { s_.erase(from, count); }
  int indexOf(char c) const { return at(s_.find(c)); }
  int lastIndexOf(char c) const { return at(s_.rfind(c)); }
  String substring(size_t from) const { return s_.substr(from); }
  String substring(size_t from, size_t to) const { return s_.substr(from, to - from); }
  long toInt() const { return std::atol(s_.c_str()); }

 private:
  static int at(size_t i) { return i == std::string::npos ? -1 : static_cast<int>(i); }
  std::string s_;
};

class Print {
 public:
  std::string text;
  int printf(const char* format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    text += line;
    return n;
  }
};
