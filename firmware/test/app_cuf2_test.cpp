// SPDX-License-Identifier: GPL-3.0-or-later
// CUF2 USB set-up: line assembly, commands, replies and every error code, with the settings
// write of the application (storePatch) behind it. CUF1 lines must be answered as before.
#include <cstdio>
#include <string>
#include <vector>

#include "check.hpp"
#include "console_device.hpp"
#include "provision_core.hpp"
#include "provision_cuf2.hpp"

using namespace cuf;
using namespace cuf::net;

namespace {

std::string put_line(const std::string& json) {
    char head[48];
    std::snprintf(head, sizeof head, "!CUF2 PUT %u %08x ", static_cast<unsigned>(json.size()), static_cast<unsigned>(crc32(json)));
    return head + json;
}

bool starts(const std::string& text, const char* prefix) { return text.rfind(prefix, 0) == 0; }

// Splits "CUF2 CONFIG <length> <crc> <json>" and checks length and checksum.
std::string config_of(const std::string& reply) {
    unsigned length = 0, crc = 0;
    int used = 0;
    CHECK(std::sscanf(reply.c_str(), "CUF2 CONFIG %u %8x %n", &length, &crc, &used) == 2 && used > 0);
    const std::string json = reply.substr(static_cast<std::size_t>(used));
    CHECK(json.size() == length && crc32(json) == crc);
    return json;
}

struct NoStore final : ProvisionStore {
    bool has_pending() override { return false; }
    std::string pending() override { return {}; }
    bool stage(std::string_view) override { return true; }
    bool applied() override { return false; }
    bool finish(bool, bool) override { return true; }
};

ConsoleDevice device() {
    ConsoleDevice d;
    d.settings.station = {"oh3xyz-1", 60.49, 23.8, 112.0};
    d.settings.wifi.ap = {"CUFSonde", "ap-SECRET-0001"};
    d.settings.wifi.networks = {{"bench", "wifi-SECRET-0001"}, {"open", ""}};
    d.settings.mqtt = {true, "broker.example", 1883, "rx", "mqtt-SECRET-0001", "sond/oh3xyz-1/", 60};
    d.settings.channels = {{402700000, config::SondeKind::Dfm, true, ""}, {403500000, config::SondeKind::Rs41, true, "Jokioinen"}};
    d.settings.http.token = "token-SECRET-0001";
    return d;
}

}  // namespace

int main() {
    // ---- checksum -----------------------------------------------------------------------------
    CHECK(crc32("123456789") == 0xCBF43926U && crc32("") == 0U);
    CHECK(crc32("{}") == 0xA3A6BF43U);  // what a page computes for the smallest document

    // ---- which protocol a line belongs to -----------------------------------------------------
    CHECK(classify_line("!CUF2?", false, true) == LineKind::Cuf2);
    CHECK(classify_line("  !CUF2 GET", false, true) == LineKind::Cuf2);
    CHECK(classify_line("!CUF2 PUT 1", true, true) == LineKind::Cuf2);  // too long: still answered
    CHECK(classify_line("!CUF?", false, true) == LineKind::Cuf1);
    CHECK(classify_line("!CUF1|00", false, true) == LineKind::Cuf1);
    CHECK(classify_line("!CUF REBOOT", false, true) == LineKind::Cuf1);
    CHECK(classify_line("help", false, true) == LineKind::Cuf1);  // the CUF1 handler stays silent
    CHECK(classify_line("!CUF1|00", true, true) == LineKind::Ignore);
    CHECK(classify_line(std::string(kCuf1MaxLine + 1, 'x'), false, true) == LineKind::Ignore);
    CHECK(classify_line(std::string(kCuf1MaxLine, 'x'), false, true) == LineKind::Cuf1);
    // Without the application's handler the firmware answers like one from before CUF2.
    CHECK(classify_line("!CUF2?", false, false) == LineKind::Cuf1);
    {
        NoStore store;
        CHECK(handle_provision_line(store, "!CUF2?").text == "CUF1 ERR invalid fields");
        CHECK(handle_provision_line(store, "!CUF?").text == "CUF1 READY new");
        const LineReply reboot = handle_provision_line(store, "!CUF REBOOT");
        CHECK(reboot.text == "CUF1 REBOOT" && reboot.reboot);
    }

    // ---- handshake and read -------------------------------------------------------------------
    ConsoleDevice d = device();
    const config::Settings original = d.settings;
    CHECK(handle_cuf2_line(d, "!CUF2?", false) == "CUF2 READY max=6144");
    CHECK(handle_cuf2_line(d, " !CUF2?\r", false) == "CUF2 READY max=6144");
    const std::string config_reply = handle_cuf2_line(d, "!CUF2 GET", false);
    const std::string redacted = config_of(config_reply);
    CHECK(redacted == config::to_json(original, config::Secrets::Redact));
    // No secret ever leaves the device.
    CHECK(config_reply.find("SECRET") == std::string::npos);
    CHECK(redacted.find("\"password\"") == std::string::npos && redacted.find("\"token\"") == std::string::npos);
    CHECK(redacted.find("\"password_set\":true") != std::string::npos && redacted.find("\"token_set\":true") != std::string::npos);
    CHECK(redacted.find("\"board\":{\"type\":\"auto\",\"pins\":{") != std::string::npos);
    CHECK(redacted.find("\"gps_rx\":-1") != std::string::npos && redacted.find("\"passcode_set\":false") != std::string::npos);
    CHECK(redacted.find('\n') == std::string::npos);

    // ---- write --------------------------------------------------------------------------------
    // What was read, written back unchanged: accepted, nothing stored, every secret kept.
    CHECK(handle_cuf2_line(d, put_line(redacted), false) == "CUF2 OK restart=0");
    CHECK(d.settings == original && d.saves == 0);
    // A change that the running receiver takes over.
    CHECK(handle_cuf2_line(d, put_line(R"({"channels":[{"freq_hz":404300000,"type":"M20","active":false,"name":"x"}],"scan":{"altitude_m":900}})"), false) == "CUF2 OK restart=0");
    CHECK(d.saves == 1 && d.change.channels && d.change.receiver && !d.change.restart);
    CHECK(d.settings.channels.size() == 1 && d.settings.channels[0].kind == config::SondeKind::M20 && d.settings.scan.altitude_m == 900);
    // A change that needs a restart.
    CHECK(handle_cuf2_line(d, put_line(R"({"station":{"name":"field-2"}})"), false) == "CUF2 OK restart=1");
    CHECK(d.settings.station.name == "field-2" && d.saves == 2);
    // Passwords: absent keeps (network matched by SSID), a string sets, "" clears.
    CHECK(handle_cuf2_line(d, put_line(R"({"wifi":{"ap":{"ssid":"Asema"},"networks":[{"ssid":"new","password":"new-pass-0001"},{"ssid":"bench"}]},"mqtt":{"user":"rx2"}})"), false) == "CUF2 OK restart=1");
    CHECK(d.settings.wifi.ap == (config::Network{"Asema", "ap-SECRET-0001"}));
    CHECK(d.settings.wifi.networks.size() == 2 && d.settings.wifi.networks[0] == (config::Network{"new", "new-pass-0001"}));
    CHECK(d.settings.wifi.networks[1] == (config::Network{"bench", "wifi-SECRET-0001"}));
    CHECK(d.settings.mqtt.password == "mqtt-SECRET-0001" && d.settings.mqtt.user == "rx2");
    CHECK(handle_cuf2_line(d, put_line(R"({"mqtt":{"password":""},"wifi":{"networks":[{"ssid":"bench","password":""}]}})"), false) == "CUF2 OK restart=1");
    CHECK(d.settings.mqtt.password.empty() && d.settings.wifi.networks[0].password.empty());
    // The HTTP write token is changed only when the document names it.
    CHECK(d.settings.http.token == "token-SECRET-0001");
    CHECK(handle_cuf2_line(d, put_line(R"({"http":{"token_set":false}})"), false) == "CUF2 OK restart=0");
    CHECK(d.settings.http.token == "token-SECRET-0001");
    CHECK(handle_cuf2_line(d, put_line(R"({"http":{"token":""}})"), false) == "CUF2 OK restart=0");
    CHECK(d.settings.http.token.empty());
    CHECK(config_of(handle_cuf2_line(d, "!CUF2 GET", false)) == config::to_json(d.settings, config::Secrets::Redact));
    CHECK(handle_cuf2_line(d, "!CUF2 GET", false).find("SECRET") == std::string::npos);

    // ---- every refusal; none of them changes or stores anything -------------------------------
    {
        const config::Settings before = d.settings;
        const int saves = d.saves;
        const std::string good = R"({"scan":{"altitude_m":1200}})";
        const std::string line = put_line(good);

        CHECK(handle_cuf2_line(d, "!CUF2", false) == "CUF2 ERR syntax");
        CHECK(handle_cuf2_line(d, "!CUF2 SET", false) == "CUF2 ERR syntax");
        CHECK(handle_cuf2_line(d, "!CUF2 GET now", false) == "CUF2 ERR syntax");
        CHECK(handle_cuf2_line(d, "!CUF2 PUT", false) == "CUF2 ERR syntax");
        CHECK(handle_cuf2_line(d, "!CUF2 PUT x 00000000 {}", false) == "CUF2 ERR syntax");
        CHECK(handle_cuf2_line(d, "!CUF2 PUT 2 a3a6bf4 {}", false) == "CUF2 ERR syntax");
        CHECK(handle_cuf2_line(d, "!CUF2 PUT 2 a3a6bf4z {}", false) == "CUF2 ERR syntax");
        CHECK(handle_cuf2_line(d, "!CUF2 PUT 2 a3a6bf43", false) == "CUF2 ERR syntax");

        // Damaged in transit: bytes lost, bytes changed.
        CHECK(handle_cuf2_line(d, line.substr(0, line.size() - 1), false) == "CUF2 ERR length");
        CHECK(handle_cuf2_line(d, line + " ", false) == "CUF2 ERR length");
        std::string flipped = line;
        flipped[flipped.size() - 4] ^= 0x01;
        CHECK(handle_cuf2_line(d, flipped, false) == "CUF2 ERR crc");
        CHECK(handle_cuf2_line(d, "!CUF2 PUT 2 00000000 {}", false) == "CUF2 ERR crc");
        CHECK(handle_cuf2_line(d, "!CUF2 PUT 2 A3A6BF43 {}", false) == "CUF2 OK restart=0");  // upper-case hex is read

        // Too large: by its stated length, or cut off by the line reader.
        CHECK(handle_cuf2_line(d, "!CUF2 PUT 6145 00000000 {}", false) == "CUF2 ERR too-large");
        CHECK(handle_cuf2_line(d, line, true) == "CUF2 ERR too-large");

        CHECK(handle_cuf2_line(d, put_line(R"({"scan":)"), false) == "CUF2 ERR json");
        CHECK(handle_cuf2_line(d, put_line(""), false) == "CUF2 ERR json");
        CHECK(handle_cuf2_line(d, put_line("[1]"), false) == "CUF2 ERR field settings object expected");
        CHECK(handle_cuf2_line(d, put_line(R"({"mqtt":{"port":70000}})"), false) == "CUF2 ERR field mqtt.port out of range");
        CHECK(handle_cuf2_line(d, put_line(R"({"station":{"name":"much-too-long-name"}})"), false) == "CUF2 ERR field station.name 1 to 14 characters");
        CHECK(handle_cuf2_line(d, put_line(R"({"channels":[{"freq_hz":403000000},{"freq_hz":433900000,"type":"RS41"}]})"), false) == "CUF2 ERR field channels[1].freq_hz 395 to 410 MHz");
        CHECK(handle_cuf2_line(d, put_line(R"({"wifi":{"networks":[{"ssid":"a"},{"ssid":"b","password":"short"}]}})"), false) == "CUF2 ERR field wifi.networks[1].password empty or 8 to 63 bytes");
        CHECK(handle_cuf2_line(d, put_line(R"({"http":{"token":"short"}})"), false) == "CUF2 ERR field http.token empty or 12 to 64 characters");
        CHECK(handle_cuf2_line(d, put_line(R"({"version":2})"), false) == "CUF2 ERR field version written by a newer firmware");

        d.save_ok = false;
        CHECK(handle_cuf2_line(d, line, false) == "CUF2 ERR storage");
        d.save_ok = true;
        d.store_ok = false;
        CHECK(handle_cuf2_line(d, line, false) == "CUF2 ERR storage");
        d.store_ok = true;
        d.booted = false;
        CHECK(handle_cuf2_line(d, line, false) == "CUF2 ERR busy");
        CHECK(starts(handle_cuf2_line(d, "!CUF2 GET", false), "CUF2 CONFIG "));  // reading works while starting
        d.booted = true;

        CHECK(d.settings == before && d.saves == saves);
        CHECK(handle_cuf2_line(d, line, false) == "CUF2 OK restart=0");
        CHECK(d.settings.scan.altitude_m == 1200 && d.saves == saves + 1);
    }

    // ---- the line reader ----------------------------------------------------------------------
    {
        std::vector<std::string> replies;
        std::size_t ignored = 0;
        LineAssembler lines;
        const auto on_line = [&](std::string_view line, bool overflow) {
            if (classify_line(line, overflow, true) == LineKind::Cuf2) replies.push_back(handle_cuf2_line(d, line, overflow));
            else ++ignored;
        };
        const auto feed = [&](const std::string& text, std::size_t piece) {
            for (std::size_t at = 0; at < text.size(); at += piece)
                lines.feed(text.data() + at, std::min(piece, text.size() - at), on_line);
        };

        feed("\r\n\n!CUF2?\r\nhelp\n", 3);  // empty lines are skipped; pieces as a UART delivers them
        CHECK(replies.size() == 1 && replies[0] == "CUF2 READY max=6144" && ignored == 1);

        // The largest document: a valid change padded with spaces to exactly the limit.
        std::string largest = R"({"scan":{"altitude_m":1300}})";
        largest.insert(1, std::string(kCuf2MaxJson - largest.size(), ' '));
        CHECK(largest.size() == kCuf2MaxJson && put_line(largest).size() <= kConsoleMaxLine);
        feed(put_line(largest) + "\n", 128);
        CHECK(replies.size() == 2 && replies[1] == "CUF2 OK restart=0" && d.settings.scan.altitude_m == 1300);
        CHECK(lines.capacity() <= 1024);  // the long buffer was given back

        // One byte more is refused by its stated length; the line still fits the reader.
        feed(put_line(largest + " ") + "\n", 128);
        CHECK(replies.size() == 3 && replies[2] == "CUF2 ERR too-large");

        // A line that never ends is cut off, answered once, and the next line is read normally.
        feed("!CUF2 PUT 9 00000000 " + std::string(3 * kConsoleMaxLine, 'x') + "\n!CUF2?\n", 128);
        CHECK(replies.size() == 5 && replies[3] == "CUF2 ERR too-large" && replies[4] == "CUF2 READY max=6144");
        feed(std::string(2 * kConsoleMaxLine, 'x') + "\n", 128);  // not ours: no answer
        CHECK(replies.size() == 5 && ignored == 2);

        // Two commands in one piece, the second without line end yet.
        feed("!CUF2?\n!CUF2 GE", 64);
        CHECK(replies.size() == 6);
        feed("T\r", 1);
        CHECK(replies.size() == 7 && starts(replies[6], "CUF2 CONFIG "));
    }

    // The largest valid settings come back in one CONFIG line and can be written back.
    {
        ConsoleDevice full;
        for (int i = 0; i < 9; ++i) full.settings.wifi.networks.push_back({std::string(31, 'n') + std::to_string(i), std::string(63, 'p')});
        for (int i = 0; i < 24; ++i) full.settings.channels.push_back({403000000U + static_cast<unsigned>(i) * 10000U, config::SondeKind::M10M20, true, std::string(16, 'c')});
        CHECK(!config::validate(full.settings));
        const std::string json = config_of(handle_cuf2_line(full, "!CUF2 GET", false));
        CHECK(json.size() <= kCuf2MaxJson);
        const config::Settings before = full.settings;
        CHECK(handle_cuf2_line(full, put_line(json), false) == "CUF2 OK restart=0" && full.settings == before);
    }

    std::printf("CUFSonde USB set-up CUF2: %d checks passed\n", g_checks);
}
