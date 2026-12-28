// SPDX-License-Identifier: GPL-3.0-or-later
// The task that listens to the board's GPS module. It only listens: nothing is sent to the
// module, so its own settings stay as they are.
#pragma once

#include <mutex>

#include "cuf/nmea.hpp"

namespace cuf {

class Gnss {
public:
    // `rxGpio`: the pin the module's TX is wired to. False: no memory or the pin is not usable.
    // Call once; the object must live as long as the program.
    bool start(int rxGpio);

    // Any task.
    GnssReading reading() const;

private:
    static void taskEntry(void *self);
    void loop();

    mutable std::mutex mutex_;
    NmeaReader reader_;
    bool running_ = false;
};

}  // namespace cuf
