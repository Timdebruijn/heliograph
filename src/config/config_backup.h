// SPDX-License-Identifier: MIT
//
// Configuration backup and restore: one downloadable file, and the rules for reading it back.
//
// The file is deliberately NOT a new serialisation of the configuration. It is a thin envelope
// around the document ConfigurationStore writes to NVS, so the field list has one point of
// truth (serializeConfigForStorage) and a new setting lands in the backup without anyone
// remembering to add it here. A second hand-maintained field list fails silently: the restore
// drops a setting and nobody notices.
//
// Reading it back reuses deserializeConfigFromStorage, and so inherits its migration chain: a
// backup taken on an older firmware is upgraded on the way in, as a stored config is at boot.
//
// SECRETS. A backup omits every password unless the operator explicitly asks for them: the
// file lands in downloads folders, cloud drives and issue attachments. The redacted form stays
// usable because of the merge rule (applyBackup): an absent password means "keep what the
// bridge already has", so a redacted backup restored onto a running bridge is complete. Only a
// factory-fresh board is left with no credentials, and that board comes up in the setup
// portal, which is the recovery path anyway.

#pragma once

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

#include "configuration.h"

namespace heliograph {

/// Identifies the file. Checked on restore, so a JSON document that is not one of ours is
/// refused with an explanation rather than half-applied.
inline constexpr const char* kBackupFormat        = "heliograph-config-backup";
/// The ENVELOPE version, independent of kConfigVersion inside it. Bumped only when the
/// envelope's own shape changes; the configuration within it versions itself.
inline constexpr uint16_t    kBackupFormatVersion = 1;

/// Upper bound on a backup we will accept. The configuration inside cannot exceed
/// kMaxStoredConfigBytes (serializeConfigForStorage refuses more), and the envelope adds a
/// couple of hundred; the rest is slack for pretty-printing by whoever edited the file.
inline constexpr size_t kMaxBackupBytes = 8192;

struct BackupOptions {
    /// Off by default, and the UI has to ask. See the note at the top of this file.
    bool        includeSecrets = false;
    /// Informational only: recorded so a bad restore can be traced to the image that produced
    /// the file. Never used to accept or refuse anything; config compatibility is the
    /// configuration's own version, not the firmware's.
    std::string firmwareVersion;
    /// ISO-8601 UTC. Empty when the bridge has no synced clock -- an absent timestamp is
    /// safe; a 1970 one is wrong and later reads as a real date.
    std::string exportedAt;
};

/// Renders `epoch` as "YYYY-MM-DDTHH:MM:SSZ". Returns empty when the epoch is implausible as a
/// wall clock (before 2020), which is what an unsynced bridge has.
std::string isoUtcTimestamp(time_t epoch);

/// Builds the backup document. False only when the underlying configuration cannot be
/// serialised at all -- in practice, one too large for NVS, which cannot have been stored.
bool buildConfigBackup(const Configuration& config, const BackupOptions& options,
                       std::string& out);

enum class BackupResult : uint8_t {
    Ok,
    /// Not JSON, not a JSON object, or larger than kMaxBackupBytes.
    NotJson,
    /// Valid JSON, but missing or wrong `format`, an absent or zero `format_version`, or no
    /// `config` object. Usually the wrong file, hence told apart from the versions below.
    NotABackup,
    /// Envelope written by a newer firmware than this one understands.
    FutureFormat,
    /// The configuration inside was written by a newer firmware. Refused rather than
    /// reinterpreted -- same rule, and the same reason, as loading from NVS.
    FutureConfig,
    /// The configuration inside is unreadable, or does not pass validate().
    Corrupt,
};
const char* backupResultName(BackupResult result);

/// A parsed backup, before anything has been applied.
///
/// The three `has*Password` flags are why this is a struct and not just a Configuration:
/// `config` carries an EMPTY password both when the file redacted it and when the file
/// recorded an empty one, and those mean opposite things at merge time.
struct BackupContents {
    Configuration config;
    bool          hasWifiPassword  = false;
    bool          hasMqttPassword  = false;
    bool          hasAdminPassword = false;
    /// What the file says about itself, only to explain it to the operator. The merge acts on
    /// the flags above, which describe what the document actually carries.
    bool          includesSecrets = false;
    uint16_t      formatVersion   = 0;
    std::string   firmwareVersion;
    std::string   exportedAt;
};

/// Parses and validates. `detail` receives a sentence naming what was wrong, for the API to
/// hand back verbatim.
BackupResult parseConfigBackup(const std::string& json, BackupContents& out, std::string& detail);

/// Merges a parsed backup onto `target`.
///
/// Everything that is not a credential is replaced outright. Each credential is replaced ONLY
/// when the file actually carried it, so a redacted backup keeps the bridge's own passwords
/// and cannot lock anyone out of the device they just restored.
void applyBackup(const BackupContents& backup, Configuration& target);

/// One changed setting, ready to render. Values are already strings: the preview is for a
/// human deciding whether to press the button, not for a machine.
struct ConfigDiffEntry {
    std::string field;   ///< dotted path, e.g. "mqtt.host"
    std::string before;
    std::string after;
};

/// Every setting that differs between the two configurations, in stored-document order.
///
/// Computed by walking the two storage documents rather than the two structs, so a field added
/// later is covered without being listed.
///
/// Passwords are never rendered as values. Any key named `password` or ending in `_password`
/// comes out as "(set)" or "(not set)" -- a rule, not a list, so a future credential is
/// redacted automatically. One set on both sides with a different value becomes "(set)" to
/// "(set, but different)": that it changes is worth knowing and gives nothing of the value away.
///
/// To a caller who has not signed in that row does give something away: sent a guess, it says
/// whether the guess was right. `showChangedSecrets` false leaves it out, for the one preview
/// that can be reached without the admin password.
///
/// False only if either configuration fails to serialise.
bool diffConfigurations(const Configuration& before, const Configuration& after,
                        std::vector<ConfigDiffEntry>& out, bool showChangedSecrets = true);

}  // namespace heliograph
