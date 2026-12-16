// SPDX-License-Identifier: MIT
//
// Virtual Modbus TCP server, backed by eModbus (MIT).
//
// Owns the RegisterMap and the lock around it: the poll task re-renders it while eModbus
// workers read it from the AsyncTCP task. RegisterMap itself stays lock-free and pure so it
// remains host-testable; all concurrency lives here.
//
// Verified on hardware: serves FC3/FC4 on port 502 to a pymodbus client. Not yet exercised
// against a real client: the FC6/FC16 rejection.

#pragma once

#include <cstdint>
#include <mutex>
#include <vector>

#include "config/configuration.h"
#include "device/device_state.h"
#include "diagnostics/diagnostics.h"
#include "register_map.h"

namespace heliograph::modbus {

struct ModbusServerConfig {
    bool     enabled           = true;
    uint16_t port              = 502;
    /// Device 1. Devices 2..N follow at inverterUnitId + 1, + 2, and so on.
    ///
    /// One unit id per inverter is what the Modbus Unit Identifier is for, so a client needs no
    /// address arithmetic. The register map is identical at every unit; it simply repeats.
    uint8_t  inverterUnitId    = 1;
    uint8_t  diagnosticsUnitId = 250;
    /// How many inverters to serve, i.e. how many consecutive unit ids to claim. Set from the
    /// number of devices that started, before begin().
    uint8_t  deviceCount       = 1;
    uint8_t  maxClients        = 4;
    uint32_t idleTimeoutMs     = 20000;
    /// Always false: the server answers writes with an exception, and validate() rejects
    /// modbus.write_enabled = true.
    bool writeEnabled = false;
};

/// Translates stored settings into a server configuration.
///
/// A free function so the translation can be tested.
///
/// `deviceCount` comes from the caller because it is not a setting: it is how many devices were
/// configured this boot.
ModbusServerConfig serverConfigFrom(const ModbusSettings& settings, uint8_t deviceCount);

/// Modbus caps a single read at 125 registers.
inline constexpr uint16_t kMaxRegistersPerRead = 125;

class ModbusTcpServer {
public:
    explicit ModbusTcpServer(ModbusServerConfig config = {});
    ~ModbusTcpServer();

    ModbusTcpServer(const ModbusTcpServer&)            = delete;
    ModbusTcpServer& operator=(const ModbusTcpServer&) = delete;

    /// Applies configuration. Must be called before begin(); ignored afterwards.
    ///
    /// The class is non-copyable (it owns a mutex), so the port and unit ids cannot be
    /// supplied by assigning a fresh instance.
    bool setConfig(const ModbusServerConfig& config);

    bool begin();
    void stop();
    bool running() const;

    /// Re-renders the register maps, one per device, in configuration order: `devices[i]` is
    /// served at `inverterUnitId + i`. Called from the poll task; takes the map lock briefly.
    ///
    /// Extra entries beyond servedDevices() are ignored: the workers are bound at begin() and
    /// cannot grow after.
    void refresh(const std::vector<const DeviceState*>& devices, const BridgeInfo& bridge,
                 const DiagnosticsSnapshot& diagnostics, uint64_t nowMs);

    /// How many inverters this server actually serves. Lower than the configured count when
    /// the unit ids would run past 247 or collide with the diagnostics unit; begin() logs it.
    uint8_t servedDevices() const { return servedDevices_; }

    /// The unit id device `index` is served at, or 0 when it is not served.
    uint8_t unitIdFor(size_t index) const;

    /// How many register maps are allocated. Never zero, even with no inverter: the diagnostics
    /// unit reads map 0, and a bridge with nothing polling is exactly when it gets scraped.
    size_t registerMapCount() const { return maps_.size(); }

    /// Reads as a client would, by unit id. False when the unit has no map or the range falls
    /// outside it -- the server turns that into an exception.
    ///
    /// The eModbus worker is inside `#if defined(ESP32)`; this keeps the unit-id-to-device
    /// routing reachable from a host test.
    bool readUnit(uint8_t unitId, uint16_t address, uint16_t count, uint16_t* out) const;

    /// Index into the maps for a unit id, or kNoMap. Public for the same reason as readUnit().
    static constexpr size_t kNoMap = static_cast<size_t>(-1);
    size_t                  mapIndexFor(uint8_t unitId) const;

    uint16_t activeClients() const;

    const ModbusServerConfig& config() const { return config_; }

private:
    /// How many devices can be served without running past unit id 247 or over the diagnostics
    /// unit. Pure, so the rule is host-testable; begin() applies it.
    uint8_t serveableDevices() const;

    ModbusServerConfig config_;
    /// One per served device, index i at unit id inverterUnitId + i. Sized to the served count
    /// rather than kMaxDevices: 900 registers is 1.8 KB apiece.
    std::vector<RegisterMap> maps_;
    mutable std::mutex       mapMutex_;
    uint8_t                  servedDevices_   = 0;
    bool                     started_         = false;
};

}  // namespace heliograph::modbus
