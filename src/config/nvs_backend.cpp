// SPDX-License-Identifier: MIT

#include "nvs_backend.h"

#if defined(ESP32)

#include <Preferences.h>

namespace heliograph {

// NVS is not encrypted unless flash encryption is enabled, so the stored blob holds the WiFi,
// MQTT and admin passwords in clear text, readable by anyone who can dump the flash over USB.
// Physical access is outside the threat model; see docs/security.md.

bool NvsBackend::read(const std::string& key, std::string& value) const {
    Preferences prefs;
    if (!prefs.begin(namespace_, /*readOnly=*/true)) {
        return false;
    }
    if (!prefs.isKey(key.c_str())) {
        prefs.end();
        return false;
    }
    value = prefs.getString(key.c_str(), "").c_str();
    prefs.end();
    // True iff the key exists, even when the stored value is empty, so an emptied slot stays
    // distinguishable from a missing one.
    return true;
}

bool NvsBackend::write(const std::string& key, const std::string& value) {
    Preferences prefs;
    if (!prefs.begin(namespace_, /*readOnly=*/false)) {
        return false;
    }
    const size_t written = prefs.putString(key.c_str(), value.c_str());
    prefs.end();
    // A short write means the entry did not fit. Reporting it lets the REST layer return a
    // real error instead of pretending the settings were saved.
    return written == value.size();
}

bool NvsBackend::erase() {
    Preferences prefs;
    if (!prefs.begin(namespace_, /*readOnly=*/false)) {
        return false;
    }
    const bool ok = prefs.clear();
    prefs.end();
    return ok;
}

}  // namespace heliograph

#else

namespace heliograph {
bool NvsBackend::read(const std::string&, std::string&) const { return false; }
bool NvsBackend::write(const std::string&, const std::string&) { return false; }
bool NvsBackend::erase() { return false; }
}  // namespace heliograph

#endif
