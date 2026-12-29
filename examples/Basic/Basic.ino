// The smallest DroidHub client: joins a room, prints every message it
// receives, and answers a "ping" RPC.
//
// Your app's server mints it a stream key, as it would for any app:
//   dh.room(roomId).keys.create({ identity: "basic-1", can: ["data.publish"] })
#include <DroidHub.h>

#define WIFI_SSID "your-network"
#define WIFI_PASSWORD "your-password"
#define STREAM_KEY "dh_sk_..."

DroidHub dh;

void setup() {
  Serial.begin(115200);
  dh.setLog(Serial);
  dh.wifi(WIFI_SSID, WIFI_PASSWORD);

  dh.onState([](droidhub::State state) { Serial.printf("state: %s\n", droidhub::toString(state)); });
  dh.data.on("*", [](const droidhub::Message& m) {
    Serial.printf("%s from %s: %s\n", m.topic.c_str(), m.hasSender ? m.from.c_str() : "the server", m.text());
  });
  dh.rpc.handle("ping", [](droidhub::RpcRequest& req) { req.reply()["uptimeMs"] = millis(); });

  dh.begin(STREAM_KEY);  // like new DroidHub({ key })
  dh.connect();          // like dh.room(id).connect(): a stream key knows its room
}

void loop() { dh.loop(); }
