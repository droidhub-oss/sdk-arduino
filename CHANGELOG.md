# Changelog

Every version of the library, newest first. A release tag `vX.Y.Z` needs a section here: its notes become the GitHub release.

## [Unreleased]

### Fixed

- A topic starting with `dh.` reaches only a handler for that exact topic: never `"*"` and never a failsafe, so a v1 heartbeat or a server message on a `dh.` topic can't count as a command.
- `superseded` (another device connected with this identity) ends the connection instead of retaking the identity 10 seconds later, which left two devices evicting each other forever. The app can call `connect()` again.
- A key is trimmed of surrounding whitespace, so one pasted with a trailing newline works.
- `connect()` returns `Result::InvalidKey` (`invalid_key`) for a key that isn't a DroidHub key, the same code as the JavaScript and Python SDKs, instead of `InvalidRequest`.
- A 402 from the API (`usage_limit_reached`, `spend_cap_reached`) waits 15 minutes before trying again, instead of backing off from one second: it changes when someone adds a card or raises the cap.
- An API request waits up to 60 seconds, instead of 8 to connect and 10 for the answer: a slow answer is no longer taken for no answer. `setHttpTimeout(ms)` changes it.
- An e-stop from the relay that the library can't read counts as active, with a reason saying to update the library. It used to count as clear.

### Added

- Every API request sends `DroidHub-SDK: arduino/<version>`, so the API knows which SDK called. The relay hello's `sdk` is the same (`arduino/<version>`, was `droidhub-arduino/<version>`).
- `setHttpTimeout(ms)`, and `HttpRequest.sdk` and `.timeoutMs` for a platform that does its own networking.

## [0.1.0] - 2026-12-29

First version.

- Join a DroidHub room from an ESP32 with the same keys and auth as the JavaScript SDK: an API key mints a connect grant, which the data relay carries over a WebSocket (no WebRTC on the chip).
- Receive commands on topics, send data, answer and make RPC calls.
- Follow the room's e-stop, and stop safely when commands stop (failsafe).
- Examples: Basic and Rover.

[0.1.0]: https://github.com/droidhub-oss/sdk-arduino/releases/tag/v0.1.0
