/**
 * Marstek.cpp - Marstek Venus-E battery Modbus RTU interface
 *
 * Implementation of Modbus polling and charge/discharge control for the
 * Marstek Venus-E v2.0 over RS485. Register map:
 * specs/Modbus Table - Modbus Datasheet.csv
 */

#include "marstek.h"
#include "config.h"
#include <HardwareSerial.h>

// ============================================================================
// MODBUS REGISTER ADDRESSES
// ============================================================================
static constexpr uint16_t REG_BATTERY_BASE      = 0x7D64; // 32100..32105: V, I, P, SoC, energy
static constexpr uint16_t REG_SW_VERSION        = 0x76C0; // 30400: software version (0.01)
static constexpr uint16_t REG_FW_VERSION        = 0x76C1; // 30401: firmware version
static constexpr uint16_t REG_MAC               = 0x76C2; // 30402: device MAC (6 regs)
static constexpr uint16_t REG_AC_BASE           = 0x7DC8; // 32200..32204: V, I, P, freq
static constexpr uint16_t REG_RS485_CONTROL     = 0xA410; // 42000: RS485 control mode
static constexpr uint16_t REG_FORCE_MODE        = 0xA41A; // 42010: forcible charge/discharge
static constexpr uint16_t REG_CHARGE_POWER      = 0xA424; // 42020: forcible charge power (W)
static constexpr uint16_t REG_DISCHARGE_POWER   = 0xA425; // 42021: forcible discharge power (W)
static constexpr uint16_t REG_LIMITS_BASE       = 0xABE0; // 44000..44003: charge/discharge cutoff SoC, max power

static constexpr uint16_t CTRL_MODE_ENABLE      = 0x55AA;
static constexpr uint16_t CTRL_MODE_DISABLE     = 0x55BB;
static constexpr uint16_t FORCE_STOP            = 0x0000;
static constexpr uint16_t FORCE_CHARGE          = 0x0001;
static constexpr uint16_t FORCE_DISCHARGE       = 0x0002;

static constexpr uint16_t MAX_POWER_W           = 2500;

// ============================================================================
// MARSTEK CLASS IMPLEMENTATION
// ============================================================================

Marstek::Marstek()
    : _controlMode(MarstekControlMode::Idle),
      _telemetryIntervalMs(4000),
      _lastTelemetryMs(0),
      _consecutiveErrors(0),
      _offline(false),
      _healthy(false),
      _initialized(false),
      _lastCommandMs(0),
      _commandTimeoutMs(COMMAND_TIMEOUT_MS),
      _watchdogTrips(0) {
    Serial.println("[MARSTEK] Marstek constructor called");
}

Marstek::~Marstek() {
    Serial.println("[MARSTEK] Marstek destructor called");
}

void Marstek::initialize(unsigned long telemetryIntervalMs) {
    _telemetryIntervalMs = telemetryIntervalMs;

    // MAX485 direction pins, start in receive mode
    pinMode(RS485_DE_PIN, OUTPUT);
    pinMode(RS485_RE_PIN, OUTPUT);
    digitalWrite(RS485_DE_PIN, LOW);
    digitalWrite(RS485_RE_PIN, LOW);

    Serial2.begin(RS485_BAUD_RATE, SERIAL_8N1, RS485_RX_PIN, RS485_TX_PIN);
    _node.begin(MODBUS_SLAVE_ID, Serial2);
    _node.preTransmission(_preTransmission);
    _node.postTransmission(_postTransmission);

    _initialized = true;
    Serial.println("[MARSTEK] Initialized - RS485 @ 115200 8N1, slave ID 1");
}

bool Marstek::update() {
    if (!_initialized) {
        return false;
    }

    unsigned long now = millis();
    _checkWatchdog(now);
    unsigned long interval = _offline ? OFFLINE_RETRY_MS : _telemetryIntervalMs;
    if (_lastTelemetryMs == 0 || now - _lastTelemetryMs >= interval) {
        _lastTelemetryMs = now;

        if (_offline) {
            // Cheap probe: single register read until the slave responds
            if (_probe()) {
                _markOnline();
                return true;
            }
            return false;
        }

        _pollTelemetry();
        return _healthy;
    }
    return false;
}

// ============================================================================
// COMMANDS
// ============================================================================

bool Marstek::handleCommand(const String& rawCmd) {
    String cmd = rawCmd;
    cmd.trim();
    cmd.toLowerCase();

    if (cmd.startsWith("charge=")) {
        int watts = cmd.substring(7).toInt();
        if (watts < 0 || watts > MAX_POWER_W) {
            Serial.println("[MARSTEK] Charge power must be 0-2500 W");
            return false;
        }
        return watts == 0 ? stopControl() : setChargePower((uint16_t)watts);
    }

    if (cmd.startsWith("discharge=")) {
        int watts = cmd.substring(10).toInt();
        if (watts < 0 || watts > MAX_POWER_W) {
            Serial.println("[MARSTEK] Discharge power must be 0-2500 W");
            return false;
        }
        return watts == 0 ? stopControl() : setDischargePower((uint16_t)watts);
    }

    if (cmd == "stop") {
        return stopControl();
    }

    if (cmd.startsWith("raw=")) {
        rawRead((uint8_t)cmd.substring(4).toInt());
        return true;
    }

    if (cmd == "echotest") {
        echoTest();
        return true;
    }

    if (cmd == "rxdump" || cmd.startsWith("rxdump=")) {
        unsigned long ms = 2000;
        if (cmd.startsWith("rxdump=")) {
            ms = cmd.substring(7).toInt();
        }
        rxDump(ms);
        return true;
    }

    if (cmd == "scan" || cmd.startsWith("scan=")) {
        uint8_t firstId = 1, lastId = 10;
        if (cmd.startsWith("scan=")) {
            String range = cmd.substring(5);
            int dash = range.indexOf('-');
            if (dash > 0) {
                firstId = (uint8_t)range.substring(0, dash).toInt();
                lastId = (uint8_t)range.substring(dash + 1).toInt();
            }
        }
        return scanSlaveIds(firstId, lastId);
    }

    Serial.print("[MARSTEK] Unknown command: ");
    Serial.print(cmd);
    Serial.println(" (use: charge=<watts>, discharge=<watts>, stop, "
                   "scan[=<first>-<last>], raw=<id>, rxdump[=<ms>], echotest)");
    return false;
}

static uint16_t modbusCrc16(const uint8_t* data, uint8_t len) {
    uint16_t crc = 0xFFFF;
    for (uint8_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (uint8_t b = 0; b < 8; b++) {
            crc = (crc & 0x0001) ? (crc >> 1) ^ 0xA001 : crc >> 1;
        }
    }
    return crc;
}

void Marstek::rawRead(uint8_t slaveId) {
    uint8_t req[8] = {
        slaveId, 0x03,
        (uint8_t)(REG_BATTERY_BASE >> 8), (uint8_t)(REG_BATTERY_BASE & 0xFF),
        0x00, 0x01
    };
    uint16_t crc = modbusCrc16(req, 6);
    req[6] = crc & 0xFF;
    req[7] = crc >> 8;

    while (Serial2.read() != -1);
    Serial.printf("[MARSTEK] TX to ID %3u: ", slaveId);
    for (int i = 0; i < 8; i++) Serial.printf("%02X ", req[i]);
    Serial.println();

    _preTransmission();
    Serial2.write(req, sizeof(req));
    Serial2.flush();
    _postTransmission();

    unsigned long end = millis() + 1500;
    unsigned count = 0;
    Serial.print("[MARSTEK] RX: ");
    while (millis() < end) {
        if (Serial2.available()) {
            Serial.printf("%02X ", Serial2.read());
            if (++count % 16 == 0) Serial.println();
        } else if (_idleCallback) {
            _idleCallback();
        }
    }
    Serial.printf("\n[MARSTEK] %u byte(s) received", count);
    if (count > 0) {
        Serial.println(" - first byte is the responder's slave ID;\n"
                       "           if RX == TX the receiver is echoing our own frame");
    } else {
        Serial.println();
    }
}

void Marstek::echoTest() {
    uint8_t req[8] = {
        MODBUS_SLAVE_ID, 0x03,
        (uint8_t)(REG_BATTERY_BASE >> 8), (uint8_t)(REG_BATTERY_BASE & 0xFF),
        0x00, 0x01
    };
    uint16_t crc = modbusCrc16(req, 6);
    req[6] = crc & 0xFF;
    req[7] = crc >> 8;

    while (Serial2.read() != -1);
    Serial.print("[MARSTEK] Echo test TX: ");
    for (int i = 0; i < 8; i++) Serial.printf("%02X ", req[i]);
    Serial.println();

    // Driver ON, receiver stays ON (/RE low): own frame should echo back
    digitalWrite(RS485_DE_PIN, HIGH);
    Serial2.write(req, sizeof(req));
    Serial2.flush();
    digitalWrite(RS485_DE_PIN, LOW);

    unsigned long end = millis() + 1500;
    uint8_t rx[8] = {0};
    unsigned count = 0;
    Serial.print("[MARSTEK] RX: ");
    while (millis() < end) {
        if (Serial2.available()) {
            uint8_t b = Serial2.read();
            if (count < sizeof(rx)) rx[count] = b;
            Serial.printf("%02X ", b);
            if (++count % 16 == 0) Serial.println();
        } else if (_idleCallback) {
            _idleCallback();
        }
    }
    Serial.println();
    if (count == 8 && memcmp(rx, req, 8) == 0) {
        Serial.println("[MARSTEK] Echo OK: driver and receiver path work "
                       "- problem is downstream (cable, battery port, slave)");
    } else {
        Serial.printf("[MARSTEK] %u byte(s) received - no clean echo: "
                      "check DE->GPIO15, DI->GPIO33, transceiver power\n", count);
    }
}

void Marstek::rxDump(unsigned long durationMs) {
    Serial.printf("[MARSTEK] RX dump: listening %lu ms, transmitting nothing...\n",
                  durationMs);
    while (Serial2.read() != -1);
    unsigned long end = millis() + durationMs;
    unsigned count = 0;
    while (millis() < end) {
        if (Serial2.available()) {
            Serial.printf("%02X ", Serial2.read());
            if (++count % 16 == 0) Serial.println();
        } else if (_idleCallback) {
            _idleCallback();
        }
    }
    Serial.printf("\n[MARSTEK] RX dump done: %u byte(s) received\n", count);
}

bool Marstek::scanSlaveIds(uint8_t firstId, uint8_t lastId) {
    if (firstId < 1) firstId = 1;
    if (lastId > 247) lastId = 247;
    if (firstId > lastId) {
        uint8_t tmp = firstId;
        firstId = lastId;
        lastId = tmp;
    }

    Serial.printf("[MARSTEK] Scanning slave IDs %u-%u "
                  "(unanswered reads take ~2 s each)...\n", firstId, lastId);
    uint8_t found = 0;
    for (uint16_t id = firstId; id <= lastId; id++) {
        // Re-address the existing node; pre/post-transmission and idle
        // callbacks are stored on the object and stay attached.
        _node.begin((uint8_t)id, Serial2);
        uint8_t result = _node.readHoldingRegisters(REG_BATTERY_BASE, 1);
        if (result == _node.ku8MBSuccess) {
            uint16_t raw = _node.getResponseBuffer(0);
            Serial.printf("[MARSTEK]   ID %3u: RESPONDS, reg 32100 = %u (%.2f V)\n",
                          id, raw, raw / 100.0f);
            found++;
        } else {
            Serial.printf("[MARSTEK]   ID %3u: no response (0x%02X)\n", id, result);
        }
    }
    _node.begin(MODBUS_SLAVE_ID, Serial2);
    Serial.printf("[MARSTEK] Scan complete: %u responding device(s)\n", found);
    return found > 0;
}

bool Marstek::setChargePower(uint16_t watts) {
    if (watts > MAX_POWER_W) {
        Serial.println("[MARSTEK] Charge power must be 0-2500 W");
        return false;
    }

    Serial.printf("[MARSTEK] Starting charge at %u W\n", watts);
    if (!_writeRegister(REG_RS485_CONTROL, CTRL_MODE_ENABLE)) return false;
    if (!_writeRegister(REG_CHARGE_POWER, watts)) return false;
    if (!_writeRegister(REG_FORCE_MODE, FORCE_CHARGE)) return false;
    _controlMode = MarstekControlMode::Charging;
    _lastCommandMs = millis();
    _markOnline();
    Serial.println("[MARSTEK] Charge active");
    return true;
}

bool Marstek::setDischargePower(uint16_t watts) {
    if (watts > MAX_POWER_W) {
        Serial.println("[MARSTEK] Discharge power must be 0-2500 W");
        return false;
    }

    Serial.printf("[MARSTEK] Starting discharge at %u W\n", watts);
    if (!_writeRegister(REG_RS485_CONTROL, CTRL_MODE_ENABLE)) return false;
    if (!_writeRegister(REG_DISCHARGE_POWER, watts)) return false;
    if (!_writeRegister(REG_FORCE_MODE, FORCE_DISCHARGE)) return false;
    _controlMode = MarstekControlMode::Discharging;
    _lastCommandMs = millis();
    _markOnline();
    Serial.println("[MARSTEK] Discharge active");
    return true;
}

bool Marstek::stopControl() {
    Serial.println("[MARSTEK] Stopping control");
    bool ok = _writeRegister(REG_FORCE_MODE, FORCE_STOP);
    ok = _writeRegister(REG_RS485_CONTROL, CTRL_MODE_DISABLE) && ok;
    if (ok) {
        _controlMode = MarstekControlMode::Idle;
        _markOnline();
        Serial.println("[MARSTEK] Control stopped");
    }
    return ok;
}

String Marstek::getControlModeString() const {
    switch (_controlMode) {
        case MarstekControlMode::Charging:    return "CHARGING";
        case MarstekControlMode::Discharging: return "DISCHARGING";
        case MarstekControlMode::Idle:
        default:                            return "IDLE";
    }
}

// ============================================================================
// PRIVATE METHODS
// ============================================================================

void Marstek::_pollTelemetry() {
    uint8_t result;
    bool ok = true;

    // Battery voltage, current, power, SoC and energy (registers 32100..32105)
    result = _node.readHoldingRegisters(REG_BATTERY_BASE, 6);
    if (result == _node.ku8MBSuccess) {
        _telemetry.batteryVoltage = _node.getResponseBuffer(0) / 100.0f;
        _telemetry.batteryCurrent = (int16_t)_node.getResponseBuffer(1) / 100.0f;
        _telemetry.batteryPower = ((int32_t)(int16_t)_node.getResponseBuffer(2) << 16)
                                  | _node.getResponseBuffer(3);
        _telemetry.batterySoc = _node.getResponseBuffer(4);
        _telemetry.batteryEnergy = _node.getResponseBuffer(5) / 1000.0f;
        Serial.printf("[MARSTEK] Vbatt: %.2f V, Ibatt: %.2f A, Pbatt: %ld W, SoC: %u %%\n",
                      _telemetry.batteryVoltage, _telemetry.batteryCurrent,
                      (long)_telemetry.batteryPower, _telemetry.batterySoc);
    } else {
        Serial.printf("[MARSTEK] Battery read error: 0x%02X\n", result);
        ok = false;
    }

    // Software version (30400, u16, 0.01 scale)
    result = _node.readHoldingRegisters(REG_SW_VERSION, 1);
    if (result == _node.ku8MBSuccess) {
        _telemetry.softwareVersion = _node.getResponseBuffer(0);
    } else {
        Serial.printf("[MARSTEK] Software version read error: 0x%02X\n", result);
        ok = false;
    }

    // Firmware version (30401, u16)
    result = _node.readHoldingRegisters(REG_FW_VERSION, 1);
    if (result == _node.ku8MBSuccess) {
        _telemetry.firmwareVersion = _node.getResponseBuffer(0);
    } else {
        Serial.printf("[MARSTEK] Firmware version read error: 0x%02X\n", result);
        ok = false;
    }

    // Device MAC address (30402, char[12] / 6 registers)
    result = _node.readHoldingRegisters(REG_MAC, 6);
    if (result == _node.ku8MBSuccess) {
        for (uint8_t i = 0; i < 6; i++) {
            uint16_t reg = _node.getResponseBuffer(i);
            _telemetry.mac[i * 2] = reg >> 8;
            _telemetry.mac[i * 2 + 1] = reg & 0xFF;
        }
        _telemetry.mac[12] = '\0';
    } else {
        Serial.printf("[MARSTEK] MAC read error: 0x%02X\n", result);
        ok = false;
    }

    // AC measurements (32200..32204): voltage, current, power, frequency
    result = _node.readHoldingRegisters(REG_AC_BASE, 5);
    if (result == _node.ku8MBSuccess) {
        _telemetry.acVoltage = _node.getResponseBuffer(0) / 10.0f;
        _telemetry.acCurrent = _node.getResponseBuffer(1) / 100.0f;
        _telemetry.acPower = ((int32_t)(int16_t)_node.getResponseBuffer(2) << 16)
                             | _node.getResponseBuffer(3);
        _telemetry.acFrequency = _node.getResponseBuffer(4) / 100.0f;
        Serial.printf("[MARSTEK] Vac: %.1f V, Iac: %.2f A, Pac: %ld W, Fac: %.2f Hz\n",
                      _telemetry.acVoltage, _telemetry.acCurrent,
                      (long)_telemetry.acPower, _telemetry.acFrequency);
    } else {
        Serial.printf("[MARSTEK] AC read error: 0x%02X\n", result);
        ok = false;
    }

    // Battery-side limits (44000..44003): cutoff SoC (0.1 %), max power (W).
    // Optional: a failed read leaves them unpublished, not the battery unhealthy.
    result = _node.readHoldingRegisters(REG_LIMITS_BASE, 4);
    if (result == _node.ku8MBSuccess) {
        _telemetry.chargeCutoffSoc = _node.getResponseBuffer(0) / 10.0f;
        _telemetry.dischargeCutoffSoc = _node.getResponseBuffer(1) / 10.0f;
        _telemetry.maxChargePower = _node.getResponseBuffer(2);
        _telemetry.maxDischargePower = _node.getResponseBuffer(3);
        _telemetry.limitsValid = true;
    } else {
        Serial.printf("[MARSTEK] Limits read error: 0x%02X\n", result);
        _telemetry.limitsValid = false;
    }

    _syncControlMode();

    if (ok) {
        _telemetry.lastUpdateMs = millis();
        _telemetry.valid = true;
        _consecutiveErrors = 0;
    } else {
        _consecutiveErrors++;
        if (_consecutiveErrors >= MAX_CONSECUTIVE_ERRORS && !_offline) {
            _offline = true;
            Serial.println("[MARSTEK] No Modbus slave responding, going offline"
                           " (probe every 30 s)");
        }
    }
    _healthy = _consecutiveErrors < UNHEALTHY_AFTER_ERRORS;
}

void Marstek::_checkWatchdog(unsigned long now) {
    if (_controlMode == MarstekControlMode::Idle || _commandTimeoutMs == 0) {
        return;
    }
    if (now - _lastCommandMs <= _commandTimeoutMs) {
        return;
    }
    Serial.printf("[MARSTEK] No command for %lu ms, watchdog stop\n",
                  now - _lastCommandMs);
    _watchdogTrips++;
    stopControl();
}

// Best-effort readback of the control registers (42000/42010). If the
// battery is still in a forcible mode the firmware did not command this
// boot (e.g. after an ESP32 reboot), adopt it so the command watchdog
// stops it unless a fresh command arrives. Readback never renews the
// lease itself, and a failed read never affects telemetry health.
void Marstek::_syncControlMode() {
    uint8_t rCtrl = _node.readHoldingRegisters(REG_RS485_CONTROL, 1);
    uint16_t ctrlReg = (rCtrl == _node.ku8MBSuccess) ? _node.getResponseBuffer(0)
                                                     : 0xFFFF;
    uint8_t rForce = _node.readHoldingRegisters(REG_FORCE_MODE, 1);
    uint16_t forceReg = (rForce == _node.ku8MBSuccess) ? _node.getResponseBuffer(0)
                                                       : 0xFFFF;
    if (ctrlReg == 0xFFFF || forceReg == 0xFFFF) {
        return;
    }

    MarstekControlMode reported = MarstekControlMode::Idle;
    if (ctrlReg == CTRL_MODE_ENABLE) {
        if (forceReg == FORCE_CHARGE) {
            reported = MarstekControlMode::Charging;
        } else if (forceReg == FORCE_DISCHARGE) {
            reported = MarstekControlMode::Discharging;
        }
    }

    if (reported != _controlMode) {
        Serial.printf("[MARSTEK] Control mode readback %u -> adopted\n",
                      (unsigned)reported);
        _controlMode = reported;
        if (reported != MarstekControlMode::Idle && _lastCommandMs == 0) {
            // Adopted an active mode: allow one full watchdog window for a
            // (re-)command before stopping it.
            _lastCommandMs = millis();
        }
    }
}

bool Marstek::_probe() {
    uint8_t result = _node.readHoldingRegisters(REG_BATTERY_BASE, 4);
    if (result == _node.ku8MBSuccess) {
        Serial.println("[MARSTEK] Modbus probe succeeded");
        return true;
    }
    Serial.printf("[MARSTEK] Modbus probe failed: 0x%02X\n", result);
    return false;
}

void Marstek::_markOnline() {
    _consecutiveErrors = 0;
    _healthy = true;
    if (_offline) {
        _offline = false;
        _lastTelemetryMs = 0; // force a full poll on next update()
        Serial.println("[MARSTEK] Modbus slave responding, telemetry resumed");
    }
}

void Marstek::setIdleCallback(void (*callback)()) {
    _idleCallback = callback;
    _node.idle(callback);
}

bool Marstek::_writeRegister(uint16_t address, uint16_t value) {
    uint8_t result = _node.writeSingleRegister(address, value);
    if (result != _node.ku8MBSuccess) {
        Serial.printf("[MARSTEK] Write 0x%04X = 0x%04X failed: 0x%02X\n",
                      address, value, result);
        if (_consecutiveErrors < 255) _consecutiveErrors++;
        _healthy = _consecutiveErrors < UNHEALTHY_AFTER_ERRORS;
        return false;
    }
    return true;
}

void Marstek::_preTransmission() {
    // Switch MAX485 to transmit mode
    digitalWrite(RS485_DE_PIN, HIGH);
    digitalWrite(RS485_RE_PIN, HIGH);
}

void Marstek::_postTransmission() {
    // Switch MAX485 back to receive mode
    digitalWrite(RS485_DE_PIN, LOW);
    digitalWrite(RS485_RE_PIN, LOW);
    // While /RE was high, RO floats and the UART captures noise bytes.
    // Discard everything received so far; a slave reply takes >=1.75
    // char times to arrive, so draining now cannot lose real data.
    delay(1);
    while (Serial2.read() != -1);
}
