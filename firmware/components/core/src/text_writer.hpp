// SPDX-License-Identifier: GPL-2.0-or-later
// Text into a caller's buffer, used by telemetry.cpp and feed_text.cpp (see there for the origin).
#pragma once

#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <span>
#include <string_view>

#include "cuf/telemetry.hpp"

namespace cuf::detail {

class Writer {
public:
    explicit Writer(std::span<char> out) : out_(out), ok_(!out.empty()) {
        if (ok_) {
            out_[0] = '\0';
        }
    }

    void raw(std::string_view s) {
        if (!ok_) {
            return;
        }
        if (s.size() >= out_.size() - pos_) {
            ok_ = false;
            return;
        }
        for (const char c : s) {
            out_[pos_++] = c;
        }
        out_[pos_] = '\0';
    }

    __attribute__((format(printf, 2, 3))) void fmt(const char *format, ...) {
        if (!ok_) {
            return;
        }
        const std::size_t room = out_.size() - pos_;
        va_list args;
        va_start(args, format);
        const int n = std::vsnprintf(out_.data() + pos_, room, format, args);
        va_end(args);
        if (n < 0 || static_cast<std::size_t>(n) >= room) {
            ok_ = false;
            return;
        }
        pos_ += static_cast<std::size_t>(n);
    }

    // JSON string body: '"' and '\' get a backslash, control characters become \u00XX.
    void escaped(std::string_view s) {
        for (const char ch : s) {
            const auto c = static_cast<unsigned char>(ch);
            if (c == '"' || c == '\\') {
                const char pair[2] = {'\\', ch};
                raw(std::string_view(pair, 2));
            } else if (c < 0x20) {
                fmt("\\u%04x", static_cast<unsigned>(c));
            } else {
                raw(std::string_view(&ch, 1));
            }
        }
    }

    // `"key": 12.3,` only if the value is known (rdz float2json skips NaN the same way).
    void optionalNumber(const char *key, int decimals, std::optional<double> value) {
        if (value) {
            fmt("\"%s\": %.*f,", key, decimals, *value);
        }
    }

    std::size_t finish() {
        if (!ok_) {
            if (!out_.empty()) {
                out_[0] = '\0';
            }
            return 0;
        }
        return pos_;
    }

private:
    std::span<char> out_;
    std::size_t pos_ = 0;
    bool ok_;
};

// The members of a packet up to "res" and "batt", without the opening bracket: the part the
// MQTT packet and the line for the rdzSonde app have in common.
void writePacketHead(Writer &w, const PacketFields &in, double rssi);

}  // namespace cuf::detail
