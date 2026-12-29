// A rover: drives two motors from "drive" commands ({"l":-100..100,"r":...}),
// stops when commands stop, the driver leaves, the room is e-stopped or the
// link drops, sends telemetry every second, and answers "battery".
//
// A driver sends commands at 10 to 20 Hz, lossy, repeating the last one:
//   conn.data.send("drive", JSON.stringify({ l: 60, r: 60 }), { reliable: false })
#include <DroidHub.h>

#define WIFI_SSID "your-network"
#define WIFI_PASSWORD "your-password"
#define STREAM_KEY "dh_sk_..."

// Two motors on LEDC PWM. Pins for a Seeed XIAO ESP32-C6; change for your board.
const int LEFT_PIN = 2;
const int RIGHT_PIN = 21;
const int BATTERY_PIN = 0;

DroidHub dh;
droidhub::Failsafe* failsafe = nullptr;

void drive(int left, int right) {
  // -100..100 → a duty cycle around the middle (an ESC or a motor driver's PWM input).
  ledcWrite(LEFT_PIN, map(constrain(left, -100, 100), -100, 100, 0, 255));
  ledcWrite(RIGHT_PIN, map(constrain(right, -100, 100), -100, 100, 0, 255));
}

float batteryVolts() { return analogReadMilliVolts(BATTERY_PIN) * 4 / 1000.0f; }

void setup() {
  Serial.begin(115200);
  ledcAttach(LEFT_PIN, 1000, 8);
  ledcAttach(RIGHT_PIN, 1000, 8);
  drive(0, 0);

  dh.setLog(Serial);
  dh.wifi(WIFI_SSID, WIFI_PASSWORD, "rover");

  // Stop after 500 ms without a command, and on every other reason to stop.
  droidhub::FailsafeOptions options;
  options.topics = {"drive"};
  options.timeoutMs = 500;
  failsafe = &dh.failsafe(options);
  failsafe->onStop([](droidhub::FailsafeReason reason) {
    drive(0, 0);
    Serial.printf("stopped: %s\n", droidhub::toString(reason));
  });
  failsafe->onResume([] { Serial.println("driving"); });

  dh.data.on("drive", [](const droidhub::Message& m) {
    if (!failsafe->active()) return;
    JsonDocument cmd;
    if (m.json(cmd)) return;  // not JSON: ignore it, never crash on a bad message
    drive(cmd["l"] | 0, cmd["r"] | 0);
  });

  dh.rpc.handle("battery", [](droidhub::RpcRequest& req) { req.reply()["volts"] = batteryVolts(); });

  dh.onEstop([](const droidhub::Estop& e) {
    if (e.active) Serial.printf("e-stop: %s\n", e.reason.c_str());
  });
  dh.onError([](const char* code, const char* message, uint32_t retry) {
    Serial.printf("refused (%s): %s, retrying in %u s\n", code, message, (unsigned)retry);
  });

  dh.begin(STREAM_KEY);
  dh.connect();
}

void loop() {
  dh.loop();

  static uint32_t lastTelemetry = 0;
  if (dh.connected() && millis() - lastTelemetry > 1000) {
    lastTelemetry = millis();
    JsonDocument tm;
    tm["volts"] = batteryVolts();
    tm["rssi"] = WiFi.RSSI();
    tm["driving"] = failsafe->active();
    droidhub::SendOptions lossy;
    lossy.reliable = false;
    dh.data.send("telemetry", tm, lossy);
  }
}
