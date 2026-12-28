// SPDX-License-Identifier: GPL-3.0-or-later
// Authenticated MQTT control envelope. CUFSonde's own code, carried over from an
// earlier Arduino-based build with unchanged behaviour.
//
// Payload: 16 lowercase hex nonce + ':' + 8 lowercase hex counter + ':' + command + ':' +
// 64 lowercase hex HMAC. The HMAC itself is checked by the caller over the first signedLen
// bytes; this header only parses and applies the replay rule (counter must increase).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace cuf {

enum class Command { None, Scan, Receive, Spectrum };

inline Command parseCommand(const char *text) {
    if (!text) {
        return Command::None;
    }
    if (!std::strcmp(text, "scan")) {
        return Command::Scan;
    }
    if (!std::strcmp(text, "receive")) {
        return Command::Receive;
    }
    if (!std::strcmp(text, "spectrum")) {
        return Command::Spectrum;
    }
    return Command::None;
}

namespace detail {
inline bool isLowerHex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}
}  // namespace detail

// buf: NUL-terminated payload (modified only temporarily). nonce: the 16 hex characters this
// receiver issued. previous: last accepted counter. On success: counter and cmd are set, mac
// points at the 64 hex characters inside buf, signedLen is the number of leading bytes of buf
// that the HMAC covers.
inline bool parseEnvelope(char *buf, const char *nonce, std::uint32_t previous,
                          std::uint32_t &counter, Command &cmd, char *&mac,
                          std::size_t &signedLen) {
    if (!buf || !nonce) {
        return false;
    }
    const std::size_t len = std::strlen(buf);
    if (len < 95 || len > 112) {
        return false;
    }
    if (std::strncmp(buf, nonce, 16) != 0 || buf[16] != ':' || buf[25] != ':') {
        return false;
    }
    counter = 0;
    for (int i = 17; i < 25; i++) {
        const char ch = buf[i];
        unsigned x;
        if (ch >= '0' && ch <= '9') {
            x = unsigned(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            x = unsigned(ch - 'a' + 10);
        } else {
            return false;
        }
        counter = (counter << 4) | x;
    }
    if (counter <= previous) {
        return false;
    }
    char *sep = std::strchr(buf + 26, ':');
    if (!sep || std::strlen(sep + 1) != 64) {
        return false;
    }
    for (const char *p = sep + 1; *p; p++) {
        if (!detail::isLowerHex(*p)) {
            return false;
        }
    }
    *sep = 0;
    cmd = parseCommand(buf + 26);
    *sep = ':';
    if (cmd == Command::None) {
        return false;
    }
    signedLen = std::size_t(sep - buf);
    mac = sep + 1;
    return true;
}

}  // namespace cuf
