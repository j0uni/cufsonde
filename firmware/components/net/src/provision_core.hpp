// SPDX-License-Identifier: GPL-3.0-or-later
// CUF1 provisioning without the device parts: what a staged request changes in the
// settings and how each console line is answered. Pure C++, tested on the host.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "cuf/config.hpp"

namespace cuf::net {

// One decoded and field-checked "!CUF1|..." line.
struct ProvisionRequest {
    std::string name;
    double lat = 0, lon = 0, alt_m = 0;
    config::Network primary;
    std::vector<config::Network> backups;  // up to 8
    bool mqtt_enabled = false;
    std::string host;
    std::uint16_t port = 1883;
    std::string user, mqtt_password, prefix;
};

// Station, position and broker are replaced. The Wi-Fi list becomes: primary, backups,
// then the networks already saved that are not named again, up to nine in all. The
// receiver's own AP is kept.
void apply_provision(config::Settings& settings, const ProvisionRequest& request);

// Where the staged line and the "applied" mark live (NVS on the device).
class ProvisionStore {
public:
    virtual ~ProvisionStore() = default;
    virtual bool has_pending() = 0;
    virtual std::string pending() = 0;
    virtual bool stage(std::string_view line) = 0;
    virtual bool applied() = 0;
    // Records the outcome of a boot-time apply; drops the staged line when asked to.
    virtual bool finish(bool applied, bool drop_pending) = 0;
};

struct LineReply {
    std::string text;     // empty: the line was not a CUF command, say nothing
    bool reboot = false;  // restart after sending the text
};

LineReply handle_provision_line(ProvisionStore& store, std::string_view line);

enum class BootApply { Nothing, Applied, Rejected, SaveFailed };

// `save` persists the settings and returns success. Settings are changed only for Applied.
BootApply apply_pending_provision(ProvisionStore& store, config::Settings& settings,
                                  bool (*save)(const config::Settings&));

}  // namespace cuf::net
