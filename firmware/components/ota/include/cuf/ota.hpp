// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

#include "cuf/update_status.hpp"

namespace cuf::ota {

enum class Channel : std::uint8_t { Prod, Dev };
struct Settings {
    Channel channel = Channel::Prod;
    bool automatic = true;
    unsigned interval_days = 7;
};

struct Callbacks {
    bool (*busy)(void*);
    bool (*online)(void*);
    Settings (*settings)(void*);
    void (*mount_pages)(bool);
    bool (*serve_pages)(void*, bool);
    void* context;
};

enum class Command : std::uint8_t { Check, Install };
enum class Reply : std::uint8_t { Accepted, Unsupported, Busy, NoRelease };

void start(Callbacks callbacks);
Reply request(Command command, Channel channel);

// Called once a second by the application, after its trial check. True means the
// next boot partition has been selected and it is now safe to restart.
bool poll(Settings settings, std::uint64_t uptime_ms, bool on_trial);
UpdateStatus status();

}  // namespace cuf::ota
