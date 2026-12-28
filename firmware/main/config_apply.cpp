// SPDX-License-Identifier: GPL-3.0-or-later
#include "config_apply.hpp"

namespace cuf::app {

PatchResult mergePatch(std::string_view patch, const config::Settings &current) {
    PatchResult out;
    config::ParseResult parsed = config::from_json(patch, &current);
    if (parsed.settings) {
        if (!config::encode_for_store(*parsed.settings)) {
            out.field = "settings";
            out.message = "too large to store; shorten the channel or network list";
            return out;
        }
        out.settings = std::move(parsed.settings);
        return out;
    }
    // config reports "path: reason"; a syntax error has no path.
    const std::size_t colon = parsed.error.find(": ");
    if (colon == std::string::npos) {
        out.message = parsed.error.empty() ? "not acceptable" : parsed.error;
    } else {
        out.field = parsed.error.substr(0, colon);
        out.message = parsed.error.substr(colon + 2);
    }
    return out;
}

ConfigChange diffSettings(const config::Settings &before, const config::Settings &after) {
    ConfigChange change;
    change.channels = before.channels != after.channels;
    change.finding = before.scan.mode != after.scan.mode || before.scan.import != after.scan.import ||
                     before.scan.sweep != after.scan.sweep;
    change.receiver = before.scan != after.scan || before.spectrum.start_mhz != after.spectrum.start_mhz ||
                      before.spectrum.channel_khz != after.spectrum.channel_khz;

    config::Mqtt mqttBefore = before.mqtt;
    mqttBefore.report_interval_s = after.mqtt.report_interval_s;
    mqttBefore.position_interval_s = after.mqtt.position_interval_s;
    change.restart = before.station.name != after.station.name || before.station.gps != after.station.gps ||
                     before.wifi != after.wifi || before.board != after.board ||
                     mqttBefore != after.mqtt || before.outputs != after.outputs || before.radio != after.radio || before.display != after.display;

    config::Station stationBefore = before.station;
    stationBefore.name = after.station.name;
    stationBefore.gps = after.station.gps;
    change.presentation = stationBefore != after.station || before.scan.altitude_m != after.scan.altitude_m ||
                          before.scan.follow != after.scan.follow ||
                          before.mqtt.report_interval_s != after.mqtt.report_interval_s ||
                          before.prediction != after.prediction || before.update != after.update ||
                          before.mqtt.position_interval_s != after.mqtt.position_interval_s ||
                          before.http != after.http || before.spectrum != after.spectrum ||
                          before.history != after.history || change.channels || change.finding;
    return change;
}

http::ConfigResult storePatch(std::string_view patch, config::Settings &settings,
                              const std::function<bool(const config::Settings &)> &save, ConfigChange &change) {
    http::ConfigResult out;
    change = {};
    PatchResult merged = mergePatch(patch, settings);
    if (!merged.settings) {
        out.result = {http::ResultCode::Invalid, std::move(merged.message), std::move(merged.field)};
        return out;
    }
    const ConfigChange found = diffSettings(settings, *merged.settings);
    if (!found.any()) return out;  // nothing differs: no flash write
    if (!save || !save(*merged.settings)) {
        out.result = {http::ResultCode::Busy, "settings could not be stored; nothing was changed", {}};
        return out;
    }
    settings = std::move(*merged.settings);
    change = found;
    out.restart_required = found.restart;
    return out;
}

net::ConfigReply toConsoleReply(const http::ConfigResult &result) {
    net::ConfigReply out;
    switch (result.result.code) {
        case http::ResultCode::Ok:
            out.restart = result.restart_required;
            break;
        case http::ResultCode::TooLarge:  // only a firmware upload gives this
        case http::ResultCode::NotSupported:  // update control command
        case http::ResultCode::Busy:
            out.code = net::ConfigReply::Code::Storage;
            break;
        case http::ResultCode::Invalid:
            out.code = result.result.field.empty() ? net::ConfigReply::Code::Json : net::ConfigReply::Code::Field;
            out.field = result.result.field;
            out.message = result.result.message;
            break;
    }
    return out;
}

}  // namespace cuf::app
