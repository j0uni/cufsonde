// SPDX-License-Identifier: GPL-3.0-or-later
// Validation and JSON form of the settings. The field rules for station name, position,
// broker host, port and prefix are those of the USB provisioning protocol,
// so a document accepted there is accepted here.
#include "cuf/config.hpp"

#include <cmath>
#include <cstdio>
#include <initializer_list>

#include "cuf/config_json.hpp"

namespace cuf::config {

namespace {

constexpr std::string_view kKindNames[kSondeKinds] = {"RS41", "RS92", "DFM", "M10M20", "M10", "M20", "MP3H"};
constexpr std::string_view kFamilyKeys[kFamilies] = {"rs41", "rs92", "dfm", "m10m20", "mp3h"};
constexpr std::string_view kBoardNames[] = {
    "auto", "tbeam", "tbeam_07", "lora32_v21", "m5_core", "m5_core2", "cyd", "custom"};

struct PinField {
    std::string_view key;
    int BoardPins::*value;
    bool required;
    bool output;
};
constexpr PinField kPins[] = {
    {"radio_sck", &BoardPins::radio_sck, true, true},
    {"radio_miso", &BoardPins::radio_miso, true, false},
    {"radio_mosi", &BoardPins::radio_mosi, true, true},
    {"radio_cs", &BoardPins::radio_cs, true, true},
    {"radio_reset", &BoardPins::radio_reset, false, true},
    {"oled_sda", &BoardPins::oled_sda, false, true},
    {"oled_scl", &BoardPins::oled_scl, false, true},
    {"oled_reset", &BoardPins::oled_reset, false, true},
    {"button", &BoardPins::button, false, false},
    {"gps_rx", &BoardPins::gps_rx, false, false},
};

using Error = std::optional<std::string>;

Error problem(std::string_view path, std::string_view reason) {
    return std::string(path) + ": " + std::string(reason);
}

bool printable_utf8(std::string_view text) {
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) return false;
    }
    return json::is_utf8(text);
}

bool in_range(double value, double low, double high) {
    return std::isfinite(value) && value >= low && value <= high;
}

Error check_network(const std::string& path, const Network& net) {
    if (net.ssid.empty() || net.ssid.size() > 32) return problem(path + ".ssid", "1 to 32 bytes");
    if (!printable_utf8(net.ssid)) return problem(path + ".ssid", "control or non-UTF-8 bytes");
    if (!net.password.empty() && (net.password.size() < 8 || net.password.size() > 63))
        return problem(path + ".password", "empty or 8 to 63 bytes");
    if (!printable_utf8(net.password)) return problem(path + ".password", "control or non-UTF-8 bytes");
    return std::nullopt;
}

bool digit(char c) { return c >= '0' && c <= '9'; }

bool alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || digit(c);
}

bool name_char(char c) { return alnum(c) || c == '-'; }

std::string upper_callsign(std::string call) {
    for (char& c : call)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return call;
}

bool callsign_ok(std::string_view call) {
    if (call.size() < 3 || call.size() > 9) return false;
    const auto dash = call.find('-');
    const auto name = call.substr(0, dash);
    if (name.empty()) return false;
    for (char c : name)
        if (!alnum(c)) return false;
    if (dash == std::string_view::npos) return true;
    const auto ssid = call.substr(dash + 1);
    if (ssid.empty() || ssid.size() > 2) return false;
    for (char c : ssid)
        if (!digit(c)) return false;
    return ssid.size() == 1 || (ssid.front() == '0' || (ssid.front() == '1' && ssid.back() <= '5'));
}

Error check_board(const Board& board) {
    if (static_cast<std::size_t>(board.type) >= std::size(kBoardNames))
        return problem("board.type", "unknown board type");
    std::array<bool, 40> seen{};
    for (const PinField& field : kPins) {
        const int pin = board.pins.*field.value;
        const auto invalid = [&](std::string_view reason) {
            return problem("board.pins." + std::string(field.key), reason);
        };
        if (pin == -1) {
            if (board.type == BoardType::Custom && field.required) return invalid("needed for a custom board");
            continue;
        }
        if (pin < 0 || pin > 39 || (pin >= 6 && pin <= 11))
            return invalid("use -1 or a GPIO from 0 to 39 other than 6 to 11");
        if (field.output && pin >= 34) return invalid("GPIO 34 to 39 are input only");
        if (board.type == BoardType::Custom && seen[static_cast<std::size_t>(pin)])
            return invalid("GPIO already used");
        seen[static_cast<std::size_t>(pin)] = true;
    }
    return std::nullopt;
}

}  // namespace

std::string_view to_string(SondeKind kind) { return kKindNames[static_cast<std::size_t>(kind)]; }
std::string_view to_string(BoardType type) {
    const auto i = static_cast<std::size_t>(type);
    return i < std::size(kBoardNames) ? kBoardNames[i] : "";
}
std::string_view to_string(UpdateChannel channel) {
    switch (channel) {
        case UpdateChannel::Prod: return "prod";
        case UpdateChannel::Dev: return "dev";
    }
    return "";
}

std::optional<SondeKind> sonde_kind_from(std::string_view text) {
    for (std::size_t i = 0; i < kSondeKinds; ++i)
        if (kKindNames[i] == text) return static_cast<SondeKind>(i);
    return std::nullopt;
}

Family family_of(SondeKind kind) {
    switch (kind) {
    case SondeKind::Rs41: return Family::Rs41;
    case SondeKind::Rs92: return Family::Rs92;
    case SondeKind::Dfm: return Family::Dfm;
    case SondeKind::Mp3h: return Family::Mp3h;
    case SondeKind::M10M20:
    case SondeKind::M10:
    case SondeKind::M20: break;
    }
    return Family::M10M20;
}

std::string_view to_string(ScanMode mode) { return mode == ScanMode::Sweep ? "sweep" : "list"; }
std::string_view to_string(PredictionKind kind) {
    constexpr std::string_view kNames[] = {"off", "sonde", "open_meteo", "tawhiri"};
    return kNames[static_cast<std::size_t>(kind)];
}
std::string_view to_string(Follow follow) { return follow == Follow::First ? "first" : "descending"; }

std::string_view key_of(Family family) { return kFamilyKeys[static_cast<std::size_t>(family)]; }

namespace {
std::string replace_station(std::string text, std::string_view name) {
    constexpr std::string_view kStation = "{station}";
    for (std::size_t at = 0; (at = text.find(kStation, at)) != std::string::npos; at += name.size())
        text.replace(at, kStation.size(), name);
    return text;
}
std::string without_station(const std::string& prefix) { return replace_station(prefix, "x"); }
}  // namespace

std::string topic_prefix(const Settings& s) { return replace_station(s.mqtt.prefix, s.station.name); }

std::optional<std::string> validate(const Settings& s) {
    if (auto e = check_board(s.board)) return e;
    // Station
    const std::string& name = s.station.name;
    if (name.empty() || name.size() > 14) return problem("station.name", "1 to 14 characters");
    for (const char c : name)
        if (!name_char(c)) return problem("station.name", "letters, digits and '-' only");
    if (name.front() == '-' || name.back() == '-') return problem("station.name", "must not start or end with '-'");
    if (s.station.lat.has_value() != s.station.lon.has_value()) return problem("station", "lat and lon go together");
    if (s.station.lat && !in_range(*s.station.lat, -90, 90)) return problem("station.lat", "-90 to 90");
    if (s.station.lon && !in_range(*s.station.lon, -180, 180)) return problem("station.lon", "-180 to 180");
    if (s.station.alt_m && !in_range(*s.station.alt_m, -500, 9000)) return problem("station.alt", "-500 to 9000 m");

    if (s.station.battery_mah < 0 || s.station.battery_mah > 50000) return problem("station.battery_mah", "0 to 50000");

    // Wi-Fi
    if (auto e = check_network("wifi.ap", s.wifi.ap)) return e;
    if (s.wifi.networks.size() > kMaxNetworks) return problem("wifi.networks", "at most 9 networks");
    for (std::size_t i = 0; i < s.wifi.networks.size(); ++i) {
        const std::string path = "wifi.networks[" + std::to_string(i) + "]";
        if (auto e = check_network(path, s.wifi.networks[i])) return e;
        for (std::size_t k = 0; k < i; ++k)
            if (s.wifi.networks[k].ssid == s.wifi.networks[i].ssid) return problem(path + ".ssid", "listed twice");
    }

    // MQTT
    const Mqtt& m = s.mqtt;
    if (m.host.size() > 63) return problem("mqtt.host", "at most 63 characters");
    for (const char c : m.host)
        if (!name_char(c) && c != '.') return problem("mqtt.host", "host name or IPv4 address");
    if (m.port == 0) return problem("mqtt.port", "1 to 65535");
    if (m.user.size() > 63 || !printable_utf8(m.user)) return problem("mqtt.user", "at most 63 printable bytes");
    if (m.password.size() > 63 || !printable_utf8(m.password)) return problem("mqtt.password", "at most 63 printable bytes");
    if (m.prefix.size() > 63 || !printable_utf8(m.prefix)) return problem("mqtt.prefix", "at most 63 printable bytes");
    if (!m.prefix.empty() && (m.prefix.back() != '/' || m.prefix.find_first_of("+#") != std::string::npos))
        return problem("mqtt.prefix", "must end with '/' and have no '+' or '#'");
    if (without_station(m.prefix).find_first_of("{}") != std::string::npos)
        return problem("mqtt.prefix", "only {station} may stand in braces");
    if (m.enabled && (m.host.empty() || m.prefix.empty())) return problem("mqtt", "enabled needs host and prefix");
    if (m.report_interval_s < 1 || m.report_interval_s > 86400) return problem("mqtt.report_interval_s", "1 to 86400");
    if (m.position_interval_s > 3600) return problem("mqtt.position_interval_s", "0 to 3600");

    // Outputs
    const Chasemapper& cm = s.outputs.chasemapper;
    if (cm.host.size() > 63) return problem("outputs.chasemapper.host", "at most 63 characters");
    for (const char c : cm.host)
        if (!name_char(c) && c != '.') return problem("outputs.chasemapper.host", "host name or IPv4 address");
    if (cm.port == 0) return problem("outputs.chasemapper.port", "1 to 65535");
    if (cm.enabled && cm.host.empty()) return problem("outputs.chasemapper.host", "needed when sending is on");

    const Aprs& aprs = s.outputs.aprs;
    if (aprs.host.size() > 63) return problem("outputs.aprs.host", "at most 63 characters");
    for (char c : aprs.host)
        if (!name_char(c) && c != '.') return problem("outputs.aprs.host", "host name or IPv4 address");
    if (aprs.port == 0) return problem("outputs.aprs.port", "1 to 65535");
    if (!aprs.callsign.empty() && !callsign_ok(aprs.callsign))
        return problem("outputs.aprs.callsign", "3 to 9 characters with an optional SSID from 0 to 15");
    if (aprs.passcode.size() > 5) return problem("outputs.aprs.passcode", "empty or 1 to 5 digits");
    for (char c : aprs.passcode)
        if (!digit(c)) return problem("outputs.aprs.passcode", "empty or 1 to 5 digits");
    if (aprs.enabled) {
        if (aprs.host.empty()) return problem("outputs.aprs.host", "needed when sending is on");
        if (aprs.callsign.empty()) return problem("outputs.aprs.callsign", "needed when sending is on");
        if (aprs.passcode.empty()) return problem("outputs.aprs.passcode", "needed when sending is on");
    }

    if (to_string(s.update.channel).empty()) return problem("update.channel", "prod or dev");
    if (s.update.interval_days < 1 || s.update.interval_days > 30)
        return problem("update.interval_days", "1 to 30");

    // Prediction. The address goes into a request line: no spaces, no user name, no query.
    const std::string& url = s.prediction.url;
    if (url.size() > 127) return problem("prediction.url", "at most 127 characters");
    if (!url.empty()) {
        const std::size_t host = url.starts_with("http://") ? 7 : url.starts_with("https://") ? 8 : 0;
        if (host == 0 || host == url.size() || url[host] == '/' || url[host] == ':')
            return problem("prediction.url", "must be http://host/path or https://host/path");
        for (const char c : url)
            if (!name_char(c) && std::string_view("./:~%").find(c) == std::string_view::npos)
                return problem("prediction.url", "an address without '?', '@' or spaces");
    } else if (s.prediction.kind == PredictionKind::Tawhiri) {
        return problem("prediction.url", "needed for a Tawhiri server");
    }

    // Scan, radio, channels
    if (s.scan.altitude_m < 0 || s.scan.altitude_m > 40000) return problem("scan.altitude_m", "0 to 40000");
    if (s.scan.manual_lock_min < 0 || s.scan.manual_lock_min > 1440) return problem("scan.manual_lock_min", "0 to 1440");
    const ScanImport& imp = s.scan.import;
    if (imp.distance_km < 1 || imp.distance_km > 700) return problem("scan.import.distance_km", "1 to 700");
    if (imp.max_age_h < 1 || imp.max_age_h > 48) return problem("scan.import.max_age_h", "1 to 48");
    if (imp.interval_min < 5 || imp.interval_min > 1440) return problem("scan.import.interval_min", "5 to 1440");
    const ScanSweep& sw = s.scan.sweep;
    if (sw.start_khz < 400000 || sw.start_khz > 406000) return problem("scan.sweep.start_khz", "400000 to 406000");
    if (sw.end_khz < 400000 || sw.end_khz > 406000) return problem("scan.sweep.end_khz", "400000 to 406000");
    if (sw.end_khz <= sw.start_khz) return problem("scan.sweep.end_khz", "must be above start_khz");
    if (sw.step_khz < 10 || sw.step_khz > 1000) return problem("scan.sweep.step_khz", "10 to 1000");
    if ((sw.end_khz - sw.start_khz) / sw.step_khz + 1 > kMaxSweepSteps) return problem("scan.sweep.step_khz", "at most 1000 steps");
    if (sw.types.empty() || sw.types.size() > kMaxSweepTypes) return problem("scan.sweep.types", "1 to 4 sonde types");
    for (std::size_t i = 0; i < sw.types.size(); ++i) {
        if (static_cast<std::size_t>(sw.types[i]) >= kSondeKinds) return problem("scan.sweep.types", "unknown sonde type");
        for (std::size_t j = 0; j < i; ++j)
            if (sw.types[j] == sw.types[i]) return problem("scan.sweep.types", "each type once");
    }
    if (s.radio.freq_offset_hz < -100000 || s.radio.freq_offset_hz > 100000)
        return problem("radio.freq_offset_hz", "-100000 to 100000");
    for (std::size_t i = 0; i < kFamilies; ++i) {
        const Bandwidth& bw = s.radio.bandwidth[i];
        if (bw.rx_hz < 2600 || bw.rx_hz > 250000 || bw.afc_hz < 2600 || bw.afc_hz > 250000)
            return problem("radio.bandwidth." + std::string(kFamilyKeys[i]), "2600 to 250000 Hz");
    }
    if (s.channels.size() > kMaxChannels) return problem("channels", "at most 24 channels");
    for (std::size_t i = 0; i < s.channels.size(); ++i) {
        const Channel& ch = s.channels[i];
        const std::string path = "channels[" + std::to_string(i) + "]";
        if (ch.freq_hz < 395'000'000 || ch.freq_hz > 410'000'000) return problem(path + ".freq_hz", "395 to 410 MHz");
        if (static_cast<std::size_t>(ch.kind) >= kSondeKinds) return problem(path + ".type", "unknown sonde type");
        if (ch.name.size() > 16 || !printable_utf8(ch.name)) return problem(path + ".name", "at most 16 printable bytes");
    }

    // Display, spectrum, history
    if (s.display.saver_mode < 0 || s.display.saver_mode > 2) return problem("display.saver_mode", "0 to 2");
    if (s.display.saver_s < 0 || s.display.saver_s > 3600) return problem("display.saver_s", "0 to 3600");
    if (s.display.contrast < -1 || s.display.contrast > 255) return problem("display.contrast", "-1 to 255");
    if (s.display.tft_orient < 0 || s.display.tft_orient > 3) return problem("display.tft_orient", "0 to 3");
    if (s.spectrum.start_mhz < 395 || s.spectrum.start_mhz > 410) return problem("spectrum.start_mhz", "395 to 410");
    if (s.spectrum.channel_khz < 1 || s.spectrum.channel_khz > 100) return problem("spectrum.channel_khz", "1 to 100");
    if (s.spectrum.noise_floor_dbm < -150 || s.spectrum.noise_floor_dbm > 0) return problem("spectrum.noise_floor_dbm", "-150 to 0");
    if (s.history.mode < 0 || s.history.mode > 2) return problem("history.mode", "0 to 2");

    // HTTP write token: sent in an Authorization header, so printable ASCII without spaces.
    const std::string& token = s.http.token;
    if (!token.empty() && (token.size() < 12 || token.size() > 64)) return problem("http.token", "empty or 12 to 64 characters");
    for (const char c : token)
        if (c <= 0x20 || c >= 0x7F) return problem("http.token", "printable ASCII without spaces");
    return std::nullopt;
}

// ---- writer ------------------------------------------------------------------------------

namespace {

class Writer {
public:
    explicit Writer(Secrets secrets) : secrets_(secrets) {}
    std::string take() { return std::move(out_); }

    void open(char bracket) { separator(); out_ += bracket; first_ = true; }
    void open(std::string_view key, char bracket) { this->key(key); out_ += bracket; first_ = true; }
    void close(char bracket) { out_ += bracket; first_ = false; }

    void text(std::string_view key, std::string_view value) { this->key(key); json::append_string(out_, value); }
    void item(std::string_view value) { separator(); json::append_string(out_, value); }  // array element
    void boolean(std::string_view key, bool value) { this->key(key); out_ += value ? "true" : "false"; }
    void integer(std::string_view key, long long value) { this->key(key); out_ += std::to_string(value); }
    void real(std::string_view key, const std::optional<double>& value, int decimals) {
        this->key(key);
        if (!value) { out_ += "null"; return; }
        char buf[40];
        std::snprintf(buf, sizeof buf, "%.*f", decimals, *value);
        out_ += buf;
    }
    void secret(std::string_view value, std::string_view key = "password", std::string_view flag = "password_set") {
        if (secrets_ == Secrets::Redact) boolean(flag, !value.empty());
        else text(key, value);
    }

private:
    void separator() {
        if (!first_) out_ += ',';
        first_ = false;
    }
    void key(std::string_view name) {
        separator();
        json::append_string(out_, name);
        out_ += ':';
    }

    std::string out_;
    Secrets secrets_;
    bool first_ = true;
};

}  // namespace

std::string to_json(const Settings& s, Secrets secrets) {
    Writer w(secrets);
    w.open('{');
    w.integer("version", kSchemaVersion);

    w.open("board", '{');
    w.text("type", to_string(s.board.type));
    if (secrets != Secrets::Stored || s.board.type == BoardType::Custom) {
        w.open("pins", '{');
        for (const PinField& field : kPins) w.integer(field.key, s.board.pins.*field.value);
        w.close('}');
    }
    w.close('}');

    w.open("station", '{');
    w.text("name", s.station.name);
    w.real("lat", s.station.lat, 6);
    w.real("lon", s.station.lon, 6);
    w.real("alt", s.station.alt_m, 1);
    w.boolean("gps", s.station.gps);
    w.integer("battery_mah", s.station.battery_mah);
    w.close('}');

    w.open("wifi", '{');
    w.open("ap", '{');
    w.text("ssid", s.wifi.ap.ssid);
    w.secret(s.wifi.ap.password);
    w.close('}');
    w.open("networks", '[');
    for (const Network& net : s.wifi.networks) {
        w.open('{');
        w.text("ssid", net.ssid);
        w.secret(net.password);
        w.close('}');
    }
    w.close(']');
    w.close('}');

    w.open("mqtt", '{');
    w.boolean("enabled", s.mqtt.enabled);
    w.text("host", s.mqtt.host);
    w.integer("port", s.mqtt.port);
    w.text("user", s.mqtt.user);
    w.secret(s.mqtt.password);
    w.text("prefix", s.mqtt.prefix);
    w.integer("report_interval_s", s.mqtt.report_interval_s);
    w.integer("position_interval_s", s.mqtt.position_interval_s);
    w.close('}');

    w.open("outputs", '{');
    w.boolean("rdz_app", s.outputs.rdz_app);
    w.open("chasemapper", '{');
    w.boolean("enabled", s.outputs.chasemapper.enabled);
    w.text("host", s.outputs.chasemapper.host);
    w.integer("port", s.outputs.chasemapper.port);
    w.close('}');
    w.boolean("sd_card", s.outputs.sd_card);
    w.open("aprs", '{');
    w.boolean("enabled", s.outputs.aprs.enabled);
    w.text("host", s.outputs.aprs.host);
    w.integer("port", s.outputs.aprs.port);
    w.text("callsign", upper_callsign(s.outputs.aprs.callsign));
    w.secret(s.outputs.aprs.passcode, "passcode", "passcode_set");
    w.close('}');
    w.close('}');

    w.open("prediction", '{');
    w.text("type", to_string(s.prediction.kind));
    w.text("url", s.prediction.url);
    w.close('}');

    w.open("scan", '{');
    w.text("mode", to_string(s.scan.mode));
    w.text("follow", to_string(s.scan.follow));
    w.integer("altitude_m", s.scan.altitude_m);
    w.integer("manual_lock_min", s.scan.manual_lock_min);
    w.boolean("rs92_orbits", s.scan.rs92_orbits);
    w.open("import", '{');
    w.boolean("enabled", s.scan.import.enabled);
    w.integer("distance_km", s.scan.import.distance_km);
    w.integer("max_age_h", s.scan.import.max_age_h);
    w.integer("interval_min", s.scan.import.interval_min);
    w.close('}');
    w.open("sweep", '{');
    w.integer("start_khz", s.scan.sweep.start_khz);
    w.integer("end_khz", s.scan.sweep.end_khz);
    w.integer("step_khz", s.scan.sweep.step_khz);
    w.open("types", '[');
    for (const SondeKind kind : s.scan.sweep.types) w.item(to_string(kind));
    w.close(']');
    w.close('}');
    w.close('}');

    w.open("radio", '{');
    w.integer("freq_offset_hz", s.radio.freq_offset_hz);
    w.open("bandwidth", '{');
    for (std::size_t i = 0; i < kFamilies; ++i) {
        w.open(kFamilyKeys[i], '{');
        w.integer("rx_hz", s.radio.bandwidth[i].rx_hz);
        w.integer("afc_hz", s.radio.bandwidth[i].afc_hz);
        w.close('}');
    }
    w.close('}');
    w.close('}');

    w.open("channels", '[');
    for (const Channel& ch : s.channels) {
        w.open('{');
        w.integer("freq_hz", ch.freq_hz);
        w.text("type", to_string(ch.kind));
        w.boolean("active", ch.active);
        w.text("name", ch.name);
        w.close('}');
    }
    w.close(']');

    w.open("display", '{');
    w.integer("saver_mode", s.display.saver_mode);
    w.integer("saver_s", s.display.saver_s);
    w.integer("contrast", s.display.contrast);
    w.integer("tft_orient", s.display.tft_orient);
    w.close('}');

    w.open("spectrum", '{');
    w.integer("start_mhz", s.spectrum.start_mhz);
    w.integer("channel_khz", s.spectrum.channel_khz);
    w.integer("noise_floor_dbm", s.spectrum.noise_floor_dbm);
    w.boolean("marker", s.spectrum.marker);
    w.close('}');

    w.open("history", '{');
    w.integer("mode", s.history.mode);
    w.close('}');

    w.open("http", '{');
    w.secret(s.http.token, "token", "token_set");
    w.close('}');

    w.open("update", '{');
    w.text("channel", to_string(s.update.channel));
    w.boolean("auto", s.update.automatic);
    w.integer("interval_days", s.update.interval_days);
    w.close('}');

    w.close('}');
    return w.take();
}

std::optional<std::string> encode_for_store(const Settings& settings) {
    auto text = to_json(settings, Secrets::Stored);
    if (text.size() > kMaxJsonBytes) return std::nullopt;
    return text;
}

// ---- reader ------------------------------------------------------------------------------

namespace {

using json::Value;

// Reads members of one JSON object into typed fields; remembers the first type error.
class Reader {
public:
    Reader(const Value* object, std::string path, std::string& error)
        : object_(object), path_(std::move(path)), error_(error) {
        if (object_ && object_->kind != Value::Kind::Object) {
            fail("", "object expected");
            object_ = nullptr;
        }
    }

    bool present() const { return object_ != nullptr; }
    bool has(std::string_view key) const { return object_ && object_->find(key); }
    std::string path(std::string_view key) const { return path_.empty() ? std::string(key) : path_ + "." + std::string(key); }
    const Value* member(std::string_view key) const { return object_ ? object_->find(key) : nullptr; }

    void text(std::string_view key, std::string& out) {
        const Value* v = member(key);
        if (!v) return;
        if (v->kind != Value::Kind::String) fail(key, "string expected");
        else out = v->string;
    }
    void boolean(std::string_view key, bool& out) {
        const Value* v = member(key);
        if (!v) return;
        if (v->kind != Value::Kind::Bool) fail(key, "true or false expected");
        else out = v->boolean;
    }
    template <typename Int>
    void integer(std::string_view key, Int& out, double low, double high) {
        const Value* v = member(key);
        if (!v) return;
        if (v->kind != Value::Kind::Number || v->number != std::floor(v->number)) fail(key, "whole number expected");
        else if (v->number < low || v->number > high) fail(key, "out of range");
        else out = static_cast<Int>(v->number);
    }
    void real(std::string_view key, std::optional<double>& out) {
        const Value* v = member(key);
        if (!v) return;
        if (v->kind == Value::Kind::Null) out.reset();
        else if (v->kind != Value::Kind::Number) fail(key, "number or null expected");
        else out = v->number;
    }
    // One of a few named values.
    template <typename Enum>
    void choice(std::string_view key, Enum& out, std::initializer_list<Enum> values) {
        const Value* v = member(key);
        if (!v) return;
        std::string names;
        for (const Enum value : values) {
            if (v->kind == Value::Kind::String && v->string == to_string(value)) {
                out = value;
                return;
            }
            if (!names.empty()) names += " or ";
            names += to_string(value);
        }
        fail(key, names);
    }
    void fail(std::string_view key, std::string_view reason) {
        if (error_.empty()) error_ = (key.empty() ? path_ : path(key)) + ": " + std::string(reason);
    }

private:
    const Value* object_;
    std::string path_;
    std::string& error_;
};

void read_network(Reader& r, Network& net, const std::string* kept_password) {
    r.text("ssid", net.ssid);
    if (r.has("password")) r.text("password", net.password);
    else if (kept_password) net.password = *kept_password;
}

}  // namespace

ParseResult from_json(std::string_view text, const Settings* base) {
    ParseResult result;
    std::string& error = result.error;
    const auto doc = json::parse(text, &error);
    if (!doc) return result;
    if (doc->kind != Value::Kind::Object) {
        error = "settings: object expected";
        return result;
    }

    Settings s = base ? *base : Settings{};
    Reader root(&*doc, "", error);

    int version = kSchemaVersion;
    root.integer("version", version, 1, 1000);
    if (error.empty() && version > kSchemaVersion) error = "version: written by a newer firmware";

    Reader board(root.member("board"), "board", error);
    board.choice("type", s.board.type, {BoardType::Auto, BoardType::TBeam, BoardType::TBeam07,
                 BoardType::LoRa32V21, BoardType::M5Core, BoardType::M5Core2, BoardType::Cyd, BoardType::Custom});
    Reader pins(board.member("pins"), "board.pins", error);
    for (const PinField& field : kPins) pins.integer(field.key, s.board.pins.*field.value, -1, 39);

    Reader station(root.member("station"), "station", error);
    station.text("name", s.station.name);
    station.real("lat", s.station.lat);
    station.real("lon", s.station.lon);
    station.real("alt", s.station.alt_m);
    station.boolean("gps", s.station.gps);
    station.integer("battery_mah", s.station.battery_mah, -1e9, 1e9);

    Reader wifi(root.member("wifi"), "wifi", error);
    Reader ap(wifi.member("ap"), "wifi.ap", error);
    if (ap.present()) {
        const std::string kept = s.wifi.ap.password;
        read_network(ap, s.wifi.ap, &kept);
    }
    if (const Value* list = wifi.member("networks")) {
        if (list->kind != Value::Kind::Array) wifi.fail("networks", "array expected");
        else {
            const std::vector<Network> before = std::move(s.wifi.networks);
            s.wifi.networks.clear();
            for (std::size_t i = 0; i < list->array.size() && i <= kMaxNetworks; ++i) {
                Reader item(&list->array[i], "wifi.networks[" + std::to_string(i) + "]", error);
                Network net;
                item.text("ssid", net.ssid);
                const std::string* kept = nullptr;
                for (const Network& old : before)
                    if (old.ssid == net.ssid) kept = &old.password;
                read_network(item, net, kept);
                s.wifi.networks.push_back(std::move(net));
            }
        }
    }

    Reader mqtt(root.member("mqtt"), "mqtt", error);
    mqtt.boolean("enabled", s.mqtt.enabled);
    mqtt.text("host", s.mqtt.host);
    mqtt.integer("port", s.mqtt.port, 0, 65535);
    mqtt.text("user", s.mqtt.user);
    mqtt.text("password", s.mqtt.password);
    mqtt.text("prefix", s.mqtt.prefix);
    mqtt.integer("report_interval_s", s.mqtt.report_interval_s, 0, 1e9);
    mqtt.integer("position_interval_s", s.mqtt.position_interval_s, 0, 1e9);

    Reader outputs(root.member("outputs"), "outputs", error);
    outputs.boolean("rdz_app", s.outputs.rdz_app);
    outputs.boolean("sd_card", s.outputs.sd_card);
    Reader chase(outputs.member("chasemapper"), "outputs.chasemapper", error);
    chase.boolean("enabled", s.outputs.chasemapper.enabled);
    chase.text("host", s.outputs.chasemapper.host);
    chase.integer("port", s.outputs.chasemapper.port, 0, 65535);
    Reader aprs(outputs.member("aprs"), "outputs.aprs", error);
    aprs.boolean("enabled", s.outputs.aprs.enabled);
    aprs.text("host", s.outputs.aprs.host);
    aprs.integer("port", s.outputs.aprs.port, 0, 65535);
    aprs.text("callsign", s.outputs.aprs.callsign);
    s.outputs.aprs.callsign = upper_callsign(std::move(s.outputs.aprs.callsign));
    aprs.text("passcode", s.outputs.aprs.passcode);

    Reader update(root.member("update"), "update", error);
    update.choice("channel", s.update.channel, {UpdateChannel::Prod, UpdateChannel::Dev});
    update.boolean("auto", s.update.automatic);
    update.integer("interval_days", s.update.interval_days, 1, 30);

    Reader prediction(root.member("prediction"), "prediction", error);
    prediction.choice("type", s.prediction.kind,
                      {PredictionKind::Off, PredictionKind::Sonde, PredictionKind::OpenMeteo, PredictionKind::Tawhiri});
    prediction.text("url", s.prediction.url);

    Reader scan(root.member("scan"), "scan", error);
    scan.boolean("rs92_orbits", s.scan.rs92_orbits);
    scan.integer("altitude_m", s.scan.altitude_m, -1e9, 1e9);
    scan.integer("manual_lock_min", s.scan.manual_lock_min, -1e9, 1e9);
    scan.choice("mode", s.scan.mode, {ScanMode::List, ScanMode::Sweep});
    scan.choice("follow", s.scan.follow, {Follow::First, Follow::Descending});
    Reader import(scan.member("import"), "scan.import", error);
    import.boolean("enabled", s.scan.import.enabled);
    import.integer("distance_km", s.scan.import.distance_km, -1e9, 1e9);
    import.integer("max_age_h", s.scan.import.max_age_h, -1e9, 1e9);
    import.integer("interval_min", s.scan.import.interval_min, -1e9, 1e9);
    Reader sweep(scan.member("sweep"), "scan.sweep", error);
    if (!base) {  // stored by a build with separate switches; the list wins over the sweep
        bool list = true, swept = false, skip_high = true;
        scan.boolean("list", list);
        sweep.boolean("enabled", swept);
        scan.boolean("skip_high", skip_high);
        if (!scan.has("mode") && swept && !list) s.scan.mode = ScanMode::Sweep;
        if (!scan.has("follow") && !skip_high) s.scan.follow = Follow::First;
        int silence = 20;  // earlier rule: seconds of silence, 0 or less for never
        scan.integer("norx_timeout_s", silence, -1e9, 1e9);
        if (!scan.has("manual_lock_min") && silence <= 0) s.scan.manual_lock_min = 0;
    }
    sweep.integer("start_khz", s.scan.sweep.start_khz, -1e9, 1e9);
    sweep.integer("end_khz", s.scan.sweep.end_khz, -1e9, 1e9);
    sweep.integer("step_khz", s.scan.sweep.step_khz, 1, 1e9);
    if (const Value* list = sweep.member("types")) {
        if (list->kind != Value::Kind::Array) sweep.fail("types", "array expected");
        else {
            s.scan.sweep.types.clear();
            for (std::size_t i = 0; i < list->array.size() && i <= kMaxSweepTypes; ++i) {
                const Value& v = list->array[i];
                const auto kind = v.kind == Value::Kind::String ? sonde_kind_from(v.string) : std::nullopt;
                if (kind) s.scan.sweep.types.push_back(*kind);
                else sweep.fail("types", "unknown sonde type");
            }
        }
    }

    Reader radio(root.member("radio"), "radio", error);
    radio.integer("freq_offset_hz", s.radio.freq_offset_hz, -1e9, 1e9);
    Reader bandwidth(radio.member("bandwidth"), "radio.bandwidth", error);
    for (std::size_t i = 0; i < kFamilies; ++i) {
        Reader bw(bandwidth.member(kFamilyKeys[i]), bandwidth.path(kFamilyKeys[i]), error);
        bw.integer("rx_hz", s.radio.bandwidth[i].rx_hz, 0, 4e9);
        bw.integer("afc_hz", s.radio.bandwidth[i].afc_hz, 0, 4e9);
    }

    if (const Value* list = root.member("channels")) {
        if (list->kind != Value::Kind::Array) root.fail("channels", "array expected");
        else {
            s.channels.clear();
            for (std::size_t i = 0; i < list->array.size() && i <= kMaxChannels; ++i) {
                Reader item(&list->array[i], "channels[" + std::to_string(i) + "]", error);
                Channel ch;
                std::string type = "RS41";
                item.integer("freq_hz", ch.freq_hz, 0, 4e9);
                item.text("type", type);
                item.boolean("active", ch.active);
                item.text("name", ch.name);
                if (const auto kind = sonde_kind_from(type)) ch.kind = *kind;
                else item.fail("type", "unknown sonde type");
                s.channels.push_back(std::move(ch));
            }
        }
    }

    Reader display(root.member("display"), "display", error);
    display.integer("saver_mode", s.display.saver_mode, -1e9, 1e9);
    display.integer("saver_s", s.display.saver_s, -1e9, 1e9);
    display.integer("contrast", s.display.contrast, -1e9, 1e9);
    display.integer("tft_orient", s.display.tft_orient, -1e9, 1e9);

    Reader spectrum(root.member("spectrum"), "spectrum", error);
    spectrum.integer("start_mhz", s.spectrum.start_mhz, -1e9, 1e9);
    spectrum.integer("channel_khz", s.spectrum.channel_khz, -1e9, 1e9);
    spectrum.integer("noise_floor_dbm", s.spectrum.noise_floor_dbm, -1e9, 1e9);
    spectrum.boolean("marker", s.spectrum.marker);

    Reader history(root.member("history"), "history", error);
    history.integer("mode", s.history.mode, -1e9, 1e9);

    Reader http(root.member("http"), "http", error);
    http.text("token", s.http.token);

    if (error.empty())
        if (auto problem = validate(s)) error = *problem;
    if (error.empty()) result.settings = std::move(s);
    return result;
}

}  // namespace cuf::config
