// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/app_position_input.hpp"

#include <cmath>
#include <limits>

#include "cuf/config_json.hpp"

namespace cuf {

namespace {

std::optional<AppPosition> parse(std::string_view record) {
    using Kind = config::json::Value::Kind;
    const auto json = config::json::parse(record);
    if (!json || json->kind != Kind::Object) return {};
    constexpr std::array<std::string_view, 5> keys{"lat", "lon", "alt", "speed", "course"};
    constexpr double maxFloat = std::numeric_limits<float>::max();
    constexpr std::array<double, 5> min{-90, -180, -maxFloat, 0, 0};
    constexpr std::array<double, 5> max{90, 180, maxFloat, maxFloat, 360};
    std::array<std::optional<double>, keys.size()> values;
    std::array<bool, keys.size()> seen{};
    for (const auto &[key, value] : json->object) {
        for (std::size_t i = 0; i < keys.size(); ++i) {
            if (key != keys[i]) continue;
            if (seen[i]) return {};
            seen[i] = true;
            if (i >= 2 && value.kind == Kind::Null) break;
            if (value.kind != Kind::Number || !std::isfinite(value.number) ||
                value.number < min[i] || value.number > max[i]) return {};
            values[i] = value.number;
            break;
        }
    }
    if (!values[0] || !values[1]) return {};
    return AppPosition{*values[0], *values[1], values[2], values[3], values[4]};
}

}  // namespace

void AppPositionInput::reset() {
    length_ = depth_ = 0;
    quoted_ = escaped_ = discard_ = false;
}

void AppPositionInput::feed(std::string_view bytes, const Sink &sink) {
    for (const char c : bytes) {
        // A newline also recovers from malformed and oversized records. On overflow
        // discard the whole record, including any nested object that looks like a fix.
        if (c == '\n') {
            reset();
            continue;
        }
        if (length_ == 0 && !discard_) {
            if (c == ' ' || c == '\t' || c == '\r') continue;
            if (c != '{') discard_ = true;
        }
        if (!discard_) {
            if (length_ == record_.size()) discard_ = true;
            else record_[length_++] = c;
        }
        if (quoted_) {
            if (escaped_) escaped_ = false;
            else if (c == '\\') escaped_ = true;
            else if (c == '"') quoted_ = false;
        } else if (c == '"') {
            quoted_ = true;
        } else if (c == '{' || c == '[') {
            // Once too deep for the bounded buffer, wait for a newline.
            if (depth_ <= record_.size()) ++depth_;
        } else if ((c == '}' || c == ']') && depth_ <= record_.size()) {
            if (depth_ > 0) --depth_;
            if (depth_ == 0) {
                if (!discard_) {
                    if (const auto position = parse({record_.data(), length_}); position && sink) sink(*position);
                }
                reset();
            }
        }
    }
}

}  // namespace cuf
