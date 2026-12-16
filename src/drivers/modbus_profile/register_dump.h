// SPDX-License-Identifier: MIT
//
// The line-rendering half of the TRACE register dump, with no logger and no level gate.
//
// Split out of modbus_profile_driver.cpp so a test can reach it: traceBlock() sits behind the
// TRACE level gate in an anonymous namespace. The buffer size is a parameter because with the
// driver's 128 bytes (worst case 67) the truncation guard can never fire; a test passes a
// smaller buffer to reach it.

#pragma once

#include <cstddef>
#include <cstdint>

#include "drivers/modbus_profile/profile_tables.h"

namespace heliograph::profile {

/// Renders one dump line into `out`: the prefix `MODBUS unit <id> <in|hold> <reg>:` followed by
/// up to `count` registers as ` XXXX`, uppercase and zero-padded to four digits.
///
/// `start` is the ABSOLUTE register number of values[0] -- the caller advances both together, so
/// a line always names the register it shows. That is the whole point of the dump: the numbers
/// are read against an inverter's own display during bring-up.
///
/// Writes at most `outSize - 1` characters plus a NUL and never reads past `values[count - 1]`.
/// Returns the number of registers actually rendered, which is below `count` only when the
/// buffer ran out.
///
/// Given at least one byte, `out` comes back a valid NUL-terminated string: on a full line, on a
/// line cut short because the buffer ran out, and on a formatting failure part-way through.
///
/// `outSize == 0` (or a null `out`) is the one exception and the caller owns it: nothing is
/// written, since there is nowhere to put a terminator, and the return is 0.
size_t formatRegisterLine(char* out, size_t outSize, uint8_t unitId, RegSpace space,
                          uint16_t start, const uint16_t* values, size_t count);

}  // namespace heliograph::profile
