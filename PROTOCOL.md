# DroidHub data protocol

How everything in a room that isn't video or audio travels: messages on
topics, RPC, who's in the room, what each connection may do, and the pause.
Video and audio go over WebRTC, separately; a connection that needs neither
never opens it.

A client authenticates with the DroidHub API: its key as a Bearer token,
`POST /api/v2/rooms/:id/connect`, and back comes a **connect grant**. The
grant's `data` says where to connect and carries a token the API signed:

```json
{ "data": { "kind": "websocket", "url": "wss://relay.example/v1/connect?room=room_1", "token": "eyJ…" },
  "transport": { "kind": "livekit", "url": "wss://…", "token": "…" },
  "identity": "rover-1", "can": ["data.publish", "video.publish"], … }
```

`transport` is for media and is null when `can` has none. Open `data.url`
exactly as given: its query lets a load balancer keep a room together.

There are two hellos. **Version 2** is for SDKs. **Version 1** is for boards
(microcontrollers): the relay does their RPC for them and keeps its frames to
sizes a small WebSocket library can take. Everything else is shared.

## Framing

- A frame is a WebSocket **text** message holding one UTF-8 JSON object with a
  `t` (type). Ignore types and fields you don't know.
- A message carries at most 15 KiB (15,360 bytes), before any encoding.
- It travels as `text` (a UTF-8 string, used as is) or `b64` (base64), exactly
  one of the two. A receiver takes both to mean bytes: text can arrive as
  `b64`.
- A client's frame is at most 64 KiB. 15 KiB of base64 always fits. JSON
  escapes can make text longer than that, so **send text as `b64` when its
  JSON string would be longer than its base64**.
- Topics are 1 to 256 characters. `dh.` topics belong to the platform.

## Client → relay

### `hello`: first, within 10 s

```json
{"t":"hello","v":2,"sdk":"js/0.10.0","token":"eyJ…"}
{"t":"hello","v":2,"sdk":"js/0.10.0","ticket":"…"}
{"t":"hello","v":1,"sdk":"arduino/0.2.0","board":"esp32c6","rpc":["battery"],"token":"eyJ…"}
```

| field | |
|---|---|
| `v` | `2`, or `1` for a board |
| `sdk` | SDK name and version, up to 64 characters |
| `token` | the grant's `data.token`. It works once, until the grant expires |
| `ticket` | instead of a token: the last `ready`'s, to come back after a drop (below) |
| `board`, `rpc` | boards only: what it is, and the RPC methods it answers (up to 32) |

### `data`: send on a topic

```json
{"t":"data","topic":"telemetry","text":"{\"battery\":11.7}","reliable":false}
{"t":"data","topic":"blob","b64":"AAEC","to":["pilot"]}
```

`to` is a list of identities; everyone else in the room when left out.
`reliable` is true when left out: see [Delivery](#delivery). A message the
relay won't carry is answered with `refused`.

### `leave`: goodbye

```json
{"t":"leave"}
```

Ends the connection for good: its ticket stops working. Closing the socket
without it is a drop, and the client may come back.

## Relay → client

### `ready`: in the room

```json
{"t":"ready","room":"room_1","identity":"rover-1","can":["data.publish"],"paused":null,
 "participants":[{"identity":"pilot","name":"Pilot","can":["data.publish"],"video":null}],
 "ticket":"…"}
```

`participants` is everyone else. Every change after this point arrives as
`joined`, `left` or `updated`; nothing falls in between. `ticket` is for
[coming back](#coming-back).

### `data`: a message

```json
{"t":"data","topic":"drive","from":"pilot","text":"{\"l\":60,\"r\":60}"}
```

`from` is the sender's identity, set by the relay, or null when a server sent
it through the API. The sender doesn't get its own messages.

### The room

```json
{"t":"joined","participant":{"identity":"pilot","name":null,"can":["data.publish"],"video":null}}
{"t":"left","participant":{…}}
{"t":"updated","participant":{…}}
{"t":"can","can":["video.receive"]}
{"t":"paused","paused":{"at":"2026-12-29T10:00:00.000Z","reason":"Maintenance"}}
{"t":"paused","paused":null}
```

`can` is what this connection may do from now on. While the room is
**paused** nobody can send data; messages from the API are held back too. A
pause is in force on every copy of the relay before the API call that made it
returns.

### `link`: the room is out of reach

```json
{"t":"link","state":"reconnecting"}
{"t":"link","state":"connected"}
```

The socket is fine but the relay has lost touch with the rest of the room.
Treat it like a dropped connection: nothing arrives and nothing can be sent
until `connected`.

### `refused`: one message wasn't sent

```json
{"t":"refused","topic":"drive","code":"room_paused","message":"…"}
```

`invalid_request`, `payload_too_large`, `insufficient_capability`,
`room_paused`, `not_connected`, `rate_limited` (more than 1,000 messages or
4 MiB a second).

### `hb`: still here

```json
{"t":"hb"}
```

Version 2, whenever nothing else was sent for a few seconds. **A client that
hears nothing at all for 8 seconds should treat the link as dead.** The relay
finds dead clients with WebSocket pings; answer them.

### `error`: the connection is over

```json
{"t":"error","code":"grant_rejected","message":"…","retry":1}
```

The socket closes after it. `retry` is how many seconds to wait before trying
again.

| code | what to do |
|---|---|
| `shutting_down`, `unavailable`, `too_slow` | come back with the ticket |
| `grant_rejected` | get a new grant |
| `superseded` | the same identity connected again. Don't come back |
| `removed`, `revoked` | taken out by the API, or its key was revoked. Don't come back by itself |
| `room_closed` | the room was deleted. Don't come back by itself |
| `room_full`, `too_many_rooms`, `too_many_connections` | wait, then get a new grant |
| `bad_hello`, `unsupported_version` | a bug, or an SDK that's too old |

## Coming back

A dropped connection has 60 seconds to come back with its last `ticket`, as
the same identity with what it could do when it dropped. No new grant is
needed, and any copy of the relay takes it. Each ticket works once, and each
`ready` brings the next. To everyone else the connection left and joined
again.

Try straight away, then with growing, jittered waits. When a ticket is
refused (`grant_rejected`) the client needs a new grant.

## Delivery

Messages from one sender arrive in the order they were sent, once each.

- **Reliable** messages arrive unless the connection drops. A client that
  reads so slowly that 1 MiB waits for it is let go (`too_slow`).
- **Lossy** messages (`reliable: false`) are for what the next one replaces:
  stick positions, telemetry. While more than 16 KiB waits for a receiver, only
  the newest per sender and topic is kept, and sent when its link catches up.
  An SDK does the same with what it sends.

This is TCP: a lost packet holds up what's behind it until it's sent again.
A machine must stop by itself when commands stop arriving.

## RPC

**Version 2** does its own, as ordinary messages on `dh.rpc`, sent to one
identity:

```json
{"rpc":1,"kind":"req","id":"a1b2","method":"battery","from":"pilot","payload":null}
{"rpc":1,"kind":"res","id":"a1b2","ok":true,"payload":{"percent":87}}
{"rpc":1,"kind":"res","id":"a1b2","ok":false,"error":{"code":"busy","message":"Calibrating."}}
```

Take an answer only from the identity that was called.

**Version 1**, relay → board, then board → relay:

```json
{"t":"request","id":"…","method":"battery","from":"pilot","payload":null}
{"t":"answer","id":"…","ok":true,"payload":{"percent":87}}
```

Answer within 9 seconds. A board makes a call of its own with `call`, and
gets one `result`:

```json
{"t":"call","id":7,"to":"pilot","method":"ack","payload":{"seq":3},"timeoutMs":5000}
{"t":"result","id":7,"ok":true,"payload":{"seen":3}}
```

`{"t":"handle","method":"calibrate"}` adds a method after the hello. RPC never
reaches a board as `data`.

## Large messages to a board

The ESP32's WebSocket library hangs up on a single part over 15 KiB, before
the client sees it. Anything larger goes to a version 1 client as a fragmented
WebSocket message (RFC 6455, 5.4) in parts of 4 KiB. Put the parts together,
or ignore a message there's no memory for.

<!-- A copy of data-relay/PROTOCOL.md: keep the two in step. -->
