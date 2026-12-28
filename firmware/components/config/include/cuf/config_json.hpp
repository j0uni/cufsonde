// SPDX-License-Identifier: GPL-3.0-or-later
// Small strict JSON reader and string writer for the settings document. Pure C++ so the
// same code is tested on the host and runs on the device.
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cuf::config::json {

struct Value {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<Value> array;
    std::vector<std::pair<std::string, Value>> object;

    const Value* find(std::string_view key) const;  // first member with that key, objects only
};

inline constexpr std::size_t kMaxDepth = 8;
inline constexpr std::size_t kMaxInput = 16 * 1024;

// Whole-document parse (RFC 8259). On failure returns nullopt and sets *error if given.
std::optional<Value> parse(std::string_view text, std::string* error = nullptr);

// Appends `text` as a quoted JSON string.
void append_string(std::string& out, std::string_view text);

bool is_utf8(std::string_view text);

}  // namespace cuf::config::json
