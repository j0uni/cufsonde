// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "cuf/ota.hpp"

namespace cuf::ota {

inline constexpr std::size_t kManifestMax = 255;
inline constexpr std::size_t kSignatureMax = 72;
inline constexpr std::size_t kUrlMax = 1536;

using Digest = char[65];
struct File {
    std::uint32_t size = 0;
    Digest sha{};
};

struct Manifest {
    char variant[32]{};
    Channel channel{};
    std::uint32_t sequence = 0;
    char version[32]{};
    File firmware;
    File pages;
};

enum class Error : std::uint8_t {
    None, Missing, Network, Redirect, Memory, Signature, Manifest, Target, TooLarge,
    Size, Digest, Rollback, Busy, Flash, Storage,
};

bool passing(Error error);  // may well be gone in an hour: an automatic update tries again then
const char* describe(Error error);
const char* name(Channel channel);
bool parse_manifest(std::string_view text, Manifest& out);
bool newer(const Manifest& release, Channel running_channel, std::uint32_t running_sequence);
bool allowed_url(std::string_view url);

// UTC is optional until time sync. Uptime schedules checks within the same boot.
struct CheckTime {
    std::optional<std::uint64_t> uptime_s;
    std::uint64_t utc_s = 0;
};
std::optional<std::uint32_t> age(CheckTime last, std::uint64_t uptime_s, std::uint64_t utc_s);
std::uint32_t check_in(Settings settings, CheckTime last, std::uint64_t uptime_s,
                       std::uint64_t utc_s, unsigned first_s);

}  // namespace cuf::ota
