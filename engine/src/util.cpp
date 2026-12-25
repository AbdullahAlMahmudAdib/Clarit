#include "util.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace lucid {
namespace {

std::string homeDir() {
    if (const char *h = std::getenv("HOME")) return h;
    return "/tmp";
}

std::string xdgDir(const char *env, const char *fallbackSuffix) {
    if (const char *v = std::getenv(env)) {
        if (v[0] != '\0') return std::string(v) + "/lucid";
    }
    return homeDir() + fallbackSuffix + "/lucid";
}

}  // namespace

std::string configDir() { return xdgDir("XDG_CONFIG_HOME", "/.config"); }
std::string stateDir() { return xdgDir("XDG_STATE_HOME", "/.local/state"); }

std::optional<std::string> envVar(const char *name) {
    const char *v = std::getenv(name);
    if (!v || v[0] == '\0') return std::nullopt;
    return std::string(v);
}

bool envFlag(const char *name, bool defaultValue) {
    auto v = envVar(name);
    if (!v) return defaultValue;
    return *v == "1" || *v == "true";
}

bool debugLogging() { return envFlag("LUCID_DEBUG"); }
bool ephemeralMode() { return envFlag("LUCID_EPHEMERAL"); }

uint16_t portFromEnv(const char *name, uint16_t fallback) {
    auto v = envVar(name);
    if (!v) return fallback;
    try {
        long p = std::stol(*v);
        if (p > 0 && p < 65536) return static_cast<uint16_t>(p);
    } catch (...) {
    }
    return fallback;
}

std::string generateToken() {
    std::array<unsigned char, 32> bytes{};
    FILE *f = std::fopen("/dev/urandom", "rb");
    if (f) {
        size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
        std::fclose(f);
        if (got == bytes.size()) {
            static const char *hex = "0123456789abcdef";
            std::string out;
            out.reserve(64);
            for (unsigned char b : bytes) { out += hex[b >> 4]; out += hex[b & 0xF]; }
            return out;
        }
    }
    // Fallback (practically unreachable): pid+time hashed hex.
    uint64_t x = static_cast<uint64_t>(::getpid()) * 2654435761ull ^ 0x9E3779B97F4A7C15ull;
    static const char *hex = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 64; ++i) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        out += hex[x & 0xF];
    }
    return out;
}

bool tokensEqual(const std::string &expected, const std::optional<std::string> &provided) {
    if (!provided) return false;
    const std::string &p = *provided;
    if (p.size() != expected.size() || p.empty()) return false;
    uint8_t acc = 0;
    for (size_t i = 0; i < p.size(); ++i) acc |= static_cast<uint8_t>(expected[i] ^ p[i]);
    return acc == 0;
}

bool ensureDirectory(const std::string &path) {
    if (path.empty()) return false;
    std::string cur;
    size_t i = 0;
    if (path[0] == '/') { cur = "/"; i = 1; }
    while (i <= path.size()) {
        size_t slash = path.find('/', i);
        std::string part = path.substr(i, slash == std::string::npos ? std::string::npos : slash - i);
        if (!part.empty() && part != ".") {
            if (!cur.empty() && cur.back() != '/') cur += '/';
            cur += part;
            if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return true;
}

bool writeFile600(const std::string &path, const std::string &content) {
    ensureDirectory(path.substr(0, path.find_last_of('/')));
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    const char *p = content.data();
    size_t left = content.size();
    while (left > 0) {
        ssize_t n = ::write(fd, p, left);
        if (n <= 0) { ::close(fd); return false; }
        p += n; left -= static_cast<size_t>(n);
    }
    ::close(fd);
    ::chmod(path.c_str(), 0600);
    return true;
}

void logInfo(const std::string &msg) { std::fprintf(stderr, "[clarit-engine] %s\n", msg.c_str()); std::fflush(stderr); }
void logWarn(const std::string &msg) { std::fprintf(stderr, "[clarit-engine] WARN %s\n", msg.c_str()); std::fflush(stderr); }
void logDebug(const std::string &msg) { if (debugLogging()) logInfo(msg); }

std::string kernelVersion() {
    struct utsname u {};
    if (::uname(&u) == 0) return u.release;
    return "unknown-kernel";
}

}  // namespace lucid
