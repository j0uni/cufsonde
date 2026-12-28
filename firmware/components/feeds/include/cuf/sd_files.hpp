// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace cuf {

inline constexpr std::size_t kMaxSdPath = 512;
inline constexpr std::size_t kMaxSdEntries = 200;

// A rooted card path, never a VFS path. Decode exactly once before checking it.
bool validSdPath(std::string_view path);
std::optional<std::string> decodeSdPath(std::string_view encoded, bool query = false);

enum class SdRead { Ok, Missing, Error, Disconnected };

struct SdEntry {
    std::string_view name;
    std::uint64_t size;
    bool folder;
    std::optional<std::int64_t> time;  // seconds since 1970, as set on the card
};

using SdEntrySink = std::function<bool(const SdEntry &)>;
using SdDataSink = std::function<bool(std::string_view)>;

}  // namespace cuf
