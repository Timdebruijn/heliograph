// SPDX-License-Identifier: MIT
// See modbus_profile_driver.h for provenance.

#include "modbus_profile_driver.h"

#include <cstdio>
#include <cstring>

#include "diagnostics/logger.h"
#include "drivers/modbus_profile/register_dump.h"
#include "protocols/modbus/modbus_client.h"
#include "protocols/modbus/modbus_rtu.h"

namespace heliograph::profile {
namespace {

constexpr uint32_t kResponseTimeoutMs = 1000;
/// Wall-clock ceiling on one block read. A Modbus reply arrives in milliseconds once it
/// starts; 3 s bounds a trickle that never completes while leaving generous slack.
constexpr uint32_t kTransactionDeadlineMs = 3000;

/// TRACE-dumps a raw register block, ~8 registers per line, prefixed with the absolute
/// register number. This is the bring-up tool: reading these against the inverter display is
/// how the correct addresses and scaling are found.
void traceBlock(uint8_t unitId, RegSpace space, uint16_t start, uint16_t count,
                const uint16_t* values) {
    if (!log::enabled(LogLevel::Trace)) {
        return;
    }
    constexpr uint16_t perLine = 8;
    for (uint16_t i = 0; i < count; i += perLine) {
        const size_t remaining = static_cast<size_t>(count - i);
        const size_t n         = remaining < perLine ? remaining : perLine;
        // 128 leaves room to spare: the prefix is at most 27 characters and eight registers add
        // 40. formatRegisterLine() is bounded by the size it is given, not by that arithmetic.
        char line[128];
        formatRegisterLine(line, sizeof(line), unitId, space, static_cast<uint16_t>(start + i),
                           values + i, n);
        log::trace("%s", line);
    }
}

}  // namespace

ProfileOptions optionsFrom(const heliograph::DriverOptions& values) {
    ProfileOptions o;
    // Range comes from the descriptor's own DriverOption, not from a literal repeated here.
    long unit = 0;
    if (descriptor().numericOption(values, "unit_id", unit)) {
        o.unitId = static_cast<uint8_t>(unit);
    } else {
        // Falling back silently would poll the wrong slave with no clue why it is silent.
        log::warn("MODBUS unit_id '%s' invalid, using %u",
                  descriptor().optionOr(values, "unit_id").c_str(),
                  static_cast<unsigned>(o.unitId));
    }
    const std::string profileId = descriptor().optionOr(values, "profile");
    if (!profileId.empty()) {
        if (const DeviceProfile* p = findProfile(profileId.c_str())) {
            o.profile = p;
        } else {
            // Same reasoning as unit_id above: a typo must not silently poll with the wrong
            // register map -- fall back loudly.
            log::warn("MODBUS profile '%s' unknown, using '%s'", profileId.c_str(),
                      defaultProfile().id);
        }
    }
    o.allowUnverifiedWrites = allowsUnverifiedWrites(descriptor(), values);
    return o;
}

ModbusProfileDriver::ModbusProfileDriver(Transport& transport, ProfileOptions options)
    : transport_(&transport), options_(options) {}

const DriverDescriptor& ModbusProfileDriver::descriptor() const { return profile::descriptor(); }

bool ModbusProfileDriver::begin(Transport& transport) {
    transport_ = &transport;
    // Configure the line for this protocol. Without this, a boot that goes straight into this
    // driver polls an unconfigured UART and hears silence forever; discovery hides that
    // because probing happens to configure the transport. The profile's declared [serial]
    // settings win when present; the descriptor's first recommended profile is the fallback.
    if (options_.profile->hasSerial) {
        return transport.configure(options_.profile->serial);
    }
    const auto& profiles = descriptor().recommendedSerialProfiles;
    return !profiles.empty() && transport.configure(profiles.front());
}

modbus::ReadOutcome ModbusProfileDriver::readBlock(RegSpace space, uint16_t start, uint16_t count,
                                                   uint16_t* out, bool probe) {
    if (transport_ == nullptr) {
        return {};  // TransportError
    }
    const uint8_t fn = space == RegSpace::Input ? modbus::kReadInputRegisters
                                                : modbus::kReadHoldingRegisters;

    // The exchange itself is protocol-generic (protocols/modbus/modbus_client, shared with
    // SunSpec); what stays here is which register space a block means and the TRACE dump.
    const modbus::ReadTiming timing{kTransactionDeadlineMs, kResponseTimeoutMs,
                                    options_.profile->minRequestIntervalMs};
    const auto outcome =
        modbus::readRegisters(*transport_, options_.unitId, fn, start, count, out, count, timing);
    // Per transaction, not per poll: this driver reads several blocks and reports Ok as soon as
    // one decodes, so a poll verdict would hide a bus that corrupts most of its frames.
    //
    // A probe block is exempt: asking whether a model implements a range is the firmware's own
    // question, and an inverter may answer with silence rather than an exception. Counting that
    // as a bus timeout would put a permanent slope on a healthy install's metric.
    if (!probe) {
        tallyModbusRead(busErrors_, outcome.status);
    }

    if (outcome.status == modbus::ReadStatus::Ok) {
        traceBlock(options_.unitId, space, start, count, out);
    }
    return outcome;
}

PollResult ModbusProfileDriver::poll(DeviceState& state) {
    if (transport_ == nullptr) {
        return PollResult::TransportError;
    }
    const DeviceProfile& profile = *options_.profile;

    size_t validCount  = 0;
    bool   sawCrcError = false;  // bytes arrived corrupted -> the cable, not the configuration
    bool   sawResponse = false;  // device answered *something* (exception / bad frame) = alive
    bool   sawBadFrame = false;  // an intact frame that was not ours: addressing, not cabling

    // A block the device refuses (exception) or that arrives corrupt is skipped, not fatal:
    // a profile may deliberately probe ranges that may not exist on this firmware (e.g. the
    // 0-124 vs 3000 range question in profiles/growatt/mic_tl_x.toml). Only a device that
    // answers nothing is a real failure.
    for (size_t i = 0; i < profile.blockCount && validCount < kMaxBlocks; ++i) {
        const RegBlock& b    = profile.blocks[i];
        BlockData&      data = blocks_[validCount];
        data.space = b.space;
        data.start = b.start;
        data.count = b.count;
        const modbus::ReadOutcome r = readBlock(b.space, b.start, b.count, data.values, b.probe);
        switch (r.status) {
            case modbus::ReadStatus::Ok:
                ++validCount;
                break;
            case modbus::ReadStatus::Exception:
                sawResponse = true;
                log::warn("MODBUS unit %u block %u+%u refused (exception 0x%02X) -- skipped",
                          options_.unitId, b.start, b.count, r.exceptionCode);
                break;
            case modbus::ReadStatus::Crc:
                sawResponse = true;
                sawCrcError = true;
                log::warn("MODBUS unit %u block %u+%u failed checksum -- check ground, termination "
                          "and cable routing", options_.unitId, b.start, b.count);
                break;
            case modbus::ReadStatus::Protocol:
                sawResponse = true;
                sawBadFrame = true;
                log::warn("MODBUS unit %u block %u+%u unreadable (bad frame) -- skipped",
                          options_.unitId, b.start, b.count);
                break;
            case modbus::ReadStatus::Timeout:
                break;  // silence on this block; only total silence is a timeout verdict
            case modbus::ReadStatus::TransportError:
                return PollResult::TransportError;
        }
    }

    if (validCount == 0) {
        // Nothing usable. A checksum failure outranks everything else: it is the only outcome
        // that points at the cable, and it is what the alerting rule watches. Then a bad frame,
        // which proves the device is present and addressable.
        if (sawCrcError) {
            return PollResult::ChecksumError;
        }
        if (sawBadFrame) {
            return PollResult::InvalidFrame;
        }
        // Nothing but exceptions: the device is present, correctly addressed, and refusing
        // every range this profile asks for -- a wrong profile or unit id, not a wire fault, so
        // no bus counter moves either. SunSpec reports the same case the same way (failureFor()).
        if (sawResponse) {
            return PollResult::NotRegistered;
        }
        return PollResult::Timeout;
    }

    // At least one block is good -> safe to touch state.
    const uint64_t ts = state.lastPollAttemptMs;
    applyProfile(profile, blocks_, validCount, state.measurements, ts);

    InverterCapabilities caps;
    caps.phaseCount = profile.phaseCount;
    caps.mpptCount  = profile.mpptCount;
    caps.hasBattery = profile.hasBattery;
    if (profile.hasBattery) {
        caps.addRead(InverterCapability::ReadBatteryState);
    }
    caps.addRead(InverterCapability::ReadAcPower);
    caps.addRead(InverterCapability::ReadDcPower);
    if (profile.statusRegister != nullptr) {
        caps.addRead(InverterCapability::ReadStatus);  // what gives it a Home Assistant entity
    }
    state.capabilities = caps;

    state.identity = identity();  // already carries driverId (see identity())
    // Only what the profile's [status_register] table says. A profile without one reports no
    // status: naming a code space nobody documented would be inventing one.
    uint16_t    statusCode = 0;
    std::string statusText;
    state.statusCodeSupported = decodeStatus(profile, blocks_, validCount, statusCode, statusText);
    state.statusCode          = statusCode;
    state.statusText          = statusText;
    state.errorCodeSupported = false;
    state.errorCode          = 0;
    return PollResult::Ok;
}

ProbeResult ModbusProfileDriver::probe() {
    ProbeResult result;
    if (transport_ == nullptr) {
        return result;
    }
    // A single register read is enough to tell "a Modbus device answers at this unit id" from
    // silence. Read-only and cheap.
    const RegBlock& first = options_.profile->blocks[0];
    uint16_t        scratch[125];
    const modbus::ReadStatus r =
        readBlock(first.space, first.start, first.count < 8 ? first.count : 8, scratch).status;
    if (r == modbus::ReadStatus::Ok) {
        result.responded      = true;
        result.checksumValid  = true;
        result.confidenceScore += 40;
        result.evidence.push_back("Modbus device answered a register read with a valid CRC");
        // The SELECTED profile's vendor: a statement about what was configured, not about what
        // answered. Nothing in a Modbus register reply identifies a brand.
        result.detectedManufacturer = options_.profile->manufacturer;
    } else if (r == modbus::ReadStatus::Exception) {
        // It answered, just not for that range: still a Modbus device on this unit id.
        result.responded = true;
        result.confidenceScore += 20;
        result.evidence.push_back("Modbus device answered with an exception (wrong register?)");
    } else if (r == modbus::ReadStatus::Crc) {
        // Bytes DID come back, they just did not survive the CRC. Deliberately still
        // responded=false: the discovery engine stops sweeping serial profiles as soon as a
        // candidate responds, and a bad-CRC reply is normal at the wrong line speed, so claiming
        // a device here would abort the sweep before the right baud rate is tried. The evidence
        // text is shown to the user verbatim in the wizard.
        result.sawTraffic = true;
        result.evidence.push_back(
            "replies arrived but failed their checksum: wrong line speed, two devices sharing "
            "this address, or a noisy bus (check ground, termination and cable routing)");
    } else {
        result.evidence.push_back("no Modbus reply at this unit id and line speed");
    }
    return result;
}

DeviceIdentity ModbusProfileDriver::identity() const {
    DeviceIdentity id;
    id.manufacturer = options_.profile->manufacturer;
    id.model        = options_.profile->displayName;
    id.protocolName = "Modbus RTU";
    id.driverId     = descriptor().id;
    // The unit id distinguishes identical inverters on one bus, and is known before a byte goes
    // out. Without it they would all key the same state store.
    id.instanceKey  = std::to_string(options_.unitId);
    // No serial number: it stays empty rather than being invented.
    return id;
}

/// The write row for a command, or nullptr when this profile has none it can actually serve.
///
/// Four reasons to say no, all checked here so that capabilities() and execute() agree about
/// which commands exist. The dispatcher's own gates (read-only mode, inverter writes) sit in
/// front of this and are not checked here.
const WriteMapping* ModbusProfileDriver::writeFor(InverterCommandType type) const {
    for (size_t i = 0; i < options_.profile->writeCount; ++i) {
        const WriteMapping& w = options_.profile->writes[i];
        if (w.command != type) {
            continue;
        }
        // Unverified rows are documented research, not a control surface. A row goes live only
        // when it was confirmed on real hardware (write, read back, compare with the inverter's
        // own output) or, for that bench check itself, when the admin has opted this device in.
        if (!w.verified && !options_.allowUnverifiedWrites) {
            return nullptr;
        }
        // A setpoint nobody can read back is not served, opt-in or not: neither the bench check
        // nor Home Assistant can then tell what the device is actually doing.
        if (!w.hasReadback) {
            return nullptr;
        }
        // The Modbus client speaks FC06 only. A row needing FC16 (more than one register, or a
        // firmware that demands write-multiple for a single one) cannot be served.
        if (w.words != 1 || w.useWriteMultiple) {
            return nullptr;
        }
        // A mode row with no modes is not a control surface. The generator will not emit one;
        // this guards a hand-written table and an empty select in Home Assistant.
        if (commandTakesEnumValue(w.command) && w.optionCount == 0) {
            return nullptr;
        }
        return &w;
    }
    return nullptr;
}

InverterCapabilities ModbusProfileDriver::capabilities() const {
    InverterCapabilities caps;
    caps.phaseCount = options_.profile->phaseCount;
    caps.mpptCount  = options_.profile->mpptCount;
    caps.hasBattery = options_.profile->hasBattery;

    // Advertised from the same lookup execute() uses. A profile with only unverified rows
    // (and no opt-in) advertises nothing writable.
    for (size_t i = 0; i < options_.profile->writeCount; ++i) {
        const WriteMapping* w = writeFor(options_.profile->writes[i].command);
        if (w == nullptr) {
            continue;
        }
        caps.addWrite(requiredCapability(w->command));
        // Numeric or enum is decided by the command type, not by what the row carries: the same
        // rule parseCommandRequest and the dispatcher use.
        if (commandTakesEnumValue(w->command)) {
            EnumCapability& e = caps.enums[static_cast<size_t>(w->command)];
            e.supported       = true;
            e.writable        = true;
            e.options         = w->options;
            e.optionCount     = w->optionCount;
            continue;
        }
        NumericCapability& n = caps.numeric[static_cast<size_t>(w->command)];
        n.supported          = true;
        n.writable           = true;
        n.minimum            = w->minimum;
        n.maximum            = w->maximum;
        n.step               = w->step;
        n.unit               = w->unit;
    }
    return caps;
}

CommandResult ModbusProfileDriver::execute(const InverterCommand& command) {
    if (transport_ == nullptr) {
        return CommandResult::Unsupported;
    }
    const WriteMapping* w = writeFor(command.type);
    if (w == nullptr) {
        return CommandResult::Unsupported;
    }
    // What lands in the register, decided by the command's shape rather than by which fields the
    // caller filled in. Both branches re-check what the dispatcher already checked against
    // capabilities(): this enforces what the register accepts, and the two agree only because
    // both read the same row.
    uint16_t raw = 0;
    if (commandTakesEnumValue(command.type)) {
        if (!command.enumValue.has_value()) {
            return CommandResult::Rejected;
        }
        // Membership, and the option's own raw value -- never the selection index: a device
        // numbering its modes 0, 2, 3, 4 would otherwise be sent 1 for "Forced".
        const EnumOption* chosen = nullptr;
        for (size_t i = 0; i < w->optionCount; ++i) {
            if (w->options[i].value == *command.enumValue) {
                chosen = &w->options[i];
                break;
            }
        }
        if (chosen == nullptr) {
            return CommandResult::OutOfRange;
        }
        if (chosen->value < 0 || chosen->value > 0xFFFF) {
            return CommandResult::OutOfRange;
        }
        raw = static_cast<uint16_t>(chosen->value);
    } else {
        if (!command.numericValue.has_value()) {
            return CommandResult::Rejected;
        }
        const double value = *command.numericValue;
        // Written so a NaN fails it: `value < min || value > max` is false for NaN, which would
        // reach the uint16_t cast below (undefined behaviour). This holds on its own, whatever
        // the parser and dispatcher refuse.
        if (!(value >= w->minimum && value <= w->maximum)) {
            return CommandResult::OutOfRange;
        }
        const double scaled = value / w->scale;
        if (scaled < 0.0 || scaled > 65535.0) {
            return CommandResult::OutOfRange;
        }
        raw = static_cast<uint16_t>(scaled + 0.5);
    }

    // Skip a write the register already holds: many inverters keep such a limit in EEPROM, and
    // an automation re-sending the same value every minute would wear it out. Read live, not
    // from the last poll, which can be a cycle stale or overwritten by a second controller. A
    // failed read is no reason to refuse: the write still goes out and its echo is verified.
    uint16_t current = 0;
    if (readBlock(RegSpace::Holding, w->address, 1, &current, /*probe=*/false).status ==
            modbus::ReadStatus::Ok &&
        current == raw) {
        log::info("MODBUS unit %u register %u already holds %u, write skipped",
                  static_cast<unsigned>(options_.unitId), static_cast<unsigned>(w->address),
                  static_cast<unsigned>(raw));
        return CommandResult::Ok;
    }

    const modbus::TransactionOutcome outcome = modbus::writeSingleRegister(
        *transport_, options_.unitId, w->address, raw,
        modbus::ReadTiming{kTransactionDeadlineMs, kResponseTimeoutMs,
                           options_.profile->minRequestIntervalMs});
    switch (outcome.status) {
        case modbus::TransactionStatus::Ok:
            return CommandResult::Ok;
        case modbus::TransactionStatus::Exception:
            // The device understood and refused: a read-only register, a value it will not take,
            // or a mode that has to be unlocked first. The bus worked.
            return CommandResult::Rejected;
        case modbus::TransactionStatus::Timeout:
            // Its own result: silence points at wiring or a unit id, a driver fault at this code.
            return CommandResult::Timeout;
        default:
            // Crc, Protocol, TransportError. The write may or may not have landed (a CRC failure
            // on the echo means the device answered and we could not read it), so it is reported
            // as an error rather than guessed either way.
            return CommandResult::DriverError;
    }
}

}  // namespace heliograph::profile
