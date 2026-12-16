/**
 * Marstek.h - Marstek Venus-E battery Modbus RTU interface
 *
 * Wraps ModbusMaster over an RS485 transceiver (MAX485) and keeps a
 * telemetry snapshot updated. Accepts charge/discharge/stop commands,
 * shared by serial, MQTT and the web interface.
 */

#ifndef Marstek_h
#define Marstek_h

#include "Arduino.h"
#include <ModbusMaster.h>

// ============================================================================
// RS485 PIN DEFINITIONS (WT32-ETH01)
// ============================================================================
// GPIO23/22 are not usable on the WT32-ETH01 (internal Ethernet MDC/RMII),
// so DE/RE are mapped to GPIO15/14 (schematic NET_OUTPUT1/NET_OUTPUT2).
constexpr int RS485_RX_PIN = 32;      // to MAX485 RO (Receiver Output)
constexpr int RS485_TX_PIN = 33;      // to MAX485 DI (Driver Input)
constexpr int RS485_DE_PIN = 15;      // to MAX485 DE (Driver Enable)
constexpr int RS485_RE_PIN = 14;      // to MAX485 RE (Receiver Enable)
constexpr long RS485_BAUD_RATE = 115200;
constexpr uint8_t MODBUS_SLAVE_ID = 1;

// ============================================================================
// CONTROL MODE ENUMERATION
// ============================================================================
enum class MarstekControlMode : uint8_t {
    Idle,           // RS485 control disabled
    Charging,       // Forcible charge active
    Discharging     // Forcible discharge active
};

// ============================================================================
// TELEMETRY SNAPSHOT
// ============================================================================
struct MarstekTelemetry {
    float batteryVoltage = 0.0f;        // V   (32100, u16, 0.01 V)
    float batteryCurrent = 0.0f;        // A   (32101, s16, 0.01 A)
    int32_t batteryPower = 0;           // W   (32102-32103, s32)
    uint16_t batterySoc = 0;            // %   (32104, u16)
    float batteryEnergy = 0.0f;         // kWh (32105, u16, 0.001)
    float acVoltage = 0.0f;             // V   (32200, u16, 0.1 V)
    float acCurrent = 0.0f;             // A   (32201, u16, 0.01 A)
    int32_t acPower = 0;                // W   (32202-32203, s32)
    float acFrequency = 0.0f;           // Hz  (32204, u16, 0.01 Hz)
    uint16_t softwareVersion = 0;       //     (30400, u16, 0.01)
    uint16_t firmwareVersion = 0;       //     (30401, u16)
    char mac[13] = {0};                 //     (30402, char[12])
    float chargeCutoffSoc = 0.0f;       // %   (44000, u16, 0.1 %)
    float dischargeCutoffSoc = 0.0f;    // %   (44001, u16, 0.1 %)
    uint16_t maxChargePower = 0;        // W   (44002, u16)
    uint16_t maxDischargePower = 0;     // W   (44003, u16)
    bool limitsValid = false;           // true once 44000..44003 were read
    unsigned long lastUpdateMs = 0;     // millis() of last successful poll
    bool valid = false;                 // true after first successful poll
};

// ============================================================================
// MARSTEK CLASS DECLARATION
// ============================================================================
class Marstek {
public:
    Marstek();
    ~Marstek();

    /**
     * Initialize RS485 serial, direction pins and Modbus master.
     * Must be called after Serial is started.
     * @param telemetryIntervalMs Interval between telemetry polls
     */
    void initialize(unsigned long telemetryIntervalMs = 4000);

    /**
     * Poll telemetry when the interval has elapsed.
     * Should be called regularly in main loop.
     * @return true if a telemetry poll completed successfully this call
     */
    bool update();

    /**
     * Parse and execute a command string (case-insensitive):
     *   charge=<0-2500>   start forcible charge (0 = stop)
     *   discharge=<0-2500> start forcible discharge (0 = stop)
     *   stop              stop charge/discharge, disable RS485 control
     *   scan              probe slave IDs 1-10 for a response
     *   scan=<first>-<last> probe a custom slave ID range (1-247)
     *   raw=<id>          send reg-32100 read to <id>, hex-dump raw reply
     *   rxdump[=<ms>]     passively dump RS485 RX bytes (default 2000 ms)
     *   echotest          TX with receiver on: frame should echo back
     * @return true if the command was recognized and executed
     */
    bool handleCommand(const String& cmd);

    /**
     * Scan a range of Modbus slave IDs, reading register 32100 on each.
     * Prints the result per ID over Serial and restores the configured
     * slave ID when done. Each unanswered read blocks ~2 s.
     * @return true if at least one slave responded
     */
    bool scanSlaveIds(uint8_t firstId = 1, uint8_t lastId = 10);

    /**
     * Send a raw read-holding-registers request for register 32100 to the
     * given slave ID and hex-dump all received bytes over Serial.
     * Bypasses ModbusMaster checks — for bus diagnostics.
     */
    void rawRead(uint8_t slaveId);

    /**
     * Passively listen on the RS485 line for the given duration and
     * hex-dump every received byte over Serial. Transmits nothing.
     */
    void rxDump(unsigned long durationMs = 2000);

    /**
     * Transmit a Modbus frame with the receiver left ENABLED (/RE low),
     * then dump the received bytes. A healthy driver/bus path echoes the
     * transmitted frame back; silence means the A/B driver never drove.
     */
    void echoTest();

    /**
     * Start forcible charge at the given power.
     * @return true if all Modbus writes succeeded
     */
    bool setChargePower(uint16_t watts);

    /**
     * Start forcible discharge at the given power.
     * @return true if all Modbus writes succeeded
     */
    bool setDischargePower(uint16_t watts);

    /**
     * Stop charge/discharge and disable RS485 control mode.
     * @return true if all Modbus writes succeeded
     */
    bool stopControl();

    /**
     * Command watchdog timeout: while charging/discharging, a command
     * must arrive within this window or control is stopped. 0 disables.
     */
    void setCommandTimeout(unsigned long timeoutMs) { _commandTimeoutMs = timeoutMs; }
    uint32_t getWatchdogTrips() const { return _watchdogTrips; }

    const MarstekTelemetry& getTelemetry() const { return _telemetry; }
    MarstekControlMode getControlMode() const { return _controlMode; }
    String getControlModeString() const;

    /**
     * Communication health: true while the last telemetry poll succeeded.
     */
    bool isHealthy() const { return _healthy; }

    /**
     * Offline mode: true when repeated poll failures indicate no Modbus
     * slave is connected. In offline mode only a cheap probe is sent
     * every OFFLINE_RETRY_MS until the slave responds again.
     */
    bool isOffline() const { return _offline; }

    /**
     * Register an idle callback invoked while waiting for Modbus replies.
     * Use it to keep network services responsive during blocking reads.
     * @param callback Function called during Modbus RX idle time
     */
    void setIdleCallback(void (*callback)());

private:
    static constexpr uint8_t MAX_CONSECUTIVE_ERRORS = 5;
    // A single failed read/write is common on the bus; only report unhealthy
    // after this many consecutive failures.
    static constexpr uint8_t UNHEALTHY_AFTER_ERRORS = 3;
    static constexpr unsigned long OFFLINE_RETRY_MS = 30000;

    ModbusMaster _node;
    MarstekTelemetry _telemetry;
    MarstekControlMode _controlMode;
    void (*_idleCallback)() = nullptr;
    unsigned long _telemetryIntervalMs;
    unsigned long _lastTelemetryMs;
    uint8_t _consecutiveErrors;
    bool _offline;
    bool _healthy;
    bool _initialized;
    unsigned long _lastCommandMs;   // millis() of last accepted charge/discharge command
    unsigned long _commandTimeoutMs;
    uint32_t _watchdogTrips;

    void _checkWatchdog(unsigned long now);
    void _syncControlMode();
    void _pollTelemetry();
    bool _probe();
    void _markOnline();
    bool _writeRegister(uint16_t address, uint16_t value);

    // MAX485 direction control (C-style callbacks for ModbusMaster)
    static void _preTransmission();
    static void _postTransmission();
};

#endif // Marstek_h
