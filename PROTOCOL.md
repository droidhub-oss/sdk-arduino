# DroidHub data relay protocol (v1)

How a client that can't run WebRTC (a microcontroller, say) holds a room
connection for data: topics, RPC, the e-stop, capabilities and participants.
No media.

The client authenticates with DroidHub exactly as every SDK does: its key (an
API key or a stream key) as a Bearer token to API v2, then
`POST /api/v2/rooms/:id/connect` for a **connect grant**, the same grant
`dh.room(id).grant()` returns in the JavaScript SDK. It opens a WebSocket to
the relay and hands over the grant. The relay joins the room with it through
the SDK's own transport and carries the connection both ways.

```
client ──HTTPS, Bearer key──▶ DroidHub API ── grant ──▶ client
client ◀──WebSocket (JSON), grant──▶ relay ◀──WebRTC, grant's token──▶ room
```

The relay holds no keys and keeps no state of its own. The media server
checks the grant's token; the grant decides the identity and what the
connection may do; the platform's limits, e-stop, revocation and removal apply
as they do to any connection. Whatever an app means by its connections
(registering hardware, telemetry, who may drive) stays in that app.

Endpoint: `wss://<relay>/v1/connect` (plain `ws://` for local development).

## Framing

- Every frame is a WebSocket **TEXT** message holding one UTF-8 JSON object
  with a `t` (type) field. Unknown `t` values and unknown fields are ignored
  on both sides. A message that isn't UTF-8 closes the socket (RFC 6455).
- A data payload is at most 15 KiB (15,360 bytes) before any encoding.
- A data payload travels as `text` (a UTF-8 string, used as is) or `b64`
  (base64 of the bytes). Exactly one of the two. Text can arrive as `b64`: a
  large one goes that way when its JSON escapes would make it longer.
- A client's frame is at most 32 KiB, which fits 15 KiB in base64 with its
  topic and recipients.
- The relay sends anything over 15 KiB as a **fragmented** WebSocket message
  (RFC 6455, 5.4) in parts of 4 KiB, and everything else in one part. The
  ESP32's WebSocket library closes the socket on a single part over 15 KiB,
  before the client sees it. A client puts the parts together, or ignores a
  message it has no memory for. 15 KiB of data arrives as 15 to 21 KiB of
  JSON; a `ready` or an RPC payload can be longer.

## Client → relay

### `hello`: the first frame, within 10 s of the socket opening

```json
{"t":"hello","v":1,"sdk":"arduino/0.1.1","board":"esp32c6","rpc":["battery"],"grant":{…}}
```

| field | |
|---|---|
| `v` | protocol version, `1` |
| `sdk` | SDK name and version, ≤ 64 characters |
| `board` | optional, ≤ 32 characters |
| `rpc` | optional: the RPC methods the client answers (≤ 32 names) |
| `grant` | the connect grant, as the API returned it |

The relay carries grants for its own media servers only, and data only: the
grant's `can` must be `["data.publish"]` (connect with `can: ["data.publish"]`).
A grant is good for joining until its `expiresAt`; get a new one for every
connection.

### `data`: send on a topic

```json
{"t":"data","topic":"telemetry","text":"{\"battery\":11.7}","reliable":false}
{"t":"data","topic":"blob","b64":"AAEC","to":["pilot"]}
```

`reliable` defaults to `true`; `to` (identities) defaults to everyone. It
needs `data.publish` and fails while the room is e-stopped; a refused message
gets a `refused` frame.

### `handle`: answer another RPC method, after the hello

```json
{"t":"handle","method":"calibrate"}
```

### `answer`: the client's answer to a `request`

```json
{"t":"answer","id":"…","ok":true,"payload":{"percent":87}}
{"t":"answer","id":"…","ok":false,"error":{"code":"busy","message":"Calibrating."}}
```

### `call`: call an RPC method on another connection

```json
{"t":"call","id":7,"to":"pilot","method":"ack","payload":{"seq":3},"timeoutMs":5000}
```

`id` is the client's own number or string; the `result` carries it back.
`timeoutMs` defaults to 10000.

## Relay → client

### `ready`: the connection is in the room

```json
{"t":"ready","room":"room_1","identity":"rover-1","can":["data.publish"],"estop":null,
 "participants":[{"identity":"pilot","name":"Pilot","can":["data.publish"],"video":null}]}
```

`identity` is the grant token's. The link is up while the socket is open, it
has had `ready`, and the last `link` said `connected`.

### `data`: a message on a topic

```json
{"t":"data","topic":"drive","from":"pilot","text":"{\"l\":60,\"r\":60}"}
```

`from` is the sender's identity, or `null` when a server sent it through the
API (or a newcomer sent it before the room announced it). RPC traffic never
arrives as `data`.

### `request`: someone calls one of the client's methods

```json
{"t":"request","id":"a1b2…","method":"battery","from":"pilot","payload":null}
```

Answer with `answer` and the same `id` within 9 s, or the caller gets
`rpc_timeout`. A method the client didn't list never reaches it: the caller
gets `rpc_unknown_method`.

### `result`: the outcome of the client's `call`

```json
{"t":"result","id":7,"ok":true,"payload":{"ok":true}}
{"t":"result","id":7,"ok":false,"error":{"code":"rpc_timeout","message":"…"}}
```

### `refused`: a `data` frame the room didn't take

```json
{"t":"refused","topic":"telemetry","code":"estopped","message":"The room is e-stopped: nobody can send data until it's cleared."}
```

### Room events

```json
{"t":"estop","estop":{"at":"2026-12-28T12:00:00Z","reason":"Operator pressed stop"}}
{"t":"estop","estop":null}
{"t":"can","can":["video.receive"]}
{"t":"joined","participant":{"identity":"pilot","name":null,"can":["data.publish"],"video":null}}
{"t":"left","participant":{…}}
{"t":"updated","participant":{…}}
{"t":"link","state":"reconnecting"}
{"t":"link","state":"connected"}
```

`link` is the relay's own connection to the room: a client must treat
`reconnecting` like its socket dropping (for a moving machine: stop).

### `error`: then the relay closes the socket

```json
{"t":"error","code":"grant_rejected","message":"…","retry":1}
```

| code | `retry` (s) | |
|---|---|---|
| `bad_hello` | 60 | the first frame wasn't a valid hello, or came too late |
| `unsupported_transport` | 60 | not a LiveKit grant for this relay's media servers |
| `data_only` | 60 | the grant allows media: connect with `can: ["data.publish"]` |
| `grant_rejected` | 1 | the media server refused the grant: get a new one |
| `superseded` | 10 | the same identity connected to the room again from elsewhere: **don't rejoin** |
| `removed` | 30 | the connection was removed from the room, or the room was deleted: **don't rejoin** |
| `unavailable` | 10 | the relay couldn't reach the room |
| `shutting_down` | 5 | the relay is restarting |

`superseded` and `removed` end the connection: a client reports them to its
app and doesn't come back by itself, whatever `retry` says (two clients with
one identity would evict each other forever, and a removal would undo itself).
`retry` is there for version 0.1.0 of the Arduino library, which rejoins 30 s
after `removed`.

Refusals from the API itself (an invalid key, a full room) come back on the
`connect` request, before the relay is involved, with the API's usual error
codes.

Without an `error`, reconnect (with a new grant) after 1 s, doubling to 60 s
(±20 % jitter) on every drop without a `ready` in between; back to 1 s after a
`ready`.

## Liveness

Both sides ping. The relay sends a WebSocket ping every 5 s and closes a
socket that misses two pongs. The Arduino library pings every 3 s and treats
two late pongs (2 s each) as a dead link. A half-dead link (a phone hotspot
switching upstream) is noticed within about 7 s.

The relay never queues more than 16 KiB for a client: while a slow link holds
that much, newer data to it is dropped rather than delivered late. Events, RPC
and errors are never dropped.

<!-- A copy of data-relay/PROTOCOL.md: keep the two in step. -->
