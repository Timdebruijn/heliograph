// SPDX-License-Identifier: MIT
//
// The real EverSolar driver against the simulated inverter, plus the BridgeInfo that goes with
// it -- the fixture the MQTT and REST suites both poll to get a populated DeviceState.
//
// The two suites assert on the SAME payload builders reading the SAME BridgeInfo, so one shared
// set of bridge values (id, RSSI, uptime, heap, firmware version) keeps them describing the
// same bridge.
//
// The fake clock lives here too, because Rig::poll() feeds it to DeviceContext. It keeps the
// name `g_now` so the suites' many call sites stay unchanged; pull it in with
// `using heliograph::test::g_now;`.

#pragma once

#include <cstdint>

#include "device/device_context.h"
#include "device/device_state.h"
#include "diagnostics/diagnostics.h"
#include "drivers/eversolar_legacy/eversolar_driver.h"
#include "state/state_store.h"
#include "support/fake_eversolar_device.h"
#include "support/mock_transport.h"

namespace heliograph::test {

/// Settable "now", in milliseconds. Each suite's setUp() chooses the starting value.
inline uint64_t g_now = 0;
inline uint64_t clockFn() { return g_now; }

inline BridgeInfo makeBridge() {
    BridgeInfo b;
    b.bridgeId        = "heliograph-a1b2c3";
    b.bridgeOnline    = true;
    b.wifiConnected   = true;
    b.wifiRssiDbm     = -57;
    b.uptimeSeconds   = 86400;
    b.freeHeapBytes   = 180000;
    b.firmwareVersion = "0.1.0";
    // Gates open, so a test about what a control entity LOOKS like is not silently a test of
    // the gates. The gates' own tests close them explicitly.
    b.readOnlyMode          = false;
    b.inverterWritesEnabled = true;
    return b;
}

/// The real EverSolar driver against the simulated inverter.
struct Rig {
    MockTransport              transport;
    FakeEversolarDevice        device;
    eversolar::EversolarDriver driver{transport};
    StateStore                 store;
    Diagnostics                diagnostics;

    Rig() {
        device.installOn(transport);
        driver.begin(transport);
    }
    DeviceState poll() {
        DeviceContext ctx(driver, store, diagnostics, clockFn);
        ctx.pollOnce();
        return *store.snapshot();
    }
};

}  // namespace heliograph::test
