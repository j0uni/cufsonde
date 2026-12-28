// SPDX-License-Identifier: GPL-3.0-or-later
// Settings: JSON round trip, validation, redaction, partial update.
#include <algorithm>
#include <string>

#include "check.hpp"
#include "cuf/config.hpp"

using namespace cuf::config;

static Settings sample() {
    Settings s;
    s.station = {"station-1", 60.5, 23.75, 112.5};
    s.wifi.ap = {"CUFSonde", "ap-secret-1"};
    s.wifi.networks = {{"LabWiFi", "lab \"quoted\" \\ pass"}, {"M\xC3\xB6kki", "kesamokki99"}, {"OpenNet", ""}};
    s.mqtt = {true, "mqtt.example.org", 1883, "user", "broker-secret", "sond/station-1/", 60};
    s.scan.altitude_m = 1200;
    s.radio.freq_offset_hz = -350;
    s.radio.bandwidth[static_cast<std::size_t>(Family::Dfm)] = {12500, 25000};
    s.channels = {{402'300'000, SondeKind::Rs41, true, "Jokioinen"}, {403'000'000, SondeKind::M10M20, false, ""},
                  {405'100'000, SondeKind::Dfm, true, "x"},          {404'500'000, SondeKind::Mp3h, true, "y"}};
    s.display = {2, 30, 128, 3};
    s.spectrum = {400, 20, -120, false};
    s.history.mode = 1;
    s.http.token = "bench-token-0001";
    s.board = {BoardType::Custom, {5, 39, 23, 18, 14, 21, 22, -1, 38, 34}};
    s.outputs.aprs = {false, "aprs.example", 14580, "N0TEST-11", std::string(5, '1')};
    s.update = {UpdateChannel::Dev, false, 30};
    return s;
}

static bool rejected(const std::string& json, const char* path_prefix = nullptr) {
    const ParseResult r = from_json(json);
    if (r.settings) return false;
    if (path_prefix && r.error.rfind(path_prefix, 0) != 0) {
        std::fprintf(stderr, "error was '%s', expected it to start with '%s'\n", r.error.c_str(), path_prefix);
        return false;
    }
    return true;
}

template <typename Change>
static bool invalid(Change change, const char* path_prefix) {
    Settings s = sample();
    change(s);
    const auto problem = validate(s);
    return problem && problem->rfind(path_prefix, 0) == 0 && !from_json(to_json(s)).settings;
}

int main() {
    // Defaults
    const Settings defaults;
    CHECK(!validate(defaults));
    CHECK(defaults.scan.altitude_m == 1500);
    CHECK(defaults.wifi.ap.ssid == "CUFSonde" && defaults.wifi.networks.empty() && !defaults.mqtt.enabled);
    CHECK(defaults.radio.bandwidth_for(SondeKind::Rs41) == (Bandwidth{6300, 12500}));
    CHECK(defaults.radio.bandwidth_for(SondeKind::M20) == (Bandwidth{12500, 20800}));
    {
        const ParseResult r = from_json(to_json(defaults));
        CHECK(r.settings && *r.settings == defaults);
        CHECK(from_json("{}").settings && *from_json("{}").settings == defaults);
    }

    // Round trip of every field
    const Settings s = sample();
    CHECK(!validate(s));
    const std::string full = to_json(s);
    {
        const ParseResult r = from_json(full);
        CHECK(r.settings.has_value());
        CHECK(*r.settings == s);
        CHECK(to_json(*r.settings) == full);
    }
    CHECK(full.find("\"version\":1") != std::string::npos);
    CHECK(full.find("\"freq_hz\":402300000,\"type\":\"RS41\",\"active\":true,\"name\":\"Jokioinen\"") != std::string::npos);
    for (std::size_t i = 0; i < kSondeKinds; ++i) {
        const auto kind = static_cast<SondeKind>(i);
        CHECK(sonde_kind_from(to_string(kind)) == kind);
    }
    CHECK(!sonde_kind_from("rs41"));

    // Redaction: no password in any form, but whether one is set
    const std::string shown = to_json(s, Secrets::Redact);
    CHECK(shown.find("ap-secret-1") == std::string::npos);
    CHECK(shown.find("quoted") == std::string::npos);
    CHECK(shown.find("kesamokki99") == std::string::npos);
    CHECK(shown.find("broker-secret") == std::string::npos);
    CHECK(shown.find("\"password\"") == std::string::npos);
    CHECK(shown.find("{\"ssid\":\"OpenNet\",\"password_set\":false}") != std::string::npos);
    CHECK(shown.find("{\"ssid\":\"LabWiFi\",\"password_set\":true}") != std::string::npos);
    CHECK(shown.find("\"user\":\"user\",\"password_set\":true") != std::string::npos);
    CHECK(shown.find("bench-token-0001") == std::string::npos && shown.find("\"token\"") == std::string::npos);
    CHECK(shown.find("\"http\":{\"token_set\":true}") != std::string::npos);
    CHECK(shown.find("\"passcode\"") == std::string::npos);
    CHECK(shown.find("\"passcode_set\":true") != std::string::npos);
    CHECK(to_json(Settings{}, Secrets::Redact).find("\"http\":{\"token_set\":false}") != std::string::npos);
    {
        // The token is kept when absent, set by a string, cleared by "".
        CHECK(from_json(R"({"http":{"token_set":false}})", &s).settings->http.token == "bench-token-0001");
        CHECK(from_json(R"({"http":{"token":"another-token-02"}})", &s).settings->http.token == "another-token-02");
        CHECK(from_json(R"({"http":{"token":""}})", &s).settings->http.token.empty());
        CHECK(rejected(R"({"http":{"token":"short"}})", "http.token"));
        CHECK(rejected(R"({"http":{"token":null}})", "http.token"));
    }
    {
        // Saving the redacted document back over the current settings loses nothing.
        const ParseResult r = from_json(shown, &s);
        CHECK(r.settings && *r.settings == s);
        // Without a base the secrets are simply absent.
        const ParseResult bare = from_json(shown);
        CHECK(bare.settings && bare.settings->wifi.networks[0].password.empty() && bare.settings->mqtt.password.empty());
    }
    {
        // UI edit: reorder, add a network with a password, change one, drop one.
        const ParseResult r = from_json(
            R"({"wifi":{"networks":[{"ssid":"OpenNet"},{"ssid":"LabWiFi"},{"ssid":"New","password":"newpass99"},)"
            R"({"ssid":"M\u00f6kki","password":"changed-it"}]},"mqtt":{"password":""}})",
            &s);
        CHECK(r.settings.has_value());
        const auto& n = r.settings->wifi.networks;
        CHECK(n.size() == 4 && n[0].password.empty() && n[1].password == s.wifi.networks[0].password);
        CHECK(n[2].password == "newpass99" && n[3].ssid == "M\xC3\xB6kki" && n[3].password == "changed-it");
        CHECK(r.settings->mqtt.password.empty() && r.settings->wifi.ap == s.wifi.ap);
    }
    {
        // Partial update keeps everything else.
        const ParseResult r = from_json(R"( { "scan" : { "altitude_m" : 900 }, "station":{"lat":null,"lon":null}, "future_key": [1,2,{"a":null}] } )", &s);
        Settings expected = s;
        expected.scan.altitude_m = 900;
        expected.station.lat.reset();
        expected.station.lon.reset();
        CHECK(r.settings && *r.settings == expected);
    }

    // Validation, each through validate() and through from_json()
    CHECK(invalid([](Settings& x) { x.station.name = "bad/name"; }, "station.name"));
    CHECK(invalid([](Settings& x) { x.station.name = "-lead"; }, "station.name"));
    CHECK(invalid([](Settings& x) { x.station.name = "fifteen-chars-x"; }, "station.name"));
    CHECK(invalid([](Settings& x) { x.station.lat = 91; }, "station.lat"));
    CHECK(invalid([](Settings& x) { x.station.lon.reset(); }, "station"));
    CHECK(invalid([](Settings& x) { x.station.alt_m = 9001; }, "station.alt"));
    CHECK(invalid([](Settings& x) { x.wifi.ap.password = "short"; }, "wifi.ap.password"));
    CHECK(invalid([](Settings& x) { x.wifi.ap.ssid.clear(); }, "wifi.ap.ssid"));
    CHECK(invalid([](Settings& x) { x.wifi.networks[1].password = "1234567"; }, "wifi.networks[1].password"));
    CHECK(invalid([](Settings& x) { x.wifi.networks[2].ssid = std::string(33, 'a'); }, "wifi.networks[2].ssid"));
    CHECK(invalid([](Settings& x) { x.wifi.networks[2].ssid = "LabWiFi"; }, "wifi.networks[2].ssid"));
    CHECK(invalid([](Settings& x) { x.wifi.networks[0].ssid = "tab\there"; }, "wifi.networks[0].ssid"));
    CHECK(invalid([](Settings& x) { for (int i = 0; i < 7; ++i) x.wifi.networks.push_back({"n" + std::to_string(i), ""}); }, "wifi.networks"));
    CHECK(invalid([](Settings& x) { x.mqtt.host.clear(); }, "mqtt"));
    CHECK(invalid([](Settings& x) { x.mqtt.host = "bad host"; }, "mqtt.host"));
    CHECK(invalid([](Settings& x) { x.mqtt.port = 0; }, "mqtt.port"));
    CHECK(invalid([](Settings& x) { x.mqtt.prefix = "sond/#/"; }, "mqtt.prefix"));
    CHECK(invalid([](Settings& x) { x.mqtt.prefix = "sond/x"; }, "mqtt.prefix"));
    CHECK(invalid([](Settings& x) { x.mqtt.prefix = "sond/{name}/"; }, "mqtt.prefix"));
    CHECK(invalid([](Settings& x) { x.mqtt.prefix = "{sta{station}tion}/"; }, "mqtt.prefix"));
    CHECK(invalid([](Settings& x) { x.station.battery_mah = 50001; }, "station.battery_mah"));
    CHECK(invalid([](Settings& x) { x.station.battery_mah = -1; }, "station.battery_mah"));
    {
        Settings x;
        x.station.name = "oh3-rx";
        CHECK(topic_prefix(x) == "cufsonde/oh3-rx/" && !validate(x));
        x.mqtt.prefix = "{station}/a/{station}/";
        CHECK(topic_prefix(x) == "oh3-rx/a/oh3-rx/" && !validate(x));
        x.mqtt.prefix = "sond/fixed/";
        CHECK(topic_prefix(x) == "sond/fixed/");
    }
    CHECK(invalid([](Settings& x) { x.mqtt.position_interval_s = 3601; }, "mqtt.position_interval_s"));
    CHECK(invalid([](Settings& x) { x.scan.altitude_m = -1; }, "scan.altitude_m"));
    CHECK(invalid([](Settings& x) { x.scan.import.distance_km = 701; }, "scan.import.distance_km"));
    CHECK(invalid([](Settings& x) { x.scan.import.max_age_h = 0; }, "scan.import.max_age_h"));
    CHECK(invalid([](Settings& x) { x.scan.import.interval_min = 4; }, "scan.import.interval_min"));
    CHECK(invalid([](Settings& x) { x.scan.sweep.start_khz = 399990; }, "scan.sweep.start_khz"));
    CHECK(invalid([](Settings& x) { x.scan.sweep.end_khz = 406010; }, "scan.sweep.end_khz"));
    CHECK(invalid([](Settings& x) { x.scan.sweep.end_khz = x.scan.sweep.start_khz; }, "scan.sweep.end_khz"));
    CHECK(invalid([](Settings& x) { x.scan.sweep.step_khz = 5; }, "scan.sweep.step_khz"));
    CHECK(invalid([](Settings& x) { x.scan.sweep.types.clear(); }, "scan.sweep.types"));
    CHECK(invalid([](Settings& x) { x.scan.sweep.types = {SondeKind::Rs41, SondeKind::Dfm, SondeKind::Rs41}; }, "scan.sweep.types"));
    CHECK(invalid([](Settings& x) { x.scan.sweep.types.assign(5, SondeKind::Dfm); }, "scan.sweep.types"));
    CHECK(invalid([](Settings& x) { x.radio.bandwidth[0].rx_hz = 100; }, "radio.bandwidth.rs41"));
    CHECK(invalid([](Settings& x) { x.channels[1].freq_hz = 433'000'000; }, "channels[1].freq_hz"));
    CHECK(invalid([](Settings& x) { x.channels[0].name = "seventeen chars!!"; }, "channels[0].name"));
    CHECK(invalid([](Settings& x) { x.channels.resize(25, x.channels[0]); }, "channels"));
    CHECK(invalid([](Settings& x) { x.display.tft_orient = 4; }, "display.tft_orient"));
    CHECK(invalid([](Settings& x) { x.history.mode = 3; }, "history.mode"));
    CHECK(invalid([](Settings& x) { x.http.token = "short-token"; }, "http.token"));
    CHECK(invalid([](Settings& x) { x.http.token = std::string(65, 'a'); }, "http.token"));
    CHECK(invalid([](Settings& x) { x.http.token = "has space in it"; }, "http.token"));
    {
        Settings x = s;  // disabled MQTT may have no host; nine networks are allowed
        x.mqtt.enabled = false;
        x.mqtt.host.clear();
        for (int i = 0; i < 6; ++i) x.wifi.networks.push_back({"n" + std::to_string(i), ""});
        CHECK(!validate(x) && from_json(to_json(x)).settings);
    }

    // Wrong types and malformed documents
    CHECK(rejected(R"({"mqtt":{"port":"1883"}})", "mqtt.port"));
    CHECK(rejected(R"({"mqtt":{"port":70000}})", "mqtt.port"));
    CHECK(rejected(R"({"mqtt":{"enabled":1}})", "mqtt.enabled"));
    CHECK(rejected(R"({"scan":{"altitude_m":1500.5}})", "scan.altitude_m"));
    CHECK(rejected(R"({"scan":{"mode":"both"}})", "scan.mode") && rejected(R"({"scan":{"mode":1}})", "scan.mode"));
    CHECK(rejected(R"({"scan":{"follow":"high"}})", "scan.follow"));
    CHECK(rejected(R"({"scan":{"sweep":{"types":"RS41"}}})", "scan.sweep.types"));
    CHECK(rejected(R"({"scan":{"sweep":{"types":["RS41","RS99"]}}})", "scan.sweep.types"));
    CHECK(rejected(R"({"scan":{"sweep":{"types":[41]}}})", "scan.sweep.types"));
    CHECK(rejected(R"({"scan":{"sweep":{"step_khz":0}}})", "scan.sweep.step_khz"));
    {
        // Defaults, a partial update, and the round trip of the three finding techniques.
        const Settings d;
        CHECK(d.scan.mode == ScanMode::List && d.scan.follow == Follow::Descending && !d.scan.import.enabled);
        CHECK(from_json(R"({"scan":{"follow":"first"}})").settings->scan.follow == Follow::First);
        CHECK(d.scan.sweep.start_khz == 400000 && d.scan.sweep.end_khz == 406000 && d.scan.sweep.step_khz == 100);
        CHECK(d.scan.sweep.types == std::vector<SondeKind>{SondeKind::Rs41});
        CHECK(d.scan.import.distance_km == 150 && d.scan.import.max_age_h == 2 && d.scan.import.interval_min == 15);
        const ParseResult r = from_json(R"({"scan":{"mode":"sweep","import":{"enabled":true,"distance_km":300},"sweep":{"step_khz":10,"types":["RS41","DFM","M10M20"]}}})", &d);
        CHECK(r.settings);
        const Scan& sc = r.settings->scan;
        CHECK(sc.mode == ScanMode::Sweep && sc.import.enabled && !sc.imports() && sc.import.distance_km == 300 && sc.import.max_age_h == 2);
        CHECK(sc.sweep.step_khz == 10 && sc.sweep.start_khz == 400000 && sc.altitude_m == 1500);
        CHECK((sc.sweep.types == std::vector<SondeKind>{SondeKind::Rs41, SondeKind::Dfm, SondeKind::M10M20}));
        CHECK(*from_json(to_json(*r.settings)).settings == *r.settings);
        CHECK(to_json(d).find(R"("manual_lock_min":15,"rs92_orbits":true,"import":{"enabled":false,"distance_km":150,"max_age_h":2,"interval_min":15},"sweep":{"start_khz":400000,"end_khz":406000,"step_khz":100,"types":["RS41"]})") != std::string::npos);
        // A document from before these keys existed keeps working.
        CHECK(from_json(R"({"scan":{"altitude_m":1200,"norx_timeout_s":20}})").settings->scan.mode == ScanMode::List);
        // Stored by a build with three switches: the sweep only when the list was off.
        const auto old = [](const char* scan) { return from_json(std::string(R"({"scan":)") + scan + "}").settings->scan; };
        CHECK(old(R"({"list":true,"import":{"enabled":true},"sweep":{"enabled":true},"skip_high":true})").imports());
        CHECK(old(R"({"list":false,"sweep":{"enabled":true}})").mode == ScanMode::Sweep);
        CHECK(old(R"({"list":false,"sweep":{"enabled":false}})").mode == ScanMode::List);
        CHECK(old(R"({"skip_high":false})").follow == Follow::First && old(R"({"skip_high":true})").follow == Follow::Descending);
        CHECK(old(R"({"norx_timeout_s":20})").manual_lock_min == 15 && old(R"({"norx_timeout_s":-1})").manual_lock_min == 0);
        CHECK(old(R"({"norx_timeout_s":-1,"manual_lock_min":5})").manual_lock_min == 5);
        CHECK(rejected(R"({"scan":{"manual_lock_min":-1}})", "scan.manual_lock_min"));
        CHECK(old(R"({"mode":"list","list":false,"sweep":{"enabled":true},"follow":"descending","skip_high":false})") == Scan{});
        CHECK(*from_json(R"({"scan":{"list":false,"skip_high":false,"sweep":{"enabled":true}}})", &d).settings == d);  // not in a patch
    }
    CHECK(rejected(R"({"station":{"lat":"61"}})", "station.lat"));
    CHECK(rejected(R"({"wifi":[]})", "wifi"));
    {
        const auto out = from_json(R"({"outputs":{"rdz_app":true,"sd_card":true,"chasemapper":{"enabled":true,"host":"192.0.2.7","port":55673}}})");
        CHECK(out.settings && out.settings->outputs == (Outputs{true, {true, "192.0.2.7", 55673}, true}));
        CHECK(*from_json(to_json(*out.settings)).settings == *out.settings);
        CHECK(to_json(Settings{}).find(R"("outputs":{"rdz_app":false,"chasemapper":{"enabled":false,"host":"","port":55672},"sd_card":false,"aprs":{"enabled":false,"host":"radiosondy.info","port":14580,"callsign":"","passcode":""}})") != std::string::npos);
        CHECK(rejected(R"({"outputs":{"chasemapper":{"enabled":true}}})", "outputs.chasemapper.host"));
        CHECK(rejected(R"({"outputs":{"chasemapper":{"host":"a b"}}})", "outputs.chasemapper.host"));
        CHECK(rejected(R"({"outputs":{"chasemapper":{"port":0}}})", "outputs.chasemapper.port"));
        CHECK(rejected(R"({"outputs":{"rdz_app":1}})", "outputs.rdz_app"));
    }
    {
        const auto old = from_json(R"({"version":1,"outputs":{"rdz_app":true}})");
        CHECK(old.settings && old.settings->board == Board{} && old.settings->outputs.aprs == Aprs{} &&
              old.settings->update == Update{});
        Settings board;
        board.board.pins.radio_sck = 5;  // unused for auto
        CHECK(to_json(board, Secrets::Include).find("\"radio_sck\":5") != std::string::npos);
        CHECK(to_json(board, Secrets::Redact).find("\"radio_sck\":5") != std::string::npos);
        CHECK(encode_for_store(board)->find("\"pins\"") == std::string::npos);
        CHECK(from_json(*encode_for_store(board)).settings->board == Board{});
        CHECK(encode_for_store(s)->find("\"radio_sck\":5") != std::string::npos);
        CHECK(from_json(*encode_for_store(s)).settings == s);
        for (auto type : {"auto", "tbeam", "tbeam_07", "lora32_v21", "m5_core", "m5_core2", "cyd"}) {
            std::string patch = R"({"board":{"type":")" + std::string(type) + R"("}})";
            const auto result = from_json(patch);
            CHECK(result.settings && to_string(result.settings->board.type) == type);
        }
        CHECK(rejected(R"({"board":{"type":"custom"}})", "board.pins.radio_sck"));
        CHECK(rejected(R"({"board":{"type":"other"}})", "board.type"));
        CHECK(rejected(R"({"board":{"pins":{"radio_sck":6}}})", "board.pins.radio_sck"));
        CHECK(rejected(R"({"board":{"pins":{"gps_rx":40}}})", "board.pins.gps_rx"));
        CHECK(rejected(R"({"board":{"pins":{"oled_reset":34}}})", "board.pins.oled_reset"));
        CHECK(invalid([](Settings& x) { x.board.pins.radio_cs = x.board.pins.radio_sck; }, "board.pins.radio_cs"));
        CHECK(invalid([](Settings& x) { x.board.pins.radio_miso = -1; }, "board.pins.radio_miso"));
        const auto lower = from_json(R"({"outputs":{"aprs":{"callsign":"n0test-11","passcode_set":false}}})", &s);
        CHECK(lower.settings && lower.settings->outputs.aprs == s.outputs.aprs);
        CHECK(rejected(R"({"outputs":{"aprs":{"enabled":true}}})", "outputs.aprs.callsign"));
        CHECK(rejected(R"({"outputs":{"aprs":{"enabled":true,"callsign":"N0TEST"}}})", "outputs.aprs.passcode"));
        CHECK(rejected(R"({"outputs":{"aprs":{"enabled":true,"host":""}}})", "outputs.aprs.host"));
        CHECK(invalid([](Settings& x) { x.outputs.aprs.passcode = "-123"; }, "outputs.aprs.passcode"));
        CHECK(invalid([](Settings& x) { x.outputs.aprs.passcode = "123456"; }, "outputs.aprs.passcode"));
        for (const char* call : {"AB", "ABCDEFGHIJ", "N0-1-2", "N0-", "N0-X", "N0-16", "-11", "A B"})
            CHECK(invalid([&](Settings& x) { x.outputs.aprs.callsign = call; }, "outputs.aprs.callsign"));
        CHECK(rejected(R"({"update":{"channel":"nightly"}})", "update.channel"));
        CHECK(rejected(R"({"update":{"auto":0}})", "update.auto"));
        CHECK(rejected(R"({"update":{"interval_days":31}})", "update.interval_days"));
        CHECK(rejected(R"({"update":{"interval_days":0}})", "update.interval_days"));
    }
    {
        const auto at = [](const std::string& url, const char* type = "tawhiri") {
            return R"({"prediction":{"type":")" + std::string(type) + R"(","url":")" + url + R"("}})";
        };
        const auto out = from_json(at("http://192.0.2.10:8000/api/v1/"));
        CHECK(out.settings && out.settings->prediction == (Prediction{PredictionKind::Tawhiri, "http://192.0.2.10:8000/api/v1/"}));
        CHECK(*from_json(to_json(*out.settings)).settings == *out.settings);
        CHECK(to_json(Settings{}).find(R"("prediction":{"type":"sonde","url":""})") != std::string::npos);
        CHECK(from_json(at("https://wind.example", "open_meteo")).settings && from_json(at("", "open_meteo")).settings && from_json(at("", "off")).settings);
        for (const char* bad : {"", "wind.example", "ftp://wind.example", "http://", "http:///x", "http://:80/", "http://a@b/", "http://a/?x=1", "http://a/ b", "http://a/\\r\\nX", "http://a/#x"})
            CHECK(rejected(at(bad).c_str(), "prediction.url"));
        CHECK(rejected(at("http://" + std::string(121, 'a')).c_str(), "prediction.url"));
        CHECK(rejected(at("", "sondehub").c_str(), "prediction.type"));
    }
    CHECK(rejected(R"({"wifi":{"networks":{}}})", "wifi.networks"));
    CHECK(rejected(R"({"channels":[{"freq_hz":402300000,"type":"RS99"}]})", "channels[0].type"));
    CHECK(rejected(R"({"channels":[{"type":"RS41"}]})", "channels[0].freq_hz"));
    CHECK(rejected(R"({"version":2})", "version"));
    CHECK(rejected("[]", "settings"));
    CHECK(rejected(""));
    CHECK(rejected("{} x"));
    CHECK(rejected(R"({"a":1,})"));
    CHECK(rejected(R"({"a":01})"));
    CHECK(rejected(R"({"a":"\ud800"})"));
    CHECK(rejected("{\"a\":\"line\nbreak\"}"));
    CHECK(rejected(R"({"a":[[[[[[[[[[1]]]]]]]]]]})"));
    CHECK(rejected(std::string(20000, ' ') + "{}"));

    // The largest valid settings without escapes fit the stored-document limit.
    {
        Settings big = s;
        big.wifi.ap = {std::string(32, 'A'), std::string(63, 'p')};
        big.wifi.networks.clear();
        for (int i = 0; i < 9; ++i) big.wifi.networks.push_back({std::string(31, 'S') + char('0' + i), std::string(63, 'p')});
        big.mqtt.host = std::string(63, 'h');
        big.mqtt.user = big.mqtt.password = std::string(63, 'u');
        big.mqtt.prefix = std::string(62, 't') + "/";
        big.mqtt.enabled = false;
        big.mqtt.port = 65535;
        big.mqtt.report_interval_s = 86400;
        big.mqtt.position_interval_s = 3600;
        big.station = {std::string(14, 's'), -89.5, -179.5, -499.5, false, 50000};
        big.http.token = std::string(64, 'k');
        big.outputs.chasemapper.host = std::string(63, 'c');
        big.outputs.aprs = {false, std::string(63, 'a'), 65535, "N00000-15", std::string(5, '1')};
        big.board = {BoardType::Custom, {12, 39, 13, 14, 15, 16, 17, 18, 38, 34}};
        big.update = {UpdateChannel::Prod, false, 30};
        big.prediction = {PredictionKind::OpenMeteo, "http://" + std::string(120, 'u')};
        big.scan.mode = ScanMode::Sweep;
        big.scan.altitude_m = 40000;
        big.scan.manual_lock_min = 1440;
        big.scan.rs92_orbits = false;
        big.scan.import = {false, 700, 48, 1440};
        big.scan.sweep.step_khz = 1000;
        big.scan.sweep.types = {SondeKind::M10M20, SondeKind::Mp3h, SondeKind::Rs41, SondeKind::Rs92};
        big.radio.freq_offset_hz = -100000;
        big.radio.bandwidth.fill({250000, 250000});
        big.display = {2, 3600, 255, 3};
        big.spectrum = {410, 100, -150, false};
        big.channels.assign(kMaxChannels, {405'900'000, SondeKind::M10M20, false, std::string(16, 'n')});
        CHECK(!validate(big));
        const auto stored = encode_for_store(big);
        std::printf("largest settings document without escapes: %zu bytes\n", to_json(big, Secrets::Stored).size());
        CHECK(stored && stored->size() <= kMaxJsonBytes);
        CHECK(from_json(*stored).settings == big);

        std::size_t spare = kMaxJsonBytes - stored->size();
        for (auto& net : big.wifi.networks) {
            const auto used = std::min(spare, net.password.size());
            net.password.replace(0, used, used, '\\');
            spare -= used;
        }
        const auto at_cap = encode_for_store(big);
        CHECK(spare == 0 && at_cap && at_cap->size() == kMaxJsonBytes);
        big.wifi.ap.password[0] = '"';
        const auto escaped = to_json(big, Secrets::Stored);
        CHECK(!validate(big) && escaped.size() == kMaxJsonBytes + 1);
        CHECK(from_json(escaped).settings == big);  // the writer did not cut any field
        CHECK(!encode_for_store(big));             // the size check used by save()
    }

    std::printf("CUFSonde settings JSON: %d checks passed\n", g_checks);
}
