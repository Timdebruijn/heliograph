// SPDX-License-Identifier: MIT
//
// Register-map tables — the vendor knowledge, held as data so a new inverter family is a new
// table rather than a new driver.
//
// Platform independent: no Arduino/ESP-IDF, so the register→canonical mapping is host-tested.
// The IO (Modbus transactions) lives in modbus_profile_driver.cpp.
//
// The tables themselves are NOT hand-written: they are generated at build time from the TOML
// device profiles in profiles/<vendor>/ (tools/gen_profiles.py → profiles_generated.cpp).
// Adding a model is a TOML file, not C++ — see docs/adding-a-device.md.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "device/capability.h"
#include "device/measurement.h"
#include "transport/serial_profile.h"

namespace heliograph::profile {

enum class RegSpace : uint8_t { Input, Holding };

/// Which part of a 16-bit register a mapping reads. Whole is the default, a row without the key;
/// Low and High are for a device that puts two small readings in one word.
enum class RegByte : uint8_t { Whole, Low, High };

/// How far a register map has been proven. The same rungs as DriverSupportLevel, but a separate
/// type because a profile is not a driver.
enum class ProfileStatus : uint8_t {
    /// Transcribed from a vendor document or a mature open-source map. Never met the device.
    Experimental,
    /// Confirmed against real hardware, not yet run long enough to trust unattended.
    Beta,
    /// Validated and soak-tested.
    Stable,
    /// Superseded or known wrong. Kept so a stored configuration still resolves to something
    /// rather than silently falling back to another family's map.
    Deprecated,
};

/// "experimental" / "beta" / "stable" / "deprecated". Stable strings: they reach REST clients.
const char* profileStatusName(ProfileStatus status);

/// One register (or register pair) and the canonical measurement it feeds.
struct RegisterMapping {
    const char*     measurementId;
    MeasurementType type;
    Unit            unit;
    const char*     displayName;
    RegSpace        space;
    uint16_t        address;     ///< first register
    uint8_t         words;       ///< 1 = 16-bit, 2 = 32-bit (high word first)
    double          scale;       ///< raw * scale + offset = value
    bool            isSigned;    ///< interpret the raw integer as two's-complement
    /// Added to the scaled value. Zero for almost every register; several vendors store
    /// temperature biased so it never goes negative on the wire, reporting 1000 for 0 °C.
    double offset = 0.0;
    /// True when a 32-bit value stores its LOW word at the lower address. Ignored for `words == 1`.
    /// Nearly every Modbus inverter is high-word-first, hence the default. Getting this wrong is
    /// not a rounding error: a 2 kW reading decodes as roughly 34 megawatts, and the reverse
    /// decodes as zero.
    bool lowWordFirst = false;
    /// A raw value that means "this reading is not available", or absent when the device has no
    /// such convention. Compared against the assembled raw BEFORE sign extension, so a profile
    /// writes the bit pattern its documentation gives (0xFFFF, 0x7FFF, 0xFFFFFFFF...).
    ///
    /// Some vendors answer an unavailable channel with a sentinel rather than an exception or
    /// a zero. Without this it decodes as a reading: an inverter asleep at night would publish
    /// 3276.7 °C.
    ///
    /// A matching register is left UNDECLARED, exactly as an unread block is: unknown is never
    /// zero.
    bool     hasInvalid = false;
    uint32_t invalidRaw = 0;
    /// One bit of a 16-bit flag register, or -1 for a whole-register value. When set, the
    /// reading is (raw >> bit) & 1 and nothing else applies: scale, offset, sign and sentinel are
    /// refused on such a row by the generator.
    int8_t bit = -1;
    /// One byte of a 16-bit register, for a word that holds two readings, such as a charge level
    /// in one half and a health figure in the other. Decoded as a whole word the two run
    /// together: 0x6450 is 25680, not 80 and 100.
    ///
    /// The byte takes the place of the raw value, so scale, offset and the sentinel all apply to
    /// it and `invalidRaw` is a byte value. The generator allows it on an unsigned single
    /// register only, and never together with `bit`.
    RegByte byte = RegByte::Whole;
};

/// A contiguous register range to read in one Modbus transaction. Kept small and explicit so a
/// profile never asks for more than the 125-register limit or reads registers it does not use.
struct RegBlock {
    RegSpace space;
    uint16_t start;
    uint16_t count;
    /// A block read only to answer a bring-up question, mapping nothing. Its silence is a fact
    /// about the register map, not about the wire, so it must not move the RS485 bus counters
    /// (a range this model does not implement would otherwise count a timeout on every poll).
    bool probe = false;
};

/// A writable numeric setpoint register, declared in a profile's [[write]] section.
///
/// A profile row alone must never make a device writable. `verified` must also be true --
/// hardware-confirmed on a real device, per row -- or the device must opt in with
/// allow_unverified_writes, so the table can hold register research that has been recorded and
/// reviewed but not yet proven. No profile in the tree sets `verified` today.
///
/// execute() writes one holding register over FC06 and checks the device's echo. What it cannot
/// do (32-bit setpoints, FC16, part-register modes) is in docs/device-profiles/write-path.md,
/// together with why.
struct WriteMapping {
    InverterCommandType command;      ///< canonical numeric setpoint this register implements
    const char*         displayName;
    RegSpace            space;        ///< always Holding (validated; input regs are read-only)
    uint16_t            address;      ///< first register
    uint8_t             words;        ///< 1 = 16-bit, 2 = 32-bit (high word first)
    bool                useWriteMultiple;  ///< FC 0x10 even for one word (some firmwares demand it)
    double              scale;        ///< raw = value / scale
    double              minimum;      ///< canonical units, enforced by dispatcher and driver
    double              maximum;
    double              step;
    Unit                unit;
    bool                verified;     ///< confirmed on hardware; else dormant unless opted in
    /// The selectable modes, for a row whose command carries an enum rather than a number
    /// (a battery work mode, an EMS mode). Null and zero for a numeric setpoint. Points at
    /// compile-time data in profiles_generated.cpp, so handing the pointer out through
    /// EnumCapability is safe.
    ///
    /// Whole registers only. Several vendors pack a mode into part of a register alongside
    /// unrelated flags, and setting that needs read-modify-write: FC06 writes all sixteen bits,
    /// so a masked field would silently clear its neighbours. The generator rejects such a row
    /// rather than emitting one that damages settings nobody asked it to touch.
    const EnumOption* options     = nullptr;
    size_t            optionCount = 0;
    /// The profile also READS this setpoint back, as the command's canonical measurement
    /// (gen_profiles.py's READBACK table). A control that cannot be read back cannot be verified
    /// and cannot be shown accurately in Home Assistant, so the driver does not serve a row
    /// without one, opt-in or not, and the generator refuses `verified = true` on one. Computed
    /// by the generator, never hand-set in a profile.
    bool hasReadback = false;
};

/// The register that says what the inverter is doing, and what each of its values means, from a
/// profile's [status_register] section. A value the table does not list is reported as
/// "Unknown (<n>)", never guessed at.
struct StatusRegister {
    RegSpace          space;
    uint16_t          address;
    const EnumOption* names;  ///< code -> text, compile-time data in profiles_generated.cpp
    size_t            nameCount;
};

/// Where a device keeps its own Modbus address, from a profile's [bus_address] section. Not a
/// WriteMapping: it is not a setpoint, no output may send it, and it moves the device out from
/// under the driver that is polling it. Only app/bus_address_runner uses it.
struct BusAddressRegister {
    uint16_t address;      ///< holding register, written with FC06
    uint16_t serialStart;  ///< holding registers with the serial number, two ASCII characters each
    uint16_t serialCount;
    bool     verified;     ///< confirmed on hardware; else the caller must accept that it is not
};

struct DeviceProfile {
    const char* id;           ///< stable, e.g. "sph"
    const char* displayName;  ///< e.g. "SPH (3-6 kW)"
    /// The vendor this map belongs to, declared per profile rather than per driver: one driver
    /// serves many brands, so this is the only place that can answer "what is it".
    /// Reported as the device identity, which is what Home Assistant shows.
    const char* manufacturer;
    bool        hasBattery;
    uint8_t     phaseCount;
    uint8_t     mpptCount;

    const RegBlock*        blocks;
    size_t                 blockCount;
    const RegisterMapping* mappings;
    size_t                 mappingCount;

    const WriteMapping* writes     = nullptr;  ///< served only per the driver's writeFor()
    size_t              writeCount = 0;
    bool                supportsRtu = true;
    bool                supportsTcp = false;  ///< declared for future TCP transport; no consumer yet
    uint16_t            tcpPort     = 0;
    /// Line settings this family actually ships with, when the profile declares them.
    /// Overrides the driver descriptor's generic candidates once discovery consumes it.
    bool          hasSerial = false;
    SerialProfile serial{};
    /// Least time between two requests on the bus, for a family whose protocol document asks for
    /// one. 0 = none. See modbus::ReadTiming::minRequestIntervalMs.
    uint32_t minRequestIntervalMs = 0;

    /// How far THIS MAP has been proven, which is not how far the driver has been proven: one
    /// driver reads every table, so its DriverSupportLevel can only describe the least-proven
    /// profile in the build.
    ///
    /// Defaults to Experimental, the lowest rung, so a profile that forgets to declare it
    /// understates what we know rather than overstating it.
    ProfileStatus status = ProfileStatus::Experimental;

    /// Null when the profile maps no status register: the device then reports no status at all
    /// rather than a default one.
    const StatusRegister* statusRegister = nullptr;

    /// Null when the profile does not say how to change the device's address.
    const BusAddressRegister* busAddress = nullptr;
};

/// Looks up a profile by its stable id (e.g. "sph"). Returns nullptr when unknown, so a
/// config typo is a loud warning with a fallback rather than a silent wrong map.
/// Implemented in profiles_generated.cpp (build-time generated from profiles/growatt/).
const DeviceProfile* findProfile(const char* id);

/// The profile marked `default = true` in its TOML file — used when the `profile` driver
/// option is not set. Implemented in profiles_generated.cpp.
const DeviceProfile& defaultProfile();

/// Enumerates the compiled-in profiles, so the descriptor can offer them as the option's
/// allowed values instead of accepting free-form text: a typo that fell back to the default
/// would silently apply another family's register map, with readings that look plausible and
/// are wrong. Both implemented in profiles_generated.cpp.
size_t                profileCount();
const DeviceProfile& profileAt(size_t index);

/// Raw register data read back from the device, one entry per block.
struct BlockData {
    RegSpace space;
    uint16_t start;
    uint16_t count;
    uint16_t values[125];  ///< max registers per Modbus read
};

/// Looks up a single raw register across the read blocks. False when no block covers it, so a
/// mapping that points outside the declared blocks is caught rather than reading zero.
bool findRegister(const BlockData* blocks, size_t blockCount, RegSpace space, uint16_t address,
                  uint16_t& out);

/// Fills `measurements` from the raw blocks according to `profile`. Pure and host-tested: a
/// register whose block was not read is left undeclared, never published as zero. `ts` is the
/// poll timestamp stamped on each reading.
void applyProfile(const DeviceProfile& profile, const BlockData* blocks, size_t blockCount,
                  MeasurementSet& measurements, uint64_t ts);

/// Reads the profile's status register from this poll's blocks. False when the profile has none
/// or its block was not read this poll; the caller then publishes no status, because a code
/// carried over from an earlier poll would describe a moment that has passed.
bool decodeStatus(const DeviceProfile& profile, const BlockData* blocks, size_t blockCount,
                  uint16_t& code, std::string& text);

}  // namespace heliograph::profile
