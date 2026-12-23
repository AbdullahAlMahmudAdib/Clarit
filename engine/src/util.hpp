#pragma once
// Small shared utilities: XDG paths, environment, logging, token randomness.
#include <cstdint>
#include <optional>
#include <string>

namespace lucid {

// XDG Base Directory paths (upstream used Application Support; Linux uses
// XDG per Phase 1 condition 4):
//   config: $XDG_CONFIG_HOME/lucid  (settings.json)
//   state:  $XDG_STATE_HOME/lucid   (bridge.token, device-calibration.json)
std::string configDir();
std::string stateDir();

std::optional<std::string> envVar(const char *name);
bool envFlag(const char *name, bool defaultValue = false);
bool debugLogging();      // LUCID_DEBUG=1
bool ephemeralMode();     // LUCID_EPHEMERAL=1 (tests: no persisted token/settings)

uint16_t portFromEnv(const char *name, uint16_t fallback);

// 32 random bytes as 64 lowercase hex chars (/dev/urandom).
std::string generateToken();
bool tokensEqual(const std::string &expected, const std::optional<std::string> &provided);

bool ensureDirectory(const std::string &path);
bool writeFile600(const std::string &path, const std::string &content);

// Logging to stderr with a stable prefix (journald-friendly under systemd).
void logInfo(const std::string &msg);
void logWarn(const std::string &msg);
void logDebug(const std::string &msg);

std::string kernelVersion();  // uname -r, for calibration signature

}  // namespace lucid
