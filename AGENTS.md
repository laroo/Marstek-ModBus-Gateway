# AGENTS.md

## Project Overview

ESP32-ETH01 (WT32-ETH01) PlatformIO project: a gateway that bridges a Marstek
Venus-E v2.0 battery (RS485 / Modbus RTU) to the local network via Ethernet,
exposing telemetry and control over MQTT and a small web dashboard.
Only the ESP32 firmware is in scope. Ignore the `librepcb/`, `home-assistant/`,
and `enclosure/` directories.

## Specs

- `specs/Modbus Table - Modbus Datasheet.csv` — Modbus register map
- `specs/Duravolt-Plug-in-Battery-Modbus.pdf` — protocol reference
- `specs/2._Definition_of_Product_RS-485_Interface.pdf` — product interface spec
- Dispatcher docs moved to the `grid-power-router` repo
  (`~/Projects/grid-power-router/docs/requirements.md` — multi-battery
  MQTT dispatcher controlling 3 gateways; §5 lists the firmware work
  needed here — all done, incl. the command watchdog)
- `specs/requirements.md`, `specs/design.md`, `specs/tasks.md` — (empty placeholders)

## Source Code

All firmware source files are in `src/`:

- `Marstek-ModBus-Gateway.ino.cpp` — main sketch (setup/loop), Ethernet+WiFi
  connection management, wiring of the managers
- `marstek.cpp` / `marstek.h` — `Marstek` class: ModbusMaster wrapper over RS485,
  keeps a `MarstekTelemetry` snapshot updated, accepts commands
  (`charge=<W>`, `discharge=<W>`, `stop`). Command watchdog: an active
  setpoint expires after `COMMAND_TIMEOUT_MS` (default 30 s) unless renewed,
  then `stopControl()` runs — manual web/serial commands expire too.
  Telemetry polls read back regs 42000/42010 to adopt a battery-side force
  mode left over from before a reboot.
- `ledmanager.cpp` / `ledmanager.h` — `LEDManager`: two active-low LEDs as
  boot/status indicator: red fast-blinks for ~1 s during boot, red solid while
  connecting (DHCP/link), green fast-blinks while MQTT connects, green solid
  when online (dips on each publish); red blinks (500 ms) on Modbus error,
  red solid on network loss
- `mqttmanager.cpp` / `mqttmanager.h` — `MQTTManager`: PubSubClient over
  Ethernet/WiFi, publishes `marstek/gateway/<esp-mac>/*` heartbeat and
  `marstek/<batt-mac>/*` telemetry, subscribes to `marstek/<batt-mac>/command`
- `webmanager.cpp` / `webmanager.h` — HTTP dashboard (`/`, `/status` JSON,
  `/charge`, `/discharge`, `/stop`) + ElegantOTA
- `config.h` — compile-time configuration (MQTT, OTA) via build flags;
  `GATEWAY_VERSION` (published in `gateway/<esp-mac>/info`) — bump it
  with every firmware change
- `Marstek-ModBus-Gateway.ino.cpp.old` — original gate-controller sketch,
  kept for reference only (not compiled)

## Hardware Pins

- RS485 (Serial2): RX=GPIO32 (RO), TX=GPIO33 (DI), DE=GPIO15, RE=GPIO14
  — GPIO23/22 are NOT usable (internal Ethernet MDC / RMII on WT32-ETH01)
- LEDs (active-low, per PCB): red=GPIO17 (error), green=GPIO5 (activity)
- Ethernet PHY (internal): LAN8720, MDC=23, MDIO=18, power=16

## Build Configuration

- `platformio.ini` — PlatformIO project config with two environments: `esp32` and `esp32_wokwi`
- `private_config.ini` — local build flags (gitignored), copy from `private_config.template.ini`
- `private_config.template.ini` — template for `private_config.ini`

The `esp32` environment requires `private_config.ini` for build flags (`OTA_USERNAME`, `OTA_PASSWORD`, MQTT settings).
The `esp32_wokwi` environment has its own hardcoded build flags for simulation.

## How to Compile

There is no project `.venv`; `pio` lives in the global PlatformIO
environment: `~/.platformio/penv/bin/pio` (not on PATH by default —
the VS Code / Windsurf PlatformIO extension uses it too).

- Build all environments: `~/.platformio/penv/bin/pio run`
- Build a specific environment: `pio run -e esp32` or `pio run -e esp32_wokwi`

### Gotcha: pioarduino core version

The pioarduino `espressif32` platform requires Core `>=6.2.0`, but
`pioarduino==6.2.0.post1` (PyPI) reports `6.2.0-post.1`, which the semver
compat check treats as a prerelease `< 6.2.0` → `IncompatiblePlatform`
error and the platform is removed right after install. If this happens,
pin the core back down:

```
~/.platformio/penv/Scripts/python -m pip install "pioarduino==6.2.0"
```

The platform's open-ended `pioarduino>=6.1.19` bootstrap can re-resolve
to the broken `.post1` on a future reinstall — re-run the pin if the
error returns.

## Wokwi Simulation

- `wokwi/diagram.json` — simulation wiring (MAX485 emulator chip, LEDs, buttons)
- `wokwi/max485-marstek.chip.c` — custom chip emulating the battery's Modbus slave
- Build chip: `wokwi-cli chip compile wokwi/max485-marstek.chip.c`
- Run: `pio run -e esp32_wokwi` then `wokwi-cli wokwi`
- The `esp32_wokwi` env defines `WOKWI_SIMULATION`; in simulation there is no
  Ethernet, so the firmware falls back to WiFi ("Wokwi-GUEST", channel 6).
  The `esp32` env has no WiFi code path; it waits for the Ethernet link.

## Key Technical Details

- **Platform**: ESP32 (espressif32 via pioarduino)
- **Framework**: Arduino
- **Python**: 3.13 (see `.python-version`); PlatformIO core in `~/.platformio/penv/`
  (pioarduino fork, pin `pioarduino==6.2.0` — see "How to Compile")
- **Board**: esp32dev (build), WT32-ETH01 (real hardware)
- **Serial baud rate**: 115200 (both USB monitor and RS485/Modbus, 8N1)
