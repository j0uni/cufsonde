// SPDX-License-Identifier: GPL-3.0-or-later
// USB set-up over the console serial line (flasher/configure.js is the other end). Only the
// console takes these commands; they are never accepted from HTTP or MQTT. No token is asked:
// whoever can reach the port can also reflash the board. Full text: docs/USB-SETUP.md.
//
// Protocol "CUF1" (staged, applied on the next boot; Wi-Fi, station and MQTT only):
//   !CUF?                 -> CUF1 READY new|pending|applied
//   !CUF1|<hex>|<hex>|... -> CUF1 STAGED  or  CUF1 ERR invalid fields | CUF1 ERR storage
//   !CUF REBOOT           -> CUF1 REBOOT, then restart
// Protocol "CUF2" (the whole settings document, read and written like /api/config):
//   !CUF2?                       -> CUF2 READY max=<bytes>
//   !CUF2 GET                    -> CUF2 CONFIG <length> <crc32> <json>
//   !CUF2 PUT <length> <crc32> <json> -> CUF2 OK restart=0|1  or  CUF2 ERR <code> [...]
// This header has no ESP-IDF includes, so the application's side of it is host-testable.
#pragma once
#include <string>
#include <string_view>

#include "cuf/config.hpp"

namespace cuf::net {

// Outcome of a CUF2 PUT, as the application reports it.
struct ConfigReply {
    enum class Code {
        Ok,       // validated and stored (or nothing differed)
        Busy,     // the receiver is still starting; ask again
        Json,     // not one well-formed JSON object
        Field,    // a value is not acceptable: `field` is its settings path, `message` the reason
        Storage,  // could not be stored; nothing was changed
    };
    Code code = Code::Ok;
    bool restart = false;  // Ok only: a changed value is read at boot
    std::string field;
    std::string message;
};

// What CUF2 needs from the application: the two operations behind GET and PUT /api/config.
// Called on the console task.
class ConfigAccess {
public:
    virtual ~ConfigAccess() = default;
    // The settings document with secrets removed (config::Secrets::Redact).
    virtual std::string console_config_json() = 0;
    // Merges `patch` into the settings, validates, stores and applies it. Stores nothing
    // unless the result is Ok.
    virtual ConfigReply console_apply_config(std::string_view patch) = 0;
};

// Boot step, after cuf::config::store_init() and load(): applies a staged CUF1 request to
// `settings` and saves them. Returns true when `settings` was changed.
bool provision_apply_pending(config::Settings& settings);

// Starts the task that reads lines from the console (UART or USB-Serial-JTAG, whichever
// the build uses as console) and answers the commands above. `access` must outlive the
// task; without it only CUF1 is answered.
void provision_console_start(ConfigAccess* access = nullptr);

}  // namespace cuf::net
