// The library's core as a process, for end-to-end tests without a board: a
// test harness makes its HTTPS requests, owns its WebSocket, and pipes both
// through stdin/stdout.
//   client_host <key> <baseUrl> <relayUrl> [roomId] [identity]
//   stdin:  "R <status> <retryAfter> <body>" an HTTP answer · "O" socket opened ·
//           "C" socket closed · "T <ms>" tick · "F <json>" a frame · "A <cmd>" a local command
//   stdout: "H <json>" an HTTP request to make · "W <url>" open the socket ·
//           "S <json>" a frame to send · "L <text>" what the app saw
// It runs a small rover: failsafe on "drive", telemetry on request, RPC both ways.
#include <algorithm>
#include <cstdio>
#include <iostream>
#include <string>

#include "droidhub/Core.h"

using namespace droidhub;

static void say(const std::string& line) {
  std::cout << "L " << line << std::endl;
}

int main(int argc, char** argv) {
  if (argc < 4) {
    std::cerr << "usage: client_host <key> <baseUrl> <relayUrl> [roomId] [identity]\n";
    return 2;
  }
  Core dh;
  uint32_t now = 0;
  dh.configure(argv[1], argv[2], argv[3], "host");
  dh.setWriter([](const std::string& frame) {
    std::cout << "S " << frame << std::endl;
    return true;
  });

  FailsafeOptions options;
  options.topics = {"drive"};
  options.timeoutMs = 500;
  Failsafe& failsafe = dh.failsafe(options);
  failsafe.onStop([](FailsafeReason r) { say(std::string("stop ") + toString(r)); });
  failsafe.onResume([] { say("resume"); });

  dh.onState([&](State s) { say(std::string("state ") + toString(s) + " " + dh.identity()); });
  dh.data.on("drive", [&](const Message& m) {
    JsonDocument cmd;
    if (m.json(cmd)) return;
    say("drive " + std::string(m.from) + " l=" + std::to_string(cmd["l"] | 0) + " active=" + (failsafe.active() ? "1" : "0"));
  });
  ConnectOptions join;
  if (argc > 5) join.identity = argv[5];

  // A command from the room, or from the device itself ("A <cmd>" on stdin, like a sensor timer).
  auto run = [&](const std::string& c, const std::string& from) {
    if (c == "telemetry") {
      JsonDocument tm;
      tm["volts"] = 11.7;
      SendOptions lossy;
      lossy.reliable = false;
      say(std::string("send ") + toString(dh.data.send("telemetry", tm, lossy)));
    } else if (c == "bytes") {
      const uint8_t raw[] = {0, 1, 2, 255};
      say(std::string("send ") + toString(dh.data.send("raw", raw, sizeof(raw))));
    } else if (c == "big") {
      std::string all(15 * 1024, 0);
      for (size_t i = 0; i < all.size(); i++) all[i] = static_cast<char>(i);
      say(std::string("send ") + toString(dh.data.send("big", reinterpret_cast<const uint8_t*>(all.data()), all.size())));
    } else if (c == "connect") {
      say(std::string("connect ") + toString(dh.connect(argc > 4 ? argv[4] : "", join, now)));
    } else if (c == "call") {
      JsonDocument p;
      p["seq"] = 3;
      dh.rpc.call(from.c_str(), "ack", p, [](const RpcResult& r) {
        if (r.ok) say("result ok seq=" + std::to_string(r.payload["seq"] | -1));
        else say("result " + r.code);
      }, 3000);
    }
  };
  dh.data.on("cmd", [&](const Message& m) {
    std::string c = m.text();
    say("cmd " + c + " from " + (m.hasSender ? m.from : std::string("server")));
    run(c, m.from);
  });
  dh.data.on("big", [](const Message& m) {
    uint32_t sum = 0;
    for (size_t i = 0; i < m.length(); i++) sum = sum * 31 + m.data()[i];
    say("big " + std::to_string(m.length()) + " " + std::to_string(sum));
  });
  dh.rpc.handle("battery", [](RpcRequest& req) {
    req.reply()["volts"] = 11.7;
    say("battery asked by " + req.from());
  });
  dh.rpc.handle("fail", [](RpcRequest& req) { req.fail("busy", "Calibrating."); });
  dh.onEstop([](const Estop& e) { say(e.active ? "estop " + e.reason : std::string("estop cleared")); });
  dh.onCapabilities([](const std::vector<std::string>& can) {
    std::string s;
    for (auto& c : can) s += (s.empty() ? "" : ",") + c;
    say("can " + s);
  });
  dh.onParticipantJoined([](const Participant& p) { say("joined " + p.identity); });
  dh.onParticipantLeft([](const Participant& p) { say("left " + p.identity); });
  dh.onError([](const char* code, const char*, uint32_t retry) { say(std::string("error ") + code + " " + std::to_string(retry)); });

  Result joined = dh.connect(argc > 4 ? argv[4] : "", join, now);
  if (joined != Result::Ok) say(std::string("connect refused ") + toString(joined));

  // What the core wants done next: an HTTPS request, or the socket.
  auto pump = [&] {
    HttpRequest req;
    if (dh.takeHttpRequest(req)) {
      JsonDocument r;
      r["method"] = req.method;
      r["url"] = req.url;
      r["authorization"] = req.authorization;
      r["body"] = req.body;
      r["sdk"] = req.sdk;
      r["timeoutMs"] = req.timeoutMs;
      std::string line;
      serializeJson(r, line);
      std::cout << "H " << line << std::endl;
    }
    if (dh.takeSocketRequest()) std::cout << "W " << dh.relayUrl() << std::endl;
  };
  pump();
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.empty()) continue;
    if (line[0] == 'R') {
      // "R <status> <retryAfter> <body>"
      size_t a = line.find(' ', 2);
      size_t b = line.find(' ', a + 1);
      int status = std::stoi(line.substr(2, a - 2));
      uint32_t retryAfter = static_cast<uint32_t>(std::stoul(line.substr(a + 1, b - a - 1)));
      std::string body = b == std::string::npos ? std::string() : line.substr(b + 1);
      dh.httpResponse(status, body.data(), body.size(), retryAfter, now);
    } else if (line[0] == 'O') dh.opened(now);
    else if (line[0] == 'C') dh.closed(now);
    else if (line[0] == 'T') {
      now = static_cast<uint32_t>(std::stoul(line.substr(2)));
      dh.tick(now);
    } else if (line[0] == 'F') {
      // The relay sends more than 15 KiB in parts of 4 KiB, which is how a board gets them.
      const char* text = line.data() + 2;
      const size_t size = line.size() - 2;
      const size_t part = size > 15 * 1024 ? 4 * 1024 : size;
      if (part == size) dh.received(text, size, now);
      else for (size_t at = 0; at < size; at += part) dh.receivedPart(text + at, std::min(part, size - at), at == 0, at + part >= size, now);
    }
    else if (line[0] == 'A') run(line.substr(2), "");
    else if (line[0] == 'E') {
      dh.disconnect(now);
      break;
    }
    pump();
  }
  return 0;
}
