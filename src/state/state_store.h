// SPDX-License-Identifier: MIT
//
// The single point where device state crosses between tasks.
//
// Uses std::mutex rather than a FreeRTOS semaphore: the Arduino-ESP32 toolchain implements it
// over pthreads, so the same code runs on the host under env:native. A store that can only be
// tested on hardware is a store that will not be tested.

#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "device/device_state.h"

namespace heliograph {

using DeviceId    = std::string;
using StateHandle = std::shared_ptr<const DeviceState>;

/// Holds the current state of one device.
///
/// Readers get an immutable snapshot and may hold it as long as they like without blocking
/// the writer: a slow REST client cannot delay the RS485 poll. The writer builds a fresh
/// DeviceState and swaps the pointer under the mutex, so readers never see a half-written
/// value.
class StateStore {
public:
    StateStore();

    void publish(const DeviceState& state);

    /// Never returns nullptr; before the first publish this is a default DeviceState with
    /// everything offline and invalid, which is the truth at that moment.
    StateHandle snapshot() const;

private:
    mutable std::mutex m_;
    StateHandle        current_;
};

/// Owns the stores for every known device.
///
/// The cap (kMaxDevices) is a bound on memory and on bus time, not a statement about the
/// protocols: every device shares one half-duplex line.
class DeviceManager {
public:
    /// Returns nullptr when kMaxDevices is reached. Re-adding an existing id returns
    /// the existing store.
    StateStore* add(const DeviceId& id);

    std::vector<DeviceId> devices() const;
    StateHandle           state(const DeviceId& id) const;
    bool                  contains(const DeviceId& id) const;
    size_t                size() const;

private:
    struct Entry {
        DeviceId                    id;
        std::unique_ptr<StateStore> store;
    };

    /// Looks up an entry by id, or nullptr.
    ///
    /// CALLERS MUST ALREADY HOLD m_. It is not taken here and cannot be: every public method
    /// above locks, and std::mutex is not recursive, so locking again would deadlock. Private
    /// so that "the caller holds the lock" stays a fact about this file.
    const Entry* find(const DeviceId& id) const;
    Entry*       find(const DeviceId& id);

    mutable std::mutex m_;
    std::vector<Entry> entries_;
};

}  // namespace heliograph
