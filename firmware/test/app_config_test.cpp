// SPDX-License-Identifier: GPL-3.0-or-later
// PUT /api/config in the application: patch merge with field-named errors, what a change
// applies live and what needs a restart, and the settings -> receiver conversions.
#include <cstdio>

#include "check.hpp"
#include "config_apply.hpp"
#include "convert.hpp"

using namespace cuf;
using namespace cuf::app;

static config::Settings base() {
    config::Settings s;
    s.station = {"oh3xyz-1", 60.49, 23.8, 112.0};
    s.wifi.networks = {{"bench", "bench-secret-1"}};
    s.mqtt = {true, "broker.example", 1883, "rx", "broker-secret", "sond/oh3xyz-1/", 60};
    s.channels = {{402700000, config::SondeKind::Dfm, true, ""}, {403500000, config::SondeKind::Rs41, true, "Jokioinen"}};
    return s;
}

static ConfigChange change(const char *patch) {
    const config::Settings before = base();
    const PatchResult r = mergePatch(patch, before);
    if (!r.settings) {
        std::fprintf(stderr, "patch refused: %s: %s\n", r.field.c_str(), r.message.c_str());
        std::exit(1);
    }
    return diffSettings(before, *r.settings);
}

int main() {
    const config::Settings before = base();

    // ---- merge ------------------------------------------------------------------------------
    {
        const PatchResult r = mergePatch(R"({"scan":{"altitude_m":900}})", before);
        CHECK(r.settings && r.settings->scan.altitude_m == 900 && r.field.empty());
        CHECK(r.settings->mqtt.password == "broker-secret" && r.settings->wifi.networks[0].password == "bench-secret-1");
    }
    {
        // The redacted document saved back unchanged changes nothing.
        const PatchResult r = mergePatch(config::to_json(before, config::Secrets::Redact), before);
        CHECK(r.settings && *r.settings == before && !diffSettings(before, *r.settings).any());
    }
    {
        PatchResult r = mergePatch(R"({"mqtt":{"port":70000},"scan":{"altitude_m":900}})", before);
        CHECK(!r.settings && r.field == "mqtt.port" && !r.message.empty());
        r = mergePatch(R"({"channels":[{"freq_hz":433900000,"type":"RS41"}]})", before);
        CHECK(!r.settings && r.field == "channels[0].freq_hz");
        r = mergePatch(R"({"wifi":{"ap":{"password":"short"}}})", before);
        CHECK(!r.settings && r.field == "wifi.ap.password");
        r = mergePatch(R"({"http":{"token":"short"}})", before);
        CHECK(!r.settings && r.field == "http.token");
        r = mergePatch(R"({"scan":)", before);
        CHECK(!r.settings && !r.message.empty());
    }

    // ---- what a change needs ------------------------------------------------------------------
    {
        ConfigChange c = change(R"({"scan":{"altitude_m":900}})");
        CHECK(c.receiver && c.presentation && !c.channels && !c.restart);
        c = change(R"({"scan":{"manual_lock_min":60}})");
        CHECK(c.receiver && !c.channels && !c.restart);
        c = change(R"({"channels":[{"freq_hz":404300000,"type":"M20","active":true,"name":"x"}]})");
        CHECK(c.channels && !c.receiver && !c.restart);
        c = change(R"({"spectrum":{"start_mhz":402,"channel_khz":25}})");
        CHECK(c.receiver && !c.restart);
        c = change(R"({"spectrum":{"noise_floor_dbm":-110}})");
        CHECK(!c.receiver && c.presentation && !c.restart);
        c = change(R"({"station":{"lat":60.1,"lon":24.9}})");
        CHECK(c.presentation && !c.restart && !c.receiver);
        c = change(R"({"http":{"token":"bench-token-0001"}})");
        CHECK(c.presentation && !c.restart);
        c = change(R"({"mqtt":{"report_interval_s":30}})");
        CHECK(c.presentation && !c.restart);

        c = change(R"({"mqtt":{"position_interval_s":5}})");
        CHECK(c.presentation && !c.restart);
        c = change(R"({"station":{"gps":false}})");  // the module's supply is switched at boot
        CHECK(c.restart && !c.presentation);

        c = change(R"({"outputs":{"rdz_app":true}})");
        CHECK(c.restart && !c.receiver && !c.presentation);
        CHECK(change(R"({"outputs":{"chasemapper":{"enabled":true,"host":"chase.example"}}})").restart);
        CHECK(change(R"({"outputs":{"aprs":{"enabled":true,"callsign":"N0TEST","passcode":"1"}}})").restart);
        CHECK(change(R"({"board":{"type":"tbeam"}})").restart);
        c = change(R"({"update":{"channel":"dev","auto":false,"interval_days":30}})");
        CHECK(c.presentation && !c.restart && !c.receiver);
        c = change(R"({"scan":{"rs92_orbits":false}})");
        CHECK(c.any() && !c.restart && !c.finding);

        // The ways of finding sondes: applied at once, no restart.
        c = change(R"({"scan":{"mode":"sweep"}})");
        CHECK(c.finding && c.receiver && c.presentation && !c.restart && !c.channels);
        c = change(R"({"scan":{"sweep":{"step_khz":50}}})");
        CHECK(c.finding && c.receiver && !c.restart);
        c = change(R"({"scan":{"import":{"enabled":true,"distance_km":300}}})");
        CHECK(c.finding && !c.restart);
        CHECK(!change(R"({"scan":{"sweep":{"types":["RS41"]},"mode":"list"}})").any());
        CHECK(!change(R"({"scan":{"altitude_m":900}})").finding);
        CHECK(change(R"({"station":{"name":"field-2"}})").restart);
        CHECK(change(R"({"wifi":{"networks":[{"ssid":"bench"},{"ssid":"field","password":"field-pass-1"}]}})").restart);
        CHECK(change(R"({"wifi":{"ap":{"password":"new-ap-secret"}}})").restart);
        CHECK(change(R"({"mqtt":{"host":"b2.example"}})").restart);
        CHECK(change(R"({"mqtt":{"password":""}})").restart);
        CHECK(change(R"({"radio":{"freq_offset_hz":-350}})").restart);
        CHECK(change(R"({"radio":{"bandwidth":{"dfm":{"rx_hz":12500}}}})").restart);
        CHECK(change(R"({"display":{"tft_orient":3}})").restart);
        // Unchanged values are no change at all.
        CHECK(!change(R"({"mqtt":{"host":"broker.example"},"wifi":{"networks":[{"ssid":"bench"}]}})").any());
        // A mixed change reports both.
        c = change(R"({"scan":{"altitude_m":900},"mqtt":{"enabled":false}})");
        CHECK(c.receiver && c.restart);
    }

    // An escaped patch can fit the transport and pass validation, while its merged settings
    // exceed the NVS limit. The rejection leaves both the stored and live settings alone.
    {
        config::Settings current = before;
        auto edited = current;
        edited.wifi.ap.password.assign(63, '"');
        edited.wifi.networks.clear();
        for (int i = 0; i < 9; ++i)
            edited.wifi.networks.push_back({std::string(31, 'S') + char('0' + i), std::string(63, '\\')});
        edited.channels.assign(config::kMaxChannels, {405'900'000, config::SondeKind::M10M20, false, std::string(16, '"')});
        const auto patch = config::to_json(edited);
        CHECK(config::from_json(patch, &current).settings == edited);
        CHECK(!config::encode_for_store(edited));
        bool saved = false;
        ConfigChange result;
        const auto reply = storePatch(patch, current, [&](const config::Settings &) { saved = true; return true; }, result);
        CHECK(reply.result.code == http::ResultCode::Invalid && reply.result.field == "settings");
        CHECK(!saved && current == before && !result.any());
    }

    // ---- conversions --------------------------------------------------------------------------
    {
        for (std::size_t i = 0; i < kSondeTypeCount; ++i) {
            const auto type = static_cast<SondeType>(i);
            CHECK(toSondeType(toSondeKind(type)) == type);
        }
        CHECK(apiTypeName(SondeType::M10M20) == "M10M20" && apiTypeName(SondeType::Mp3h) == "MP3H");
        CHECK(toSondeType(http::SondeType::M20) == SondeType::M20 && toSondeType(http::SondeType::Dfm) == SondeType::Dfm);

        const std::vector<Channel> list = toChannels(before);
        CHECK(list.size() == 2 && list[0].frequencyHz == 402700000 && list[0].type == SondeType::Dfm);
        CHECK(list[1].type == SondeType::Rs41 && list[1].active && list[1].launchsite.view() == "Jokioinen");

        config::Settings s = before;
        ReceiverSettings rs = toReceiverSettings(s);
        CHECK(isValid(rs) && rs.lockAltitudeM == 1500.0f && rs.manualLockMs == 900000);
        // Defaults give rdz's sweep: 400..406.05 MHz in 121 columns of 50 kHz, 10 kHz steps.
        CHECK(rs.spectrum.startHz == 400000000 && rs.spectrum.hopHz == 10000 && rs.spectrum.samplesPerBin == 5);
        CHECK(rs.spectrum.bins == 121);
        s.scan.altitude_m = 0;
        s.scan.manual_lock_min = 0;
        rs = toReceiverSettings(s);
        CHECK(rs.lockAltitudeM == 0.0f && rs.manualLockMs == 0);
        for (const int khz : {3, 5, 10, 25, 50, 100}) {
            s.spectrum.channel_khz = khz;
            rs = toReceiverSettings(s);
            CHECK(isValid(rs));
            const std::uint32_t span = std::uint32_t(rs.spectrum.bins) * rs.spectrum.samplesPerBin * rs.spectrum.hopHz;
            CHECK(span >= 5800000 && span <= 6200000);
        }
        // Steps too fine for the whole band (more than 2405 of them) sweep its lower part.
        s.spectrum.channel_khz = 1;
        rs = toReceiverSettings(s);
        CHECK(isValid(rs) && rs.spectrum.bins == 48 && rs.spectrum.samplesPerBin == 50);

        // The sweep scan: off by default with the 400..406 MHz, 100 kHz, RS41 plan ready.
        rs = toReceiverSettings(before);
        CHECK(!rs.lockAnySonde);
        s = before;
        s.scan.follow = config::Follow::First;
        CHECK(toReceiverSettings(s).lockAnySonde && change(R"({"scan":{"follow":"first"}})").receiver && change(R"({"scan":{"follow":"first"}})").presentation);
        CHECK(!rs.sweepScan.enabled && rs.sweepScan.startHz == 400000000 && rs.sweepScan.endHz == 406000000);
        CHECK(rs.sweepScan.stepHz == 100000 && rs.sweepScan.typeCount == 1 && rs.sweepScan.types[0] == SondeType::Rs41);
        s = before;
        s.scan.mode = config::ScanMode::Sweep;
        s.scan.sweep = {402000, 404000, 10, {config::SondeKind::Dfm, config::SondeKind::M10M20}};
        rs = toReceiverSettings(s);
        CHECK(isValid(rs) && rs.sweepScan.enabled && rs.sweepScan.startHz == 402000000 && rs.sweepScan.endHz == 404000000);
        CHECK(rs.sweepScan.stepHz == 10000 && rs.sweepScan.typeCount == 2);
        CHECK(rs.sweepScan.types[0] == SondeType::Dfm && rs.sweepScan.types[1] == SondeType::M10M20);

        s.radio.bandwidth[static_cast<std::size_t>(config::Family::Dfm)] = {12500, 25000};
        const DecoderBandwidths bw = toBandwidths(s);
        CHECK(bw.dfm == (DecoderBandwidth{12500, 25000}) && bw.rs41 == (DecoderBandwidth{6300, 12500}));
        CHECK(bw.m10m20 == (DecoderBandwidth{12500, 20800}) && bw == toBandwidths(s) && !(bw == DecoderBandwidths{}));
    }

    std::printf("CUFSonde application config: %d checks passed\n", g_checks);
}
