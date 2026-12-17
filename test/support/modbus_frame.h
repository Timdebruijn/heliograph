// SPDX-License-Identifier: MIT
//
// Modbus RTU's trailing checksum, appended the one way the wire accepts it: LOW byte first.
//
// A test that builds its frame with the bytes swapped and asserts against a decoder that reads
// them swapped passes, so the order lives in one place: both halves have to agree with the bus,
// not merely with each other.
//
// Only for frames assembled in a std::vector. test_modbus/rtu.cpp keeps its own arithmetic: it
// is the suite that tests crc16 itself, and a helper built on the thing under test would assert
// nothing.

#pragma once

#include <cstdint>
#include <vector>

#include "protocols/modbus/modbus_rtu.h"

// heliograph::test, not a global `test`: that is where mock_transport.h and the fake devices
// already live, and a second top-level namespace with the same name is ambiguous the moment a
// suite says `using namespace heliograph;` -- which most of them do.
namespace heliograph::test {

inline void appendModbusCrc(std::vector<uint8_t>& frame) {
    const uint16_t crc = modbus::crc16(frame.data(), frame.size());
    frame.push_back(static_cast<uint8_t>(crc & 0xFF));
    frame.push_back(static_cast<uint8_t>(crc >> 8));
}

}  // namespace heliograph::test
