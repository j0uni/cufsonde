// SPDX-License-Identifier: GPL-3.0-or-later
#include "provision_cuf2.hpp"

#include <algorithm>
#include <cstdio>

namespace cuf::net {

std::uint32_t crc32(std::string_view bytes) {
    // Half-byte table: 64 bytes of flash instead of 1 kB, fast enough for 6 kB lines.
    static constexpr std::uint32_t kTable[16] = {
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const char c : bytes) {
        crc ^= static_cast<unsigned char>(c);
        crc = kTable[crc & 0x0F] ^ (crc >> 4);
        crc = kTable[crc & 0x0F] ^ (crc >> 4);
    }
    return ~crc;
}

void LineAssembler::wipe() {
    std::fill(line_.begin(), line_.end(), '\0');
    line_.clear();
    overflow_ = false;
    if (line_.capacity() > kStep) std::vector<char>().swap(line_);
}

namespace {

constexpr std::string_view kPrefix = "!CUF2";

std::string_view trimmed(std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
    while (!line.empty() && (line.front() == ' ' || line.front() == '\r')) line.remove_prefix(1);
    return line;
}

// Reads the token up to the next space and moves `rest` past that space. False when there
// is no space or the token is empty.
bool token(std::string_view& rest, std::string_view& out) {
    const std::size_t space = rest.find(' ');
    if (space == std::string_view::npos || space == 0) return false;
    out = rest.substr(0, space);
    rest.remove_prefix(space + 1);
    return true;
}

bool decimal(std::string_view text, std::size_t& out) {
    if (text.empty() || text.size() > 6) return false;
    out = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        out = out * 10 + static_cast<std::size_t>(c - '0');
    }
    return true;
}

bool hex32(std::string_view text, std::uint32_t& out) {
    if (text.size() != 8) return false;
    out = 0;
    for (const char c : text) {
        std::uint32_t digit;
        if (c >= '0' && c <= '9') digit = static_cast<std::uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<std::uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = static_cast<std::uint32_t>(c - 'A' + 10);
        else return false;
        out = (out << 4) | digit;
    }
    return true;
}

// Reply text is one ASCII line whatever the application put in a message.
std::string one_line(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) >= 0x7F) c = '?';
    return out;
}

std::string put(ConfigAccess& access, std::string_view rest) {
    std::string_view length_text, crc_text;
    std::size_t length = 0;
    std::uint32_t crc = 0;
    if (!token(rest, length_text) || !decimal(length_text, length)) return "CUF2 ERR syntax";
    if (length > kCuf2MaxJson) return "CUF2 ERR too-large";
    if (!token(rest, crc_text) || !hex32(crc_text, crc)) return "CUF2 ERR syntax";
    if (rest.size() != length) return "CUF2 ERR length";
    if (crc32(rest) != crc) return "CUF2 ERR crc";

    const ConfigReply reply = access.console_apply_config(rest);
    switch (reply.code) {
    case ConfigReply::Code::Ok: return reply.restart ? "CUF2 OK restart=1" : "CUF2 OK restart=0";
    case ConfigReply::Code::Busy: return "CUF2 ERR busy";
    case ConfigReply::Code::Json: return "CUF2 ERR json";
    case ConfigReply::Code::Storage: return "CUF2 ERR storage";
    case ConfigReply::Code::Field: break;
    }
    std::string path = one_line(reply.field);
    std::replace(path.begin(), path.end(), ' ', '_');
    if (path.empty()) path = "settings";
    std::string out = "CUF2 ERR field " + path;
    if (!reply.message.empty()) out += " " + one_line(reply.message);
    return out;
}

}  // namespace

LineKind classify_line(std::string_view line, bool overflow, bool cuf2) {
    if (cuf2 && trimmed(line).substr(0, kPrefix.size()) == kPrefix) return LineKind::Cuf2;
    return overflow || line.size() > kCuf1MaxLine ? LineKind::Ignore : LineKind::Cuf1;
}

std::string cuf2_config_line(std::string_view json) {
    char head[40];
    const int n = std::snprintf(head, sizeof head, "CUF2 CONFIG %u %08x ", static_cast<unsigned>(json.size()),
                                static_cast<unsigned>(crc32(json)));
    std::string out;
    out.reserve(static_cast<std::size_t>(n) + json.size() + 1);  // room for the caller's line end
    out.append(head, static_cast<std::size_t>(n));
    out.append(json);
    return out;
}

std::string handle_cuf2_line(ConfigAccess& access, std::string_view raw, bool overflow) {
    const std::string_view line = trimmed(raw);
    if (overflow) return "CUF2 ERR too-large";
    if (line == "!CUF2?") return "CUF2 READY max=" + std::to_string(kCuf2MaxJson);
    if (line == "!CUF2 GET") return cuf2_config_line(access.console_config_json());
    constexpr std::string_view kPut = "!CUF2 PUT ";
    if (line.substr(0, kPut.size()) == kPut) return put(access, line.substr(kPut.size()));
    return "CUF2 ERR syntax";
}

}  // namespace cuf::net
