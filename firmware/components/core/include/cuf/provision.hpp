// SPDX-License-Identifier: GPL-3.0-or-later
// USB provisioning line parser. CUFSonde's own code, carried over from the pure parsing part
// of an earlier Arduino-based build with unchanged behaviour. Storing and applying the
// result is platform code and lives elsewhere.
//
// Line format: "!CUF1" followed by '|'-separated fields, each field lowercase hex of its
// bytes (printable ASCII/UTF-8 bytes only, no control characters):
//   ssid | wifiPassword | name | lat | lon | alt | host | port | user | mqttPassword |
//   prefix | enabled ("0"/"1") [ | backupSsid | backupPassword ]... (up to 8 backups)
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace cuf {

struct WifiBackup {
    char ssid[33];
    char password[64];
};

struct Provision {
    char ssid[33];
    char wifiPassword[64];
    char name[15];
    char lat[24];
    char lon[24];
    char alt[24];
    char host[64];
    char port[6];
    char user[64];
    char mqttPassword[64];
    char prefix[64];
    char enabled[2];
    std::uint8_t backupCount;
    WifiBackup backups[8];
};

inline int unhex(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

// Decodes one hex field at s into d (capacity cap, NUL-terminated) and moves s past the
// field and its '|' separator. `last` requires the field to end the line instead.
inline bool decodeHex(const char *&s, char *d, std::size_t cap, bool last) {
    std::size_t n = 0;
    while (*s && *s != '|') {
        if (!s[1] || n + 1 >= cap) {
            return false;
        }
        const int a = unhex(s[0]);
        const int b = unhex(s[1]);
        if (a < 0 || b < 0) {
            return false;
        }
        const unsigned char c = static_cast<unsigned char>((a << 4) | b);
        if (c < 32 || c == 127) {
            return false;
        }
        d[n++] = static_cast<char>(c);
        s += 2;
    }
    d[n] = 0;
    if (last) {
        return !*s;
    }
    if (*s != '|') {
        return false;
    }
    ++s;
    return true;
}

inline bool number(const char *s, double lo, double hi) {
    if (!*s) {
        return false;
    }
    char *end;
    const double v = std::strtod(s, &end);
    return !*end && std::isfinite(v) && v >= lo && v <= hi;
}

namespace detail {
inline bool isAlnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}
}  // namespace detail

inline bool parseProvision(const char *s, Provision &p) {
    if (!s || std::strncmp(s, "!CUF1|", 6) != 0) {
        return false;
    }
    s += 6;
    if (!decodeHex(s, p.ssid, sizeof p.ssid, false) ||
        !decodeHex(s, p.wifiPassword, sizeof p.wifiPassword, false) ||
        !decodeHex(s, p.name, sizeof p.name, false) ||
        !decodeHex(s, p.lat, sizeof p.lat, false) ||
        !decodeHex(s, p.lon, sizeof p.lon, false) ||
        !decodeHex(s, p.alt, sizeof p.alt, false) ||
        !decodeHex(s, p.host, sizeof p.host, false) ||
        !decodeHex(s, p.port, sizeof p.port, false) ||
        !decodeHex(s, p.user, sizeof p.user, false) ||
        !decodeHex(s, p.mqttPassword, sizeof p.mqttPassword, false) ||
        !decodeHex(s, p.prefix, sizeof p.prefix, false)) {
        return false;
    }
    p.backupCount = 0;
    if (!decodeHex(s, p.enabled, sizeof p.enabled, std::strchr(s, '|') == nullptr)) {
        return false;
    }
    while (*s) {
        if (p.backupCount >= 8) {
            return false;
        }
        WifiBackup &b = p.backups[p.backupCount];
        if (!decodeHex(s, b.ssid, sizeof b.ssid, false) ||
            !decodeHex(s, b.password, sizeof b.password, std::strchr(s, '|') == nullptr)) {
            return false;
        }
        if (!*b.ssid || (*b.password && std::strlen(b.password) < 8) ||
            !std::strcmp(b.ssid, p.ssid)) {
            return false;
        }
        for (unsigned i = 0; i < p.backupCount; i++) {
            if (!std::strcmp(b.ssid, p.backups[i].ssid)) {
                return false;
            }
        }
        p.backupCount++;
    }

    if (!*p.ssid || !*p.name || std::strlen(p.wifiPassword) > 63 ||
        (*p.wifiPassword && std::strlen(p.wifiPassword) < 8)) {
        return false;
    }
    for (const char *x = p.name; *x; ++x) {
        if (!(detail::isAlnum(*x) || *x == '-')) {
            return false;
        }
    }
    if (p.name[0] == '-' || p.name[std::strlen(p.name) - 1] == '-') {
        return false;
    }
    if (!number(p.lat, -90, 90) || !number(p.lon, -180, 180) || !number(p.alt, -500, 9000)) {
        return false;
    }
    if (std::strcmp(p.enabled, "0") != 0 && std::strcmp(p.enabled, "1") != 0) {
        return false;
    }
    for (const char *x = p.host; *x; ++x) {
        if (!(detail::isAlnum(*x) || *x == '.' || *x == '-')) {
            return false;
        }
    }
    if (!*p.port || !number(p.port, 1, 65535)) {
        return false;
    }
    for (const char *x = p.port; *x; ++x) {
        if (*x < '0' || *x > '9') {
            return false;
        }
    }
    if (!std::strcmp(p.enabled, "1") && (!*p.host || !*p.prefix)) {
        return false;
    }
    if (*p.prefix && (p.prefix[std::strlen(p.prefix) - 1] != '/' || std::strpbrk(p.prefix, "+#"))) {
        return false;
    }
    return true;
}

}  // namespace cuf
