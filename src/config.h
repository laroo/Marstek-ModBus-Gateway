#pragma once

// Gateway firmware version, published in <root>/gateway/<esp-mac>/info.
// Bump on every release that gets flashed.
#ifndef GATEWAY_VERSION
#define GATEWAY_VERSION "1.1"
#endif

// Stringify helper macros
#define STRINGIFY(x) #x
#define TOSTRING(x) STRINGIFY(x)

// OTA credentials (passed as bare identifiers via -D flags, stringified here)
#ifndef OTA_USERNAME
#error Need to define OTA_USERNAME
#endif
#ifndef OTA_PASSWORD
#error Need to define OTA_PASSWORD
#endif
#define OTA_USERNAME_STR TOSTRING(OTA_USERNAME)
#define OTA_PASSWORD_STR TOSTRING(OTA_PASSWORD)

// MQTT broker
#ifndef MQTT_BROKER
#define MQTT_BROKER "test.mosquitto.org"
#endif
#ifndef MQTT_PORT
#define MQTT_PORT 1883
#endif


#ifndef MQTT_USERNAME
#define MQTT_USERNAME nullptr
#endif
#ifndef MQTT_PASSWORD
#define MQTT_PASSWORD nullptr
#endif

// MQTT root topic prefix; per-device subtopics are derived from it:
//   <root>/gateway/<esp-mac>/...  gateway heartbeat (uptime, availability, modbus)
//   <root>/<battery-mac>/...      battery telemetry + command subscription
#ifndef MQTT_ROOT_TOPIC
#define MQTT_ROOT_TOPIC "marstek"
#endif

// Command watchdog: an active charge/discharge setpoint must be renewed by
// a command within this window or the gateway stops the battery. This is
// the fail-safe for a lost network/broker/dispatcher. The dispatcher
// re-sends setpoints on its own refresh interval, which must stay well
// below this value. Note: manual web/serial charge also auto-stops.
#ifndef COMMAND_TIMEOUT_MS
#define COMMAND_TIMEOUT_MS 30000
#endif
