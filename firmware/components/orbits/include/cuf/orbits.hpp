// SPDX-License-Identifier: GPL-3.0-or-later
// GPS broadcast orbits for the RS92 decoder (cuf/gps/rinex.hpp), from the public archive of
// the US National Geodetic Survey (NOAA). An RS92 sends what its GPS receiver measured, not
// where it is; the position is computed here and needs the orbits of the same hours.
//
// Privacy: the request names a date and "CUFSonde/<version>", nothing about the receiver.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

#include "cuf/gps/rinex.hpp"

namespace cuf {

enum class OrbitState : std::uint8_t {
    Off,      // no RS92 is listened for, or switched off in the settings
    Waiting,  // no Internet or no time of day yet, or the download is running
    Ok,
    Failed,   // tried again in three minutes
};

struct OrbitStatus {
    OrbitState state = OrbitState::Off;
    int satellites = 0;                   // 0: no data at all
    std::uint32_t loadedMs = 0;           // when they came, meaningful with satellites
    friend bool operator==(const OrbitStatus &, const OrbitStatus &) = default;
};

class Orbits {
public:
    // Any task. While wanted, a task keeps the data fresh; it ends when they are not.
    void want(bool wanted);
    OrbitStatus status() const;
    // nullptr before the first complete file. Afterwards always the same table: it is brought up
    // to date in place, satellite by satellite, because two do not fit in memory. Read it only
    // while tableMutex() is held.
    const gps::EphemerisTable *table() const;
    std::mutex &tableMutex() { return tableMutex_; }

private:
    static void entry(void *self);
    void loop();
    bool download();

    mutable std::mutex mutex_;
    bool wanted_ = false;
    bool running_ = false;
    OrbitStatus status_;
    std::mutex tableMutex_;
    std::unique_ptr<gps::EphemerisTable> table_;  // made and changed by the task only
    bool loaded_ = false;                         // a file was complete
};

}  // namespace cuf
