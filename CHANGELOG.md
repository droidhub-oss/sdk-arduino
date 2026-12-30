# Changelog

Every version of the library, newest first. A release tag `vX.Y.Z` needs a section here: its notes become the GitHub release.

## [Unreleased]

## [0.2.0] - Unreleased

Data in DroidHub rooms moved to its own WebSocket, for every SDK. **Boards on 0.1 can't join once the server moves**: they are refused with `sdk_outdated`.

### Changed

- The room's e-stop is now a pause. `paused()` replaces `estop()`, `onPaused` replaces `onEstop`, `PauseState` replaces `Estop`, `Result::RoomPaused` replaces `Estopped`, and `FailsafeReason::Paused` replaces `Estop`. It works over the network, so it isn't an emergency stop: that belongs on the machine.
- `setRelay()` and `DROIDHUB_RELAY` are gone. The API's grant says where to connect.
- A dropped connection comes back without asking the API, for up to a minute: no second HTTPS handshake, and the first try after 0.25 seconds instead of 1.
- `revoked` (the board's key was revoked) and `room_closed` (the room was deleted) end the connection, as `removed` and `superseded` do.
- Every message says who sent it. A newcomer's first ones used to arrive without a sender.
- The hello carries the grant's token alone, not the whole grant.
- `disconnect()` says goodbye, so the room knows it isn't a drop.
- A board whose library is too old (`sdk_outdated`) waits a minute between tries.

## [0.1.1] - 2026-12-29

Fixes. Sketches written for 0.1.0 compile and run without changes; two of them behave differently, below.

### Behaviour that changed

- `removed` ends the connection, as `superseded` does. In 0.1.0 a removed board came back 30 seconds later. To join again, call `connect()` from your `loop()` and then make your failsafes again, or restart the board.
- `req.reply()` returns the same answer each time. In 0.1.0 a second call threw the first one away.

### Fixed

- A message over about 15 KiB as JSON (15 KiB of text, or 11 KiB of bytes) disconnected every board it reached. A board now receives messages up to the platform's 15 KiB. One that doesn't fit in its free memory is skipped and reported to `onError` as `out_of_memory`, and the connection stays up.
- `data.send()` takes 15 KiB of any bytes or text. Bytes over 11.9 KiB, and text with many quotes, returned `NotConnected`; over the limit it's now `TooLarge`. Sending takes about a third of the memory it did.
- Text that isn't UTF-8, such as noise from a serial port, disconnected the board that sent it. It now arrives as the bytes it is.
- Bytes with zeros in them could arrive cut short.
- `rpc.call()` returns `Estopped` at once during an e-stop, and `TooLarge` for a payload over the limit. An answer too large to send reaches the caller as `rpc_error` instead of a timeout.
- `begin()` accepts a key with spaces or newlines around it.
- A room with over about 140 others kept the board out.
- A socket was left open, with its memory, each time the relay didn't answer or `connect()` was called while connected.

### Documentation

- `superseded` ends the connection; it isn't retried after 10 seconds.
- The library works with the Arduino-ESP32 core 3 or later, turns Wi-Fi power save off even when the sketch manages Wi-Fi, and needs another partition scheme on boards without Minimal SPIFFS, such as the XIAO ESP32-C6.

## [0.1.0] - 2026-12-29

First version.

- Join a DroidHub room from an ESP32 with the same keys and auth as the JavaScript SDK: an API key mints a connect grant, which the data relay carries over a WebSocket (no WebRTC on the chip). Keys are trimmed; one that isn't a DroidHub key is refused with `invalid_key`.
- Receive commands on topics, send data, answer and make RPC calls. Topics starting with `dh.` reach only a handler for that exact topic, never `"*"` or a failsafe.
- Follow the room's e-stop, and stop safely when commands stop (failsafe). An e-stop the library can't read counts as active.
- Reconnects by itself, waiting as long as each answer deserves: 15 minutes after a 402 (`usage_limit_reached`, `spend_cap_reached`). `superseded` (another device took this identity) ends the connection for good.
- API requests wait up to 60 seconds (`setHttpTimeout(ms)`) and name the SDK: `DroidHub-SDK: arduino/<version>`.
- Examples: Basic and Rover.

[0.1.1]: https://github.com/droidhub-oss/sdk-arduino/releases/tag/v0.1.1
[0.1.0]: https://github.com/droidhub-oss/sdk-arduino/releases/tag/v0.1.0
