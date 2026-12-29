# DroidHub for microcontrollers

Join a DroidHub room from an ESP32 for control: receive commands on topics,
send data, answer and make RPC calls, follow the room's e-stop, and stop
safely when commands stop. It's the same SDK as `@droidhub/sdk` in the
places that matter: it takes the same keys (an API key or a stream key),
authenticates the same way (the key as a Bearer token to API v2), joins rooms
with the same `connect()`, and to everyone else in the room it's an ordinary
connection, so a browser, a Python app or your server talks to it with the
same data and RPC calls they use with anything else.

There's no WebRTC on the chip. After it authenticates and gets a connect
grant from the API (the same grant `dh.room(id).grant()` returns in
JavaScript), the connection travels over a WebSocket to the DroidHub data
relay, which holds it in the room ([protocol](PROTOCOL.md)). No video or
audio: this library is for control.

DroidHub has no notion of devices. Registering your hardware, its telemetry
and who may reach it belong to your app: your server mints each board a key
(usually a stream key for one room and one identity), and the board connects
with it like any other client.

C++17 for the Arduino framework (Arduino-ESP32 core 3 or later), with PlatformIO or the
Arduino IDE. Builds for the ESP32-C6, ESP32-C3, ESP32-S3 and classic ESP32.

## Install

PlatformIO, in `platformio.ini`:

```ini
[env:xiao_c6]
; Arduino core 3 or later (needed for the C6, fine for every other ESP32)
platform = https://github.com/pioarduino/platform-espressif32/releases/download/stable/platform-espressif32.zip
board = seeed_xiao_esp32c6
framework = arduino
; Until it's in the PlatformIO registry: the git URL, or symlink://../sdk-arduino
lib_deps = https://github.com/droidhub-oss/sdk-arduino.git
; A sketch takes 1.1 to 1.3 MB: give the app 1.9 MB and keep OTA updates.
board_build.partitions = min_spiffs.csv
build_unflags = -std=gnu++11
build_flags = -std=gnu++17
```

Arduino IDE: install ArduinoJson and WebSockets (Markus Sattler) from the
library manager, add this library as a ZIP, and pick **Tools → Partition
Scheme → Minimal SPIFFS (1.9MB APP with OTA)**. On a board that doesn't list
it, such as the XIAO_ESP32C6, pick **No OTA (2MB APP/2MB SPIFFS)**.

## A connection in a minute

Your app's server mints the board a stream key for its room, with a fixed
identity and `data.publish`:

```ts
const { streamKey } = await dh.room(roomId).keys.create({ identity: "rover-1", can: ["data.publish"] });
```

The board:

```cpp
#include <DroidHub.h>

DroidHub dh;
droidhub::Failsafe* failsafe;

void setup() {
  Serial.begin(115200);
  dh.setLog(Serial);
  dh.wifi("my-network", "password");

  droidhub::FailsafeOptions options;
  options.topics = {"drive"};
  options.timeoutMs = 500;
  failsafe = &dh.failsafe(options);
  failsafe->onStop([](droidhub::FailsafeReason reason) { motors.stop(); });

  dh.data.on("drive", [](const droidhub::Message& m) {
    if (!failsafe->active()) return;
    JsonDocument cmd;
    if (m.json(cmd)) return;            // not JSON: ignore it
    motors.set(cmd["l"] | 0, cmd["r"] | 0);
  });

  dh.rpc.handle("battery", [](droidhub::RpcRequest& req) { req.reply()["volts"] = readVolts(); });

  dh.begin("dh_sk_...");                // like new DroidHub({ key })
  dh.connect();                         // like dh.room(id).connect(); a stream key knows its room
}

void loop() {
  dh.loop();                            // call it every loop, without long delays
}
```

From a browser or any other app in the room:

```ts
setInterval(() => conn.data.send("drive", JSON.stringify({ l: 60, r: 60 }), { reliable: false }), 50);
const { volts } = await conn.rpc.call("rover-1", "battery");
```

[`examples/`](examples) has `Basic` (print everything, answer `ping`) and
`Rover` (two motors, a failsafe, telemetry, RPC).

## How it connects

1. `connect()` asks the API for a connect grant, with the key as a Bearer
   token: `POST /api/v2/rooms/:id/connect` with `can: ["data.publish"]`
   (first `GET /api/v2/key` when a stream key connects without a room id).
   Refusals come straight from the API: an invalid key, a full room.
2. It opens a WebSocket to the relay and hands over the grant. The key never
   leaves the board except to the API.
3. The relay joins the room with the grant's token. Every reconnect starts
   again at step 1 with a new grant: a grant is good for one join, within 15
   minutes.

It keeps trying until it's in the room, and rejoins after every drop. Two
things end the connection for good, with state `Disconnected`: another
connection taking its identity (`superseded`), and someone removing it from the
room (`removed`). To join again, call `connect()` from your `loop()`, not from a
handler, or restart the board.

## Stop when commands stop

`dh.failsafe(options)` works like the JavaScript SDK's `conn.failsafe()`. It
stops once per stop, for the first of:

| Reason | When |
|---|---|
| `Timeout` | no input on `topics` for `timeoutMs` (default 500 ms; 0 turns the timer off) |
| `SenderLeft` | the connection sending the input left the room |
| `Estop` | the room was e-stopped |
| `Reconnecting` | the socket dropped, Wi-Fi dropped, or the relay lost the room |
| `Disconnected` | the connection ended: `disconnect()`, `superseded` or `removed` |

A failsafe made before the board is in the room starts stopped and fires
`onStop` on the next loop, so motors start safe at boot. Input that arrives
with the link up and no e-stop makes it active again and fires `onResume`;
reconnecting or clearing the e-stop alone doesn't. Messages still reach your
handlers while it's stopped: check `failsafe->active()`. Drivers keep a
machine moving by sending at least every `timeoutMs`, repeating the last
command when nothing changed.

A failsafe closes when the connection ends, and no longer stops anything. If
you `connect()` again, make a new one with its handlers **after** that call:
one made before it is closed too.

The link is watched hard: the library pings the relay every 3 s and drops
the socket after two late pongs, so a half-dead link (a phone hotspot
switching upstream) stops it within about 7 s, and a Wi-Fi drop stops it at
once.

## Reference

### `DroidHub`

| | |
|---|---|
| `wifi(ssid, password, hostname?)` | Optional: join and keep a Wi-Fi network, with a radio restart when a join gets stuck. Skip it if your sketch manages Wi-Fi. Either way, the library turns Wi-Fi power save off each time Wi-Fi comes up, for the lowest latency, and stops failsafes the moment it drops. |
| `begin(key, baseUrl?)` | The key, like `new DroidHub({ key, baseUrl })`: an API key or a stream key. Spaces and newlines around it are ignored. Returns false for one that isn't a DroidHub key. `baseUrl` defaults to `https://platform.droidhub.cloud`. Nothing connects yet. |
| `connect(roomId?, options?)` | Join a room, like `dh.room(roomId).connect(options)`. A stream key joins its own room when `roomId` is null (found with `GET /api/v2/key`, like `dh.whoami()`). An API key names the room and `options.identity`. Returns `InvalidKey` for a key that isn't a DroidHub key and `InvalidRequest` for a missing room or identity, before any request. Reconnects by itself, with a new grant each time, until `disconnect()`, `superseded` or `removed`. |
| `disconnect()` | Leave for good: state `Disconnected`, failsafes stop and close. |
| `loop()` | Run Wi-Fi, the API calls, the socket, timers and handlers. |
| `setRelay(url)` | Where the connection travels: the hosted relay by default, or your own (`"ws://192.168.1.20:8787/v1/connect"`). |
| `setCACert(pem)` | The CAs for HTTPS and `wss://`. Default: ISRG Root X1 and X2 (Let's Encrypt's two roots; the production API chains to X2). |
| `setHttpTimeout(ms)` | How long an API request may wait: to connect, then for each part of the answer. Default 60000. The ESP32's HTTP client waits 65.5 s at most, which is what 0 (no limit) means. `loop()` waits with it. Every request sends `DroidHub-SDK: arduino/<version>`. |
| `setLog(Serial)` | Log connecting, errors and drops. |
| `state()`, `connected()` | `Disconnected`, `Connecting`, `Connected` or `Reconnecting`. |
| `roomId()`, `identity()` | Once connected. |
| `can()`, `can("data.publish")` | What this connection may do now; follows the server's `participants.update`. |
| `estop()` | `.active`, `.at`, `.reason`. An e-stop the library can't read counts as active, with a reason saying to update it. A room already e-stopped when you join calls `onEstop` once. |
| `participants()` | Everyone else in the room: `identity`, `name`, `can`, `video`. |

### Data

```cpp
droidhub::Result r = dh.data.send("telemetry", "{\"volts\":11.7}");   // text
dh.data.send("telemetry", doc);                                       // a JsonDocument
dh.data.send("blob", bytes, length);                                  // bytes
droidhub::SendOptions lossy; lossy.reliable = false; lossy.to = {"pilot"};
dh.data.send("telemetry", doc, lossy);

dh.data.on("drive", [](const droidhub::Message& m) { /* m.topic, m.from, m.hasSender, m.text(), m.data(), m.length(), m.json(doc) */ });
dh.data.on("*", ...);                                                 // every topic
```

`send()` returns `Ok`, `NotConnected`, `InsufficientCapability` (no
`data.publish`), `Estopped`, `InvalidRequest` (a bad topic; `dh.` is
reserved) or `TooLarge`; `droidhub::toString(r)` names it. A message the room
refuses after it left the board reaches `onError` with retry 0. `m.hasSender`
is false for messages a server sent with `room.data.send`.

A message is at most 15 KiB (15,360 bytes), text or bytes, in both directions.
A large one needs free memory while it's on its way, most of it in one or two
blocks: about 30 KB to send 15 KiB, and about 50 KB to receive it. When the
board doesn't have that, `send()` returns `TooLarge`, and a message that
arrives is skipped: `onError` gets `out_of_memory` with retry 0 and the
connection stays up. Joining takes memory for everyone in the room as well:
about 120 KB with 250 others.

### RPC

```cpp
dh.rpc.handle("battery", [](droidhub::RpcRequest& req) {
  req.reply()["volts"] = 11.7;          // or req.fail("busy", "Calibrating.");
  req.reply()["amps"] = 0.4;            // the same answer: fields add up
});

JsonDocument payload; payload["seq"] = 3;
dh.rpc.call("pilot", "ack", payload, [](const droidhub::RpcResult& r) {
  if (r.ok) Serial.println(r.payload["seq"].as<int>());
  else Serial.println(r.code.c_str());  // rpc_timeout, rpc_unknown_method, not_connected, or theirs
}, 5000);
```

Handlers answer before they return. `call()` returns a `Result` like `send()`,
`Estopped` during an e-stop included, and `done` runs only when it's `Ok`.
Calls work with every DroidHub SDK: the relay uses the same RPC as the
JavaScript and Python SDKs. A call or an answer is at most about 15 KiB of
JSON; a handler's larger answer reaches the caller as `rpc_error`.

### Events

```cpp
dh.onState([](droidhub::State s) { ... });
dh.onEstop([](const droidhub::Estop& e) { ... });
dh.onCapabilities([](const std::vector<std::string>& can) { ... });
dh.onParticipantJoined / onParticipantLeft / onParticipantUpdated([](const droidhub::Participant& p) { ... });
dh.onError([](const char* code, const char* message, uint32_t retrySeconds) { ... });
```

`onError` gets the API's own error codes when it refuses `connect` (`unauthorized`
for a revoked or wrong key and `identity_fixed`, wait 60 s; `room_full` or
`too_many_connections`, 30 s; `rate_limited`, its Retry-After), and the
relay's when it ends a connection (`grant_rejected`, 1 s, with a new grant;
`unavailable`, 10 s; `shutting_down`, 5 s). No answer at all backs off from 1 s
to 60 s. `network_error` means no answer.

With `retrySeconds` 0 there's no next try. `superseded` and `removed` ended the
connection. Any other code is about one message: the room refused it, or it
didn't fit in memory (`out_of_memory`). A room too crowded for the board's
memory is `out_of_memory` with 60 s.

Everything runs inside `loop()`: handlers never run on another task or in an
interrupt.

## Development

```sh
pio test                    # the core, the failsafe and the Arduino class, on this computer
tools/build-examples.sh     # every example on the C6, classic ESP32, S3 and C3
```

`src/droidhub/` (`Core`, `Failsafe`) is portable C++ with no Arduino in it:
HTTP requests and frames out, answers and frames in, a clock you pass.
`src/DroidHub.cpp` adds HTTPS, the WebSocket and Wi-Fi for Arduino; its tests
run it against stand-ins for the Arduino core (`test/stubs`). Another
platform (ESP-IDF, Zephyr) needs only its own version of that file.
`test/host/client_host.cpp` runs the core as a process for the relay's
end-to-end test.

## License

MIT

## Releases

Versions follow semver; `CHANGELOG.md` says what changed in each. To release, set the same version in `library.properties` and `library.json`, add its `## [X.Y.Z]` section to the changelog, and push the tag `vX.Y.Z`. The release workflow checks they agree, runs the tests, publishes to the PlatformIO registry (with a `PLATFORMIO_AUTH_TOKEN` secret) and creates the GitHub release. The Arduino Library Manager picks up new tags by itself once the repository is registered in [arduino/library-registry](https://github.com/arduino/library-registry).
