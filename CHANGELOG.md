# Changelog

Every version of the library, newest first. A release tag `vX.Y.Z` needs a section here: its notes become the GitHub release.

## [Unreleased]

## [0.1.0] - 2026-12-29

First version.

- Join a DroidHub room from an ESP32 with the same keys and auth as the JavaScript SDK: an API key mints a connect grant, which the data relay carries over a WebSocket (no WebRTC on the chip). Keys are trimmed; one that isn't a DroidHub key is refused with `invalid_key`.
- Receive commands on topics, send data, answer and make RPC calls. Topics starting with `dh.` reach only a handler for that exact topic, never `"*"` or a failsafe.
- Follow the room's e-stop, and stop safely when commands stop (failsafe). An e-stop the library can't read counts as active.
- Reconnects by itself, waiting as long as each answer deserves: 15 minutes after a 402 (`usage_limit_reached`, `spend_cap_reached`). `superseded` (another device took this identity) ends the connection for good.
- API requests wait up to 60 seconds (`setHttpTimeout(ms)`) and name the SDK: `DroidHub-SDK: arduino/<version>`.
- Examples: Basic and Rover.

[0.1.0]: https://github.com/droidhub-oss/sdk-arduino/releases/tag/v0.1.0
