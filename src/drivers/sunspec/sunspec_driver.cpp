// SPDX-License-Identifier: MIT

#include "sunspec_driver.h"

#include <cstdio>
#include <cstdlib>

#include "diagnostics/logger.h"

namespace heliograph::sunspec {
namespace {

constexpr uint32_t kTransactionDeadlineMs = 3000;
constexpr uint32_t kResponseTimeoutMs     = 1000;

/// Header of a chain block: the model id and its length.
constexpr uint16_t kHeaderRegisters = 2;

/// Modbus caps a single read; a long model is fetched in chunks.
constexpr uint16_t kChunk = 100;

}  // namespace

modbus::ReadOutcome SunspecDriver::read(uint16_t address, uint16_t count, uint16_t* out,
                                        uint16_t capacity) {
    const modbus::ReadTiming timing{kTransactionDeadlineMs, kResponseTimeoutMs};
    // Holding registers: SunSpec's own convention.
    const auto outcome = modbus::readRegisters(*transport_, options_.unitId,
                                               modbus::kReadHoldingRegisters, address, count, out,
                                               capacity, timing);
    // Every read on the wire passes through here, so each transaction is tallied, not each
    // poll. A steady-state poll is one transaction on a device without model 123 and two on a
    // device with it (the chain walk is gated on walked_, and each model fits in one chunk);
    // the walk itself takes many.
    tallyModbusRead(busErrors_, outcome.status);
    return outcome;
}

// Translates a failed read into the poll outcome that describes it accurately, so a bad ground
// (CRC failures) shows up in the counter the alerting rules key on rather than as a Timeout.
static PollResult failureFor(modbus::ReadStatus status) {
    switch (status) {
        case modbus::ReadStatus::Crc:
            return PollResult::ChecksumError;
        case modbus::ReadStatus::Timeout:
            return PollResult::Timeout;
        case modbus::ReadStatus::TransportError:
            return PollResult::TransportError;
        case modbus::ReadStatus::Protocol:
            // An intact frame that was not ours: a neighbour on the multidrop bus answering, or
            // a short reply. Addressing or a device quirk -- the structurally invalid frames of
            // docs/prometheus.md, and what the profile driver reports for the same status.
            return PollResult::InvalidFrame;
        case modbus::ReadStatus::Exception:
        case modbus::ReadStatus::Ok:
            break;
    }
    // An exception means the device is present, addressed correctly, and refusing this range.
    // Nothing is wrong with the wire and no frame was malformed, so neither error counter
    // should move.
    return PollResult::NotRegistered;
}

bool SunspecDriver::walkChain(PollResult& outFailure) {
    chain_.clear();
    inverterEntry_ = nullptr;
    commonEntry_   = nullptr;
    controlsEntry_ = nullptr;
    // Dropped with the chain: a re-walk happens because the device stopped answering mid-chain,
    // and one that came back with a different layout must not be written into using bounds
    // read from the old one.
    controlsRead_  = false;
    controls_      = ControlsReadings{};
    walked_        = false;

    uint16_t   marker[2] = {};
    const auto markerRead = read(options_.baseAddress, 2, marker, 2);
    if (markerRead.status != modbus::ReadStatus::Ok) {
        outFailure = failureFor(markerRead.status);
        return false;
    }
    if (marker[0] != kMarkerHigh || marker[1] != kMarkerLow) {
        log::debug("SUNSPEC no marker at %u (read %04X %04X)", options_.baseAddress, marker[0],
                   marker[1]);
        // A healthy device that simply is not SunSpec; Timeout would accuse the wiring.
        outFailure = PollResult::NotRegistered;
        return false;
    }

    uint16_t cursor = static_cast<uint16_t>(options_.baseAddress + 2);
    // Why the walk stopped, for the case where it stopped before mapping anything at all.
    // Silence there is a device that answered the marker and then went quiet; a CRC failure is
    // a bad wire; an exception is a device refusing the range.
    modbus::ReadStatus stoppedBecause = modbus::ReadStatus::Timeout;
    for (size_t i = 0; i < kMaxChainEntries; ++i) {
        uint16_t   header[2]  = {};
        const auto headerRead = read(cursor, kHeaderRegisters, header, 2);
        if (headerRead.status != modbus::ReadStatus::Ok) {
            // A chain that stops answering is not a broken device: several vendors simply do
            // not serve the terminator. Keep whatever was mapped so far -- but remember why,
            // because if nothing was mapped this is the only clue we will have.
            stoppedBecause = headerRead.status;
            break;
        }
        if (header[0] == kEndOfChain) {
            break;
        }
        ChainEntry entry;
        entry.modelId = header[0];
        entry.length  = header[1];
        entry.address = cursor;
        chain_.push_back(entry);
        // No pointers taken here: every push_back can reallocate. They are resolved once below,
        // after the vector has stopped growing.

        const uint32_t next =
            static_cast<uint32_t>(cursor) + kHeaderRegisters + static_cast<uint32_t>(entry.length);
        if (next > 0xFFFF) {
            break;  // a length that walks off the address space: stop, keep what we have
        }
        cursor = static_cast<uint16_t>(next);
    }

    if (chain_.empty()) {
        // The marker was there but not one model could be read: report why the walk stopped.
        outFailure = failureFor(stoppedBecause);
        return false;
    }
    // Resolved now that the vector is final and cannot reallocate under these pointers.
    for (const auto& e : chain_) {
        if (commonEntry_ == nullptr && e.modelId == kModelCommon) {
            commonEntry_ = &e;
        }
        if (inverterEntry_ == nullptr && isInverterModel(e.modelId)) {
            inverterEntry_ = &e;
        }
        if (controlsEntry_ == nullptr && e.modelId == kModelControls) {
            // Only accept a block long enough to hold the points that will be written: the
            // enable point sits at offset 9 and the scale factor at 23, so a truncated block
            // would put a control write into whatever follows it.
            if (static_cast<size_t>(kHeaderRegisters + e.length) >= controls::kMinRegisters) {
                controlsEntry_ = &e;
            } else {
                log::warn("SUNSPEC model 123 at %u is %u registers, needs %u -- controls ignored",
                          e.address, static_cast<unsigned>(kHeaderRegisters + e.length),
                          static_cast<unsigned>(controls::kMinRegisters));
            }
        }
    }

    // Identity is read here rather than only in probe(): a driver selected by hand never gets
    // probed, and the device would then stay nameless in the UI and in Home Assistant for the
    // whole session even though the information was one read away.
    if (commonEntry_ != nullptr) {
        size_t         count = 0;
        CommonIdentity id;
        PollResult     ignored = PollResult::Timeout;  // identity is best-effort here
        if (readModel(*commonEntry_, count, ignored) &&
            decodeCommon(modelRegs_.data(), count, id)) {
            identity_.manufacturer    = id.manufacturer;
            identity_.model           = id.model;
            identity_.serialNumber    = id.serial;
            identity_.firmwareVersion = id.version;
        }
    }

    // The full inventory, at INFO: this is the line someone pastes into an issue when their
    // device is not supported, and it is what says which models to implement next.
    std::string models;
    for (const auto& e : chain_) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%s%u", models.empty() ? "" : ", ", e.modelId);
        models += buf;
    }
    log::info("SUNSPEC chain at %u: %u model(s): %s", options_.baseAddress,
              static_cast<unsigned>(chain_.size()), models.c_str());

    walked_ = true;
    return true;
}

bool SunspecDriver::readModel(const ChainEntry& entry, size_t& outCount,
                              PollResult& outFailure) {
    static_assert(kMaxModelRegisters >= common::kMinRegisters &&
                      kMaxModelRegisters >= inverter::kMinRegisters &&
                      kMaxModelRegisters >= controls::kMinRegisters,
                  "the model buffer must hold every model a decoder reads");
    static_assert(kMaxModelRegisters <= 0xFFFF, "total below is a uint16");
    // uint32 for the sum, like walkChain(): entry.length comes straight off the bus, and a
    // device reporting 65534 would wrap a uint16 sum to 0 and turn the read into a no-op.
    const uint32_t span = static_cast<uint32_t>(kHeaderRegisters) + entry.length;
    if (span > 0xFFFF) {
        return false;
    }
    const uint16_t total =
        static_cast<uint16_t>(span < kMaxModelRegisters ? span : kMaxModelRegisters);
    uint16_t* const out = modelRegs_.data();
    modelRegs_.fill(0);
    uint16_t done = 0;
    while (done < total) {
        const uint16_t want = static_cast<uint16_t>((total - done) > kChunk ? kChunk : total - done);
        const auto     r    = read(static_cast<uint16_t>(entry.address + done), want,
                                   out + done, want);
        if (r.status != modbus::ReadStatus::Ok) {
            outFailure = failureFor(r.status);
            return false;
        }
        done = static_cast<uint16_t>(done + want);
    }
    outCount = total;
    return true;
}

const DriverDescriptor& SunspecDriver::descriptor() const { return sunspec::descriptor(); }

bool SunspecDriver::begin(Transport& transport) {
    transport_ = &transport;
    chain_.clear();
    walked_                = false;
    controlsEntry_         = nullptr;
    controlsRead_          = false;
    controls_              = ControlsReadings{};
    identity_              = DeviceIdentity{};
    identity_.driverId     = descriptor().id;
    identity_.instanceKey  = std::to_string(options_.unitId);
    identity_.protocolName = descriptor().protocol;

    // Configure the line: without this, a boot that goes straight into this driver polls an
    // unconfigured UART and hears silence forever (discovery hides that, because probing
    // configures the transport). SunSpec mandates no line speed, so the descriptor's first
    // recommendation is the default.
    const auto& profiles = descriptor().recommendedSerialProfiles;
    return !profiles.empty() && transport.configure(profiles.front());
}

ProbeResult SunspecDriver::probe() {
    ProbeResult result;
    PollResult  ignored = PollResult::Timeout;  // probing only cares whether it worked
    if (transport_ == nullptr || !walkChain(ignored)) {
        return result;
    }
    result.responded     = true;
    result.checksumValid = true;  // Modbus CRC was verified for every read that got here

    char note[96];
    std::snprintf(note, sizeof(note), "SunSpec marker at %u, %u model(s) advertised",
                  options_.baseAddress, static_cast<unsigned>(chain_.size()));
    result.evidence.emplace_back(note);

    // walkChain() already read the common model into identity_; reuse it rather than spending
    // a second round trip on the same registers.
    if (!identity_.manufacturer.empty() || !identity_.serialNumber.empty()) {
        result.detectedManufacturer = identity_.manufacturer;
        result.detectedModel        = identity_.model;
        result.serialNumber         = identity_.serialNumber;
        result.firmwareVersion      = identity_.firmwareVersion;
        result.evidence.emplace_back("common model (1) identified the device");
    }

    if (inverterEntry_ != nullptr) {
        char m[64];
        std::snprintf(m, sizeof(m), "inverter model %u present", inverterEntry_->modelId);
        result.evidence.emplace_back(m);
        // The marker plus a usable inverter model is about as unambiguous as identification
        // gets on a Modbus bus: no other protocol here answers with "SunS".
        result.confidenceScore = 95;
    } else {
        result.evidence.emplace_back(
            "no inverter model (101/102/103) on the chain -- device not readable by this driver");
        result.confidenceScore = 40;
    }
    return result;
}

PollResult SunspecDriver::poll(DeviceState& state) {
    if (transport_ == nullptr) {
        return PollResult::TransportError;
    }
    PollResult failure = PollResult::Timeout;
    if (!walked_ && !walkChain(failure)) {
        return failure;
    }
    if (inverterEntry_ == nullptr) {
        // Mapped fine, but carries no model this driver reads -- a battery-only device, say.
        // Deliberately NOT InvalidFrame: that counter means "bytes arrived corrupted" and
        // feeds the alerting rule that tells someone to go check their ground and
        // termination. Nothing is wrong with this bus, so it must not say so.
        return PollResult::NotRegistered;
    }

    size_t count = 0;
    if (!readModel(*inverterEntry_, count, failure)) {
        // Force a fresh walk next time: a device that stopped answering mid-chain may have
        // rebooted into a different layout.
        walked_ = false;
        return failure;
    }

    InverterReadings r;
    if (!decodeInverter(modelRegs_.data(), count, r)) {
        // Counted here, not in read(): every read succeeded with a valid CRC, so the tally in
        // read() saw nothing wrong. The frame is intact but not one this driver can use, which
        // is what invalidFrames means (the PMU drivers count their decode failures the same way).
        // walked_ is not reset here, so a device that keeps sending this frame keeps failing
        // every poll; this counter is what makes that visible.
        ++busErrors_.invalidFrames;
        return PollResult::InvalidFrame;
    }

    auto&          m  = state.measurements;
    const uint64_t ts = transport_->nowMs();

    // Declare before setting: set() ignores an id that was never declared. Declared on every
    // poll rather than once at begin(), and a point the device does not implement still gets
    // its channel, left without a reading, so outputs can say "supported but no value".
    m.declare(measurement_id::kAcPowerTotal, MeasurementType::Power, Unit::Watt, "AC Power");
    m.declare(measurement_id::kAcL1Voltage, MeasurementType::Voltage, Unit::Volt, "AC Voltage");
    m.declare(measurement_id::kAcL1Current, MeasurementType::Current, Unit::Ampere, "AC Current");
    m.declare(measurement_id::kAcFrequency, MeasurementType::Frequency, Unit::Hertz,
              "Grid Frequency");
    m.declare(measurement_id::kEnergyTotal, MeasurementType::Energy, Unit::KilowattHour,
              "Total Energy");
    m.declare(measurement_id::kDcPowerTotal, MeasurementType::Power, Unit::Watt, "DC Power");
    m.declare(measurement_id::kTemperature, MeasurementType::Temperature, Unit::Celsius,
              "Temperature");

    if (r.hasAcPower) {
        m.set(measurement_id::kAcPowerTotal, r.acPowerW, ts);
    }
    if (r.hasAcVoltage) {
        m.set(measurement_id::kAcL1Voltage, r.acVoltageV, ts);
    }
    if (r.hasAcCurrent) {
        m.set(measurement_id::kAcL1Current, r.acCurrentA, ts);
    }
    if (r.hasFrequency) {
        m.set(measurement_id::kAcFrequency, r.frequencyHz, ts);
    }
    if (r.hasEnergyTotal) {
        m.set(measurement_id::kEnergyTotal, r.energyTotalKwh, ts);
    }
    if (r.hasDcPower) {
        m.set(measurement_id::kDcPowerTotal, r.dcPowerW, ts);
    }
    if (r.hasTemperature) {
        m.set(measurement_id::kTemperature, r.temperatureC, ts);
    }
    if (r.hasState) {
        state.statusCode          = r.state;
        state.statusCodeSupported = true;
    }

    // Read on every poll, not once: another controller, the installer's app or the inverter's
    // own revert timer (defined by model 123) can change the limit. This is the read-back that
    // shows what the device holds, as opposed to what we last wrote.
    if (controlsEntry_ != nullptr && refreshControls()) {
        m.declare(measurement_id::kActivePowerLimitPct, MeasurementType::Ratio, Unit::Percent,
                  "Active Power Limit");
        // Both channels, because either alone misleads: a stored limit of 50% that is switched
        // off means the inverter is not limited at all, and "enabled" without the value does
        // not say limited to what.
        m.declare(measurement_id::kActivePowerLimitEnabled, MeasurementType::Generic, Unit::None,
                  "Active Power Limit Enabled");
        if (controls_.hasPowerLimit) {
            m.set(measurement_id::kActivePowerLimitPct, controls_.powerLimitPct, ts);
        }
        if (controls_.hasLimitEnabled) {
            m.set(measurement_id::kActivePowerLimitEnabled, controls_.limitEnabled ? 1.0 : 0.0,
                  ts);
        }
    }
    return PollResult::Ok;
}

bool SunspecDriver::refreshControls() {
    if (controlsEntry_ == nullptr) {
        return false;
    }
    size_t     count   = 0;
    PollResult ignored = PollResult::Timeout;
    // Best-effort, like the identity read: a controls block that does not answer must not fail
    // a poll whose inverter readings arrived intact.
    const bool ok = readModel(*controlsEntry_, count, ignored);
    ControlsReadings fresh;
    if (ok && decodeControls(modelRegs_.data(), count, fresh)) {
        controls_     = fresh;
        controlsRead_ = true;
        return true;
    }

    // Give up on a device that advertises the model and has NEVER served it -- but keep
    // retrying one that has.
    //
    // Otherwise such a device costs a failed transaction on every poll: the full response
    // timeout added to each cycle, and every failure tallied into the bus error counters while
    // the poll still reports Ok. A device that has answered before has a real control surface,
    // and a glitch is worth riding out.
    if (!controlsRead_) {
        log::warn("SUNSPEC model 123 at %u advertised but unreadable -- controls disabled",
                  controlsEntry_->address);
        controlsEntry_ = nullptr;
    }
    return false;
}


InverterCapabilities SunspecDriver::capabilities() const {
    // Declared from what the decoder can actually produce, not from what SunSpec defines:
    // a device that publishes none of these still advertises the capability, but every
    // measurement stays absent.
    InverterCapabilities c;
    c.addRead(InverterCapability::ReadAcPower);
    c.addRead(InverterCapability::ReadAcVoltage);
    c.addRead(InverterCapability::ReadAcCurrent);
    c.addRead(InverterCapability::ReadGridFrequency);
    c.addRead(InverterCapability::ReadDcPower);
    c.addRead(InverterCapability::ReadEnergyTotal);
    c.addRead(InverterCapability::ReadTemperature);

    // Write capabilities are the device's, not this driver's. They appear only once model 123
    // has actually been READ, not merely advertised on the chain, because the bounds come from
    // the scale factor inside it; before that there would be a control surface with invented
    // limits.
    //
    // And only for a device the admin has opted in: see SunspecOptions::allowUnverifiedWrites.
    if (!controlsRead_ || !options_.allowUnverifiedWrites) {
        return c;
    }
    const LimitBounds bounds = limitBounds(controls_.limitScale);
    if (bounds.usable) {
        c.addRead(InverterCapability::SetActivePowerLimit);
        c.addWrite(InverterCapability::SetActivePowerLimit);
        auto& n    = c.numeric[static_cast<size_t>(InverterCommandType::SetActivePowerLimitPercent)];
        n.supported = true;
        n.writable  = true;
        n.minimum   = bounds.minimum;
        n.maximum   = bounds.maximum;
        n.step      = bounds.step;
        n.unit      = Unit::Percent;
    }
    // Conn is a separate point with its own sentinel: a device may implement the limit and not
    // the disconnect, or the other way round, so they are advertised independently rather than
    // as one "controls" capability.
    if (controls_.hasConnection) {
        c.addRead(InverterCapability::StartStop);
        c.addWrite(InverterCapability::StartStop);
    }
    return c;
}

CommandResult SunspecDriver::writeControl(size_t pointOffset, uint16_t value) {
    if (transport_ == nullptr || controlsEntry_ == nullptr) {
        return CommandResult::Unsupported;
    }
    const uint16_t address = static_cast<uint16_t>(controlsEntry_->address + pointOffset);
    const auto     outcome =
        modbus::writeSingleRegister(*transport_, options_.unitId, address, value);
    switch (outcome.status) {
        case modbus::TransactionStatus::Ok:
            return CommandResult::Ok;
        case modbus::TransactionStatus::Exception:
            // The device answered and refused. Distinct from a bus failure: the write reached
            // it, so retrying the same value will be refused again.
            log::warn("SUNSPEC write %u = %u refused, exception %u", address, value,
                      static_cast<unsigned>(outcome.exceptionCode));
            return CommandResult::Rejected;
        case modbus::TransactionStatus::Crc:
            ++busErrors_.checksumErrors;
            return CommandResult::DriverError;
        case modbus::TransactionStatus::Timeout:
            ++busErrors_.timeouts;
            return CommandResult::Timeout;
        default:
            // Protocol / TransportError. Includes the echo not matching what was sent, which is
            // the one failure a write has and a read does not.
            ++busErrors_.invalidFrames;
            log::warn("SUNSPEC write %u = %u was not confirmed", address, value);
            return CommandResult::DriverError;
    }
}

CommandResult SunspecDriver::execute(const InverterCommand& command) {
    // The dispatcher checks the capabilities() set above, which is empty unless this device
    // published a readable model 123 and opted in. These are the driver's own checks, for a
    // caller that reached execute() another way. The opt-in alone is not enough: the limit and
    // Conn are advertised independently.
    if (controlsEntry_ == nullptr || !controlsRead_ || !options_.allowUnverifiedWrites) {
        return CommandResult::Unsupported;
    }
    if (!capabilities().canWrite(requiredCapability(command.type))) {
        return CommandResult::Unsupported;
    }

    switch (command.type) {
        case InverterCommandType::SetActivePowerLimitPercent: {
            if (!command.numericValue.has_value()) {
                return CommandResult::Rejected;
            }
            uint16_t raw = 0;
            if (!encodePowerLimitPct(*command.numericValue, controls_.limitScale, raw)) {
                // Refused rather than clamped: a caller that asked for 150% has made a mistake,
                // and running at 100% instead would hide it behind a successful command.
                return CommandResult::OutOfRange;
            }
            // Skip a limit the device already holds AND has armed: many keep it in EEPROM, and an
            // automation re-sending the same value every minute would wear it. Read live
            // (WMaxLimPct..WMaxLim_Ena, one transaction), not from the last poll. A failed read
            // is no reason to refuse: the writes go out and their echoes are checked.
            constexpr size_t kSpan = controls::kWMaxLim_Ena - controls::kWMaxLimPct + 1;
            uint16_t         now[kSpan] = {};
            const auto       at =
                static_cast<uint16_t>(controlsEntry_->address + controls::kWMaxLimPct);
            if (read(at, kSpan, now, kSpan).status == modbus::ReadStatus::Ok && now[0] == raw &&
                now[kSpan - 1] == controls::kEnabled) {
                log::info("SUNSPEC limit already %u and enabled, write skipped",
                          static_cast<unsigned>(raw));
                return CommandResult::Ok;
            }
            // Value first, enable second: the other order arms whatever limit the register held
            // (possibly the 0% a device ships with) for as long as the two writes are apart.
            const CommandResult set = writeControl(controls::kWMaxLimPct, raw);
            if (set != CommandResult::Ok) {
                return set;
            }
            return writeControl(controls::kWMaxLim_Ena, controls::kEnabled);
        }
        case InverterCommandType::Start:
            return writeControl(controls::kConn, controls::kConnect);
        case InverterCommandType::Stop:
            return writeControl(controls::kConn, controls::kDisconnect);
        default:
            return CommandResult::Unsupported;
    }
}

}  // namespace heliograph::sunspec
