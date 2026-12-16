// SPDX-License-Identifier: MIT
//
// Profile-driven inverter driver, Modbus RTU master.
//
// One driver for every device whose register map fits in a table: the map lives in
// profile_tables.{h,cpp}, generated from profiles/<vendor>/*.toml, and this file does the
// Modbus IO and orchestration only. Uses the shared src/protocols/modbus codec -- no
// vendor-specific framing anywhere.
//
// Writing is possible but gated. The dispatcher refuses first (security.read_only_mode,
// control.inverter_writes_enabled); then a [[write]] row is served only when the profile also
// reads the setpoint back and the row is `verified = true` or the device opts in with
// allow_unverified_writes. Writing holding registers on a hybrid with an unvalidated map moves
// real energy, whereas reads can be checked against the inverter's own display. See
// docs/device-profiles/write-path.md.

#pragma once

#include <memory>

#include "drivers/modbus_profile/profile_tables.h"
#include "drivers/inverter_driver.h"
#include "drivers/modbus_bus_tally.h"

namespace heliograph::profile {

const DriverDescriptor& descriptor();
std::unique_ptr<InverterDriver> factory(Transport& transport, const DriverOptions& options);

struct ProfileOptions {
    /// Modbus slave/unit id. Most vendors ship 1; the profile's notes say when a family differs.
    uint8_t unitId = 1;
    /// Which register-map profile to use. Profiles are data (profiles/<vendor>/*.toml), not code
    /// paths, so a new family or a new brand slots in as a new TOML file.
    const DeviceProfile* profile = &defaultProfile();
    /// Serve `[[write]]` rows still marked `verified = false`. See allowUnverifiedWritesOption().
    bool allowUnverifiedWrites = false;
};

ProfileOptions optionsFrom(const heliograph::DriverOptions& values);

class ModbusProfileDriver : public InverterDriver {
public:
    explicit ModbusProfileDriver(Transport& transport, ProfileOptions options = {});

    const DriverDescriptor& descriptor() const override;
    bool                    begin(Transport& transport) override;
    ProbeResult             probe() override;
    PollResult              poll(DeviceState& state) override;
    DeviceIdentity          identity() const override;
    InverterCapabilities    capabilities() const override;

    /// Writes the holding register the profile names for this command, over FC06.
    ///
    /// Unsupported unless writeFor() finds a row it can serve. That is the normal answer today:
    /// no profile in the tree has a verified row, so only a device with allow_unverified_writes
    /// gets past it.
    CommandResult execute(const InverterCommand& command) override;

    BusErrorCounts busErrors() const override { return busErrors_; }

private:
    /// The write row that can actually serve this command, or nullptr.
    ///
    /// Used by both capabilities() and execute(), so the driver never advertises a command it
    /// then refuses.
    const WriteMapping* writeFor(InverterCommandType type) const;

    /// One Modbus read transaction into `out` (at least `count` words). TRACE-dumps the raw
    /// block for hardware bring-up. `probe` marks a block read only to answer a bring-up
    /// question; its failures never reach the bus counters.
    modbus::ReadOutcome readBlock(RegSpace space, uint16_t start, uint16_t count, uint16_t* out,
                                  bool probe = false);

    Transport*     transport_ = nullptr;
    ProfileOptions options_;
    BusErrorCounts busErrors_{};

    static constexpr size_t kMaxBlocks = 8;
    /// Scratch for poll(): ~2 KB. A member, not a stack array, on purpose: the rs485 task runs
    /// on an 8 KB stack, and measured on the real binary poll()'s frame with this array on the
    /// stack plus the TRACE logging chain peaked at ~5.2 KB (64%), too close to a stack-canary
    /// boot loop. The driver lives on the heap and rs485Task owns the bus exclusively, so a
    /// member is safe.
    /// Value-initialised so the first poll cannot decode indeterminate memory. Later polls reuse
    /// whatever the previous one left, so stale words are kept out of a reading by
    /// readRegisters() refusing a reply shorter than requested and by applyProfile() walking
    /// only [0, validCount).
    BlockData blocks_[kMaxBlocks]{};
};

}  // namespace heliograph::profile
