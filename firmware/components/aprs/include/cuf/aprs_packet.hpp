// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <span>

#include "cuf/sonde.hpp"

namespace cuf::aprs {

inline constexpr std::size_t kPacketSize = 251;  // rdz object buffer, including the NUL

// Writes a TNC2 sonde object without CRLF. Returns zero for ineligible input or if it does
// not fit. `objectCall` is for testing the rdz override; CUFSonde uses the login call sign.
std::size_t encodePacket(std::span<char> out, const SondeFix &fix, const RxMeta &meta,
                         RxResult result, std::string_view call, std::string_view objectCall = {});

inline constexpr std::uint64_t kReportIntervalMs = 20'000;

// Keep one interval for each recently reported serial, across disconnects. If all slots
// are still within the interval, hold new sondes until a slot expires.
class ReportRate {
public:
    bool due(std::string_view serial, std::uint64_t nowMs) const;
    void sent(std::string_view serial, std::uint64_t nowMs);

private:
    struct Entry {
        Text<12> serial;
        std::uint64_t nextMs = 0;
    };
    std::array<Entry, 16> entries_{};
};

}  // namespace cuf::aprs
