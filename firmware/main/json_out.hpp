// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal JSON text builder for the documents of docs/API.md. Unknown values are written as
// null, never as 0; a float that is not finite is unknown. No ESP-IDF includes.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace cuf::app {

class JsonOut {
public:
    explicit JsonOut(std::size_t reserve = 256) { out_.reserve(reserve); }

    std::string take() { return std::move(out_); }

    JsonOut &beginObject() { return open('{'); }
    JsonOut &beginObject(std::string_view key) { return this->key(key).openRaw('{'); }
    JsonOut &endObject() { return close('}'); }
    JsonOut &beginArray(std::string_view key) { return this->key(key).openRaw('['); }
    JsonOut &endArray() { return close(']'); }

    JsonOut &text(std::string_view key, std::string_view value) {
        this->key(key);
        quoted(value);
        return *this;
    }
    // Empty text is unknown.
    JsonOut &textOrNull(std::string_view key, std::string_view value) {
        return value.empty() ? null(key) : text(key, value);
    }
    JsonOut &null(std::string_view key) {
        this->key(key);
        out_ += "null";
        return *this;
    }
    JsonOut &boolean(std::string_view key, bool value) {
        this->key(key);
        out_ += value ? "true" : "false";
        return *this;
    }
    JsonOut &integer(std::string_view key, long long value) {
        this->key(key);
        out_ += std::to_string(value);
        return *this;
    }
    template <typename T>
    JsonOut &integer(std::string_view key, const std::optional<T> &value) {
        return value ? integer(key, static_cast<long long>(*value)) : null(key);
    }
    JsonOut &number(std::string_view key, double value, int decimals) {
        this->key(key);
        rawNumber(value, decimals);
        return *this;
    }
    template <typename T>
    JsonOut &number(std::string_view key, const std::optional<T> &value, int decimals) {
        return value ? number(key, static_cast<double>(*value), decimals) : null(key);
    }
    // Array elements.
    JsonOut &element(double value, int decimals) {
        separator();
        rawNumber(value, decimals);
        return *this;
    }
    JsonOut &elementText(std::string_view value) {
        separator();
        quoted(value);
        return *this;
    }
    JsonOut &elementNull() {
        separator();
        out_ += "null";
        return *this;
    }
    // An already encoded JSON value as array element.
    JsonOut &elementRaw(std::string_view json) {
        separator();
        out_ += json;
        return *this;
    }

private:
    JsonOut &open(char bracket) {
        separator();
        return openRaw(bracket);
    }
    JsonOut &openRaw(char bracket) {
        out_ += bracket;
        first_ = true;
        return *this;
    }
    JsonOut &close(char bracket) {
        out_ += bracket;
        first_ = false;
        return *this;
    }
    void separator() {
        if (!first_) out_ += ',';
        first_ = false;
    }
    JsonOut &key(std::string_view name) {
        separator();
        quoted(name);
        out_ += ':';
        return *this;
    }
    void rawNumber(double value, int decimals) {
        if (!std::isfinite(value)) {
            out_ += "null";
            return;
        }
        char buf[40];
        std::snprintf(buf, sizeof buf, "%.*f", decimals, value);
        // "-0.0" would read as a measured value of the wrong sign.
        bool zero = true;
        for (const char *p = buf; *p; ++p) zero = zero && (*p == '-' || *p == '0' || *p == '.');
        out_ += zero && buf[0] == '-' ? buf + 1 : buf;
    }
    void quoted(std::string_view value) {
        out_ += '"';
        for (const char ch : value) {
            const auto c = static_cast<unsigned char>(ch);
            if (c == '"' || c == '\\') {
                out_ += '\\';
                out_ += ch;
            } else if (c < 0x20 || c == 0x7F) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
                out_ += buf;
            } else {
                out_ += ch;
            }
        }
        out_ += '"';
    }

    std::string out_;
    bool first_ = true;
};

}  // namespace cuf::app
