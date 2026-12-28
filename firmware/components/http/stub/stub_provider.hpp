// SPDX-License-Identifier: GPL-3.0-or-later
// In-memory Provider for host tests and bench bring-up of the HTTP server without the rest
// of the firmware. Not part of the firmware build: nothing under components/http includes it.
#pragma once

#include <string>
#include <vector>

#include "cuf/http_provider.hpp"
#include "cuf/http_request.hpp"

namespace cuf::http {

class StubProvider final : public Provider {
public:
    std::string token;                     // empty: writes are open
    std::vector<ControlCommand> commands;  // accepted commands, oldest first
    std::vector<std::string> patches;      // accepted config patches
    bool has_spectrum = false;
    bool busy = false;

    std::string state_json() override {
        std::string out =
            R"({"seq":0,"device":{"name":"CUFSonde","version":"stub","target":"host",)"
            R"("radio":"none","station":null,"uptime":0,"bootId":"00000000"},)"
            R"("receiver":{"mode":")";
        out += mode_;
        out += R"(","channel":null,"freq":null,"type":null,"lock":"none","lockSer":null,)"
               R"("scanAltitude":1500},)"
               R"("position":{"source":"none","lat":null,"lon":null,"alt":null,"sats":null,)"
               R"("hs":null,"dir":null,"hdop":null,"age":null,"gps":null},)"
               R"("network":{"wifi":{"mode":"ap","ssid":"CUFSonde","ip":"192.168.4.1",)"
               R"("rssi":null},"mqtt":{"state":"disabled"}},)"
               R"("feeds":{"app":"off","chasemapper":"off","sd":null,"sdFree":null,)"
               R"("orbits":"off","orbitSats":null,"orbitAge":null,"aprs":"off"},)"
               R"("update":{"supported":false,"channel":"prod","auto":true,"state":"idle","available":null,)"
               R"("progress":null,"error":null,"checkedAge":null,"nextCheck":null},)"
               R"("auth":{"tokenRequired":)";
        out += token.empty() ? "false" : "true";
        out += R"(},"sondes":[]})";
        return out;
    }

    std::string config_json() override {
        // The settings schema of cuf::config::to_json(..., Secrets::Redact), defaults.
        std::string out =
            R"({"version":1,"board":{"type":"auto","pins":{"radio_sck":-1,"radio_miso":-1,"radio_mosi":-1,)"
            R"("radio_cs":-1,"radio_reset":-1,"oled_sda":-1,"oled_scl":-1,"oled_reset":-1,"button":-1,"gps_rx":-1}},)"
            R"("station":{"name":"cufsonde","lat":null,"lon":null,"alt":null,"gps":true},)"
            R"("wifi":{"ap":{"ssid":"CUFSonde","password_set":true},"networks":[]},)"
            R"("mqtt":{"enabled":false,"host":"","port":1883,"user":"","password_set":false,)"
            R"("prefix":"cufsonde/","report_interval_s":60,"position_interval_s":0},)"
            R"("outputs":{"rdz_app":false,"chasemapper":{"enabled":false,"host":"","port":55672},"sd_card":false,)"
            R"("aprs":{"enabled":false,"host":"radiosondy.info","port":14580,"callsign":"","passcode_set":false}},)"
            R"("scan":{"altitude_m":1500,"manual_lock_min":15},"radio":{"freq_offset_hz":0},)"
            R"("channels":[],"update":{"channel":"prod","auto":true,"interval_days":7},"http":{"token_set":)";
        out += token.empty() ? "false" : "true";
        out += "}}";
        return out;
    }

    ConfigResult apply_config(std::string_view patch) override {
        if (busy) return {{ResultCode::Busy, "busy", {}}, false};
        if (patch.find("\"port\":0") != std::string_view::npos) {
            return {{ResultCode::Invalid, "port must be 1 to 65535", "mqtt.port"}, false};
        }
        patches.emplace_back(patch);
        return {{}, patch.find("\"wifi\"") != std::string_view::npos};
    }

    Result control(const ControlCommand& command) override {
        if (busy) return {ResultCode::Busy, "busy", {}};
        if (command.channel && *command.channel > 3) {
            return {ResultCode::Invalid, "no such channel", "channel"};
        }
        if (command.kind == ControlKind::UpdateCheck || command.kind == ControlKind::UpdateInstall)
            return {ResultCode::NotSupported, "this build cannot update itself", {}};
        commands.push_back(command);
        switch (command.kind) {
            case ControlKind::Scan: mode_ = "scan"; break;
            case ControlKind::Receive: mode_ = "receive"; break;
            case ControlKind::Spectrum: mode_ = "spectrum"; has_spectrum = true; break;
            case ControlKind::Reboot: break;
            case ControlKind::UpdateCheck:
            case ControlKind::UpdateInstall: break;
        }
        return {};
    }

    std::optional<std::string> spectrum_json() override {
        if (!has_spectrum) return std::nullopt;
        return R"({"start":400.0,"step":0.01,"rssi":[-120.0,null,-90.5],"noiseFloor":null,)"
               R"("peak":null,"age":0.0})";
    }

    bool token_configured() override { return !token.empty(); }

    FirmwareResult install_firmware(std::size_t size, const BodyReader& read) override {
        std::uint8_t buffer[64];
        for (std::size_t got = 0; got < size;) {
            const int n = read(buffer, sizeof buffer);
            if (n <= 0) return {{ResultCode::Invalid, "incomplete", {}}, {}, {}};
            got += static_cast<std::size_t>(n);
        }
        return {{}, "stub", "00000000"};
    }

    FirmwareResult install_pages(std::size_t size, const BodyReader& read) override {
        return install_firmware(size, read);
    }

    bool write_allowed(std::string_view bearer) override {
        return token.empty() || constant_time_equal(bearer, token);
    }

private:
    std::string mode_ = "idle";
};

}  // namespace cuf::http
