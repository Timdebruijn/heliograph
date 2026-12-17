// SPDX-License-Identifier: MIT
//
// Builds a DriverSettings by NAME rather than by position. Header-only, like the rest of
// test/support, so every suite can include it.
//
// The aggregate form, `DriverSettings{"modbus_profile", {{"unit_id", "2"}}}`, is positional: a
// field added to the struct later (as `label` was) keeps such a call compiling while silently
// meaning "default", and the compiler cannot tell a field a test declined to set from one it
// never heard of. Naming the fields here avoids that. C++20 designated initialisers would say
// the same in the language, but this project is gnu++17, so it is a function; a new field with a
// sensible default needs no change here.

#pragma once

#include <string>
#include <utility>

#include "config/configuration.h"

namespace heliograph::test {

/// An additional device as an operator would configure one: a driver, its options, and
/// optionally what they call it.
inline DriverSettings configuredDevice(std::string driverId, DriverOptions options = {},
                                       std::string label = "") {
    DriverSettings device;
    device.id      = std::move(driverId);
    device.options = std::move(options);
    device.label   = std::move(label);
    return device;
}

}  // namespace heliograph::test
