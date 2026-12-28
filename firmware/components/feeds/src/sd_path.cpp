// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/sd_files.hpp"

#include "cuf/config_json.hpp"

namespace cuf {

namespace {

int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

}  // namespace

bool validSdPath(std::string_view path) {
    if (!path.starts_with('/') || path.size() > kMaxSdPath || !config::json::is_utf8(path)) return false;
    if (path == "/") return true;
    if (path.ends_with('/') || path.find("..") != std::string_view::npos) return false;
    for (const unsigned char c : path) {
        // FAT strips trailing dots and spaces and treats both slash forms as separators.
        if (c < 32 || c == 127 || std::string_view("\\:\"*<>?|").find(c) != std::string_view::npos) return false;
    }
    path.remove_prefix(1);
    while (!path.empty()) {
        const auto slash = path.find('/');
        const auto name = path.substr(0, slash);
        if (name.empty() || name.front() == '.' || name.front() == ' ' ||
            name.back() == '.' || name.back() == ' ') return false;
        if (slash == std::string_view::npos) return true;
        path.remove_prefix(slash + 1);
    }
    return false;
}

std::optional<std::string> decodeSdPath(std::string_view encoded, bool query) {
    if (encoded.size() > 3 * kMaxSdPath) return {};
    std::string path;
    path.reserve(encoded.size() < kMaxSdPath ? encoded.size() : kMaxSdPath);
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        char c = encoded[i];
        if (c == '%') {
            if (i + 2 >= encoded.size()) return {};
            const int hi = hex(encoded[i + 1]), lo = hex(encoded[i + 2]);
            if (hi < 0 || lo < 0) return {};
            c = static_cast<char>(hi * 16 + lo);
            // Slash may be encoded by a query builder. In the file URL it separates segments.
            if (!query && c == '/') return {};
            i += 2;
        } else if (query && c == '+') {
            c = ' ';
        }
        if (path.size() == kMaxSdPath) return {};
        path.push_back(c);
    }
    if (!validSdPath(path)) return {};
    return path;
}

}  // namespace cuf
