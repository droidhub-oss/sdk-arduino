# Changelog

Every version of the library, newest first. A release tag `vX.Y.Z` needs a section here: its notes become the GitHub release.

## [0.1.0] - 2026-12-29

First version.

- Join a DroidHub room from an ESP32 with the same keys and auth as the JavaScript SDK: an API key mints a connect grant, which the data relay carries over a WebSocket (no WebRTC on the chip).
- Receive commands on topics, send data, answer and make RPC calls.
- Follow the room's e-stop, and stop safely when commands stop (failsafe).
- Examples: Basic and Rover.

[0.1.0]: https://github.com/droidhub-oss/sdk-arduino/releases/tag/v0.1.0
