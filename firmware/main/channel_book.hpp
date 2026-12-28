// SPDX-License-Identifier: GPL-3.0-or-later
// The receiver's channel list = the stored channels of the settings + "found" channels: the
// frequencies of the sondes the SondeHub import lists, without those a stored channel covers.
// Found channels live in RAM only and are dropped when nothing has been seen of them for a
// while.
// See "Finding sondes" in docs/DEVELOPMENT.md.
//
// Pure C++, no ESP-IDF includes, not thread-safe (the App guards it): host-tested in
// firmware/test/app_book_test.cpp. Times are free-running milliseconds (wrap-safe).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "cuf/sonde.hpp"

namespace cuf::app {

class ChannelBook {
public:
    static constexpr std::size_t kMaxFound = 24;
    static constexpr std::uint32_t kToleranceHz = 3000;         // same frequency within this
    static constexpr std::uint32_t kExpiryMs = 30U * 60U * 1000U;

    // The stored channels, in settings order. Found channels that an active one now covers are
    // dropped.
    void setStored(std::vector<Channel> stored);

    // A sonde was seen on this frequency (import, or a frame decoded on a found channel). True: the list changed and must be handed to the receiver.
    bool note(std::uint32_t frequencyHz, SondeType type, std::string_view serial, std::uint32_t nowMs);

    // Drops found channels not noted for `maxAgeMs`. True: the list changed.
    bool expire(std::uint32_t nowMs, std::uint32_t maxAgeMs = kExpiryMs);

    // Drops all found channels (import switched off). True: the list changed.
    bool clearFound();

    // Stored channels first (so a channel number of the settings stays its index + 1), then
    // the found ones, oldest first.
    std::vector<Channel> list() const;
    std::vector<Channel> found() const;

    std::size_t storedCount() const { return stored_.size(); }
    std::size_t foundCount() const { return found_.size(); }
    // Entries of list() the scan goes round.
    std::size_t scannedCount() const;

    // M10, M20 and the combined detector listen the same way.
    static bool sameFamily(SondeType a, SondeType b);

private:
    struct Found {
        Channel channel;
        std::uint32_t seenMs = 0;
    };
    bool covers(const Channel &ch, std::uint32_t frequencyHz, SondeType type) const;

    std::vector<Channel> stored_;
    std::vector<Found> found_;
};

}  // namespace cuf::app
