// SPDX-License-Identifier: GPL-3.0-or-later
// Golden strings for the MQTT payloads. They were written out by hand from the format
// strings in RX_FSK/src/json.cpp (sonde2json) and RX_FSK/src/conn-mqtt.cpp (publishPacket,
// publishUptime); they are the contract with the ingest side and must not be "fixed" to
// match a changed encoder.
#include "cuf/feed_text.hpp"
#include "cuf/telemetry.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

using namespace cuf;

namespace {

int checks = 0;

void expect(const std::string &got, const std::string &want) {
    ++checks;
    if (got != want) {
        std::printf("telemetry mismatch\n  got:  %s\n  want: %s\n", got.c_str(), want.c_str());
        assert(false);
    }
}

void expectTrue(bool ok) {
    ++checks;
    assert(ok);
}

std::string packet(const PacketFields &in) {
    char buf[3072];  // as the application's packet buffer
    const std::size_t n = encodePacket(buf, in);
    assert(n == std::strlen(buf));
    return buf;
}

std::string uptime(const UptimeFields &in) {
    char buf[256];
    const std::size_t n = encodeUptime(buf, in);
    assert(n == std::strlen(buf));
    return buf;
}

SondeFix fullRs41() {
    SondeFix f;
    f.type = SondeType::Rs41;
    f.subtype.assign("RS41-SGP");
    f.id.assign("V1234567");
    f.serial.assign("V1234567");
    f.latitudeDeg = 60.16990;
    f.longitudeDeg = 24.93840;
    f.altitudeM = 12345.6f;
    f.verticalMs = -5.2f;
    f.horizontalMs = 12.3f;
    f.headingDeg = 271.4f;
    f.satellites = 9;
    f.timeUtc = 1766836800;
    f.frame = 4321;
    f.virtualFrame = 4321;
    f.launchTimerS = 65535;
    f.burstTimerS = 30600;
    f.countdownS = 28000;
    f.countdownFrame = 4300;
    f.temperatureC = -45.3f;
    f.humidityPct = 23.5f;
    f.pressureHpa = 180.2f;
    f.batteryV = 2.9f;
    return f;
}

// The rdzSonde app, Chasemapper and the SD card log (cuf/feed_text.hpp), written out by hand
// from RX_FSK.ino, conn-chasemapper.cpp and conn-sdcard.cpp.
void feeds() {
    char buf[1024];
    const RxMeta rx{.frequencyHz = 403010000, .rssiDbm = -90.5f, .afcHz = 1234};
    const SondeFix full = fullRs41();

    expectTrue(encodeAppLine(buf, {full, rx, RxResult::Ok, "a}b", ""}, false) == std::strlen(buf));
    expect(buf,
           "{\"lat\": 60.16990,\"lon\": 24.93840,\"alt\": 12345.6,\"vs\": -5.2,\"hs\": 12.3,"
           "\"climb\": -5.2,\"speed\": 12.3,\"dir\": 271.4,\"temp\": -45.3,\"humidity\": 23.5,"
           "\"pressure\": 180.2,\"type\":\"RS41-SGP\",\"id\": \"V1234567\",\"ser\": \"V1234567\","
           "\"frame\": 4321,\"vframe\": 4321,\"time\": 1766836800,\"sats\": 9,\"freq\": 403.01,"
           "\"rssi\": 181.0,\"afc\": 1234,\"launchKT\": 65535,\"burstKT\": 30600,"
           "\"countKT\": 28000,\"crefKT\": 4300,\"launchsite\": \"a)b\",\"res\": 0,"
           "\"batt\": 2.9,\"active\":1,\"validId\":1,\"validPos\":127}\n");
    const auto ends = [&buf](const char *tail) {
        const std::string text = buf;
        return text.ends_with(tail) && text.find('}') == text.size() - 2;
    };
    encodeAppLine(buf, {full, rx, RxResult::Timeout, "", ""}, true);
    expectTrue(ends("\"validId\":1,\"validPos\":255}\n"));
    SondeFix part = full;
    part.altitudeM.reset();  // the app cannot show a place without a height
    encodeAppLine(buf, {part, rx, RxResult::Ok, "", ""}, false);
    expectTrue(ends("\"validId\":1,\"validPos\":0}\n"));
    expectTrue(encodeAppIdle(buf) == std::strlen(buf) && ends("\"validPos\":0}\n"));
    char small[40];
    expectTrue(encodeAppLine(small, {full, rx, RxResult::Ok, "", ""}, false) == 0 && small[0] == '\0');

    encodeChasemapper(buf, full, 403010000);
    expect(buf,
           "{\"type\": \"PAYLOAD_SUMMARY\",\"callsign\": \"V1234567\",\"latitude\": 60.16990,"
           "\"longitude\": 24.93840,\"altitude\": 12345,\"speed\": 23,\"heading\": 271,"
           "\"time\": \"12:00:00\",\"model\": \"RS41\",\"freq\": \"403.010 MHz\", \"temp\": -45.3}");
    SondeFix m20;
    m20.type = SondeType::M20;
    m20.serial.assign("123-4-56789");
    expectTrue(encodeChasemapper(buf, m20, 405900000) == 0);  // no position yet
    m20.latitudeDeg = -33.5;
    m20.longitudeDeg = 151.25;
    m20.altitudeM = 5.04f;
    encodeChasemapper(buf, m20, 405900000);
    expect(buf,
           "{\"type\": \"PAYLOAD_SUMMARY\",\"callsign\": \"M20-123-4-56789\",\"latitude\": -33.50000,"
           "\"longitude\": 151.25000,\"altitude\": 5,\"model\": \"M20\",\"freq\": \"405.900 MHz\"}");

    encodeCsvRow(buf, full, RxResult::Ok);
    expect(buf, "1,V1234567,RS41-SGP,,60.169900,24.938400,12345.6,-5.20,12.30,271.4,9,127,1766836800,4321,4321,1\n");
    encodeCsvRow(buf, m20, RxResult::NoPosition);
    expect(buf, "1,123-4-56789,M20,,-33.500000,151.250000,5.0,,,,,135,,,,0\n");
    const auto commas = [](std::string_view text) { return std::count(text.begin(), text.end(), ','); };
    expectTrue(commas(buf) == commas(kCsvHeader));
    encodeOwnCsvRow(buf, 1766836800, 60.5, 23.75);
    expect(buf, "2025-12-27T12:00:00Z,60.500000,23.750000\n");
    expect(logFolder(full) + "/" + logName(full), "/2512/V1234567.csv");
    expect(logFolder(m20) + "/" + logName(m20), "/nodate/123-4-56789.csv");
    m20.serial.assign("../a b");
    expect(logName(m20), "ab.csv");
    expect(logName(SondeFix{}), "noid.csv");
}

}  // namespace

int main() {
    feeds();
    const RxMeta rx{.frequencyHz = 403010000, .rssiDbm = -90.5f, .afcHz = 1234};

    // 1: everything known.
    SondeFix full = fullRs41();
    expect(packet({full, rx, RxResult::Ok, "Jokioinen", "station-1"}),
           "{\"lat\": 60.16990,\"lon\": 24.93840,\"alt\": 12345.6,\"vs\": -5.2,\"hs\": 12.3,"
           "\"climb\": -5.2,\"speed\": 12.3,\"dir\": 271.4,\"temp\": -45.3,\"humidity\": 23.5,"
           "\"pressure\": 180.2,\"type\":\"RS41-SGP\",\"id\": \"V1234567\",\"ser\": \"V1234567\","
           "\"frame\": 4321,\"vframe\": 4321,\"time\": 1766836800,\"sats\": 9,\"freq\": 403.01,"
           "\"rssi\": -90.5,\"afc\": 1234,\"launchKT\": 65535,\"burstKT\": 30600,"
           "\"countKT\": 28000,\"crefKT\": 4300,\"launchsite\": \"Jokioinen\",\"res\": 0,"
           "\"batt\": 2.9,\"time_ms\":0,\"user\":\"station-1\"}");

    // 2: nothing decoded yet: optional keys are absent, integer keys are 0.
    SondeFix empty;
    empty.type = SondeType::Dfm;
    expect(packet({empty, RxMeta{.frequencyHz = 402700000}, RxResult::Timeout, "", ""}),
           "{\"type\":\"DFM\",\"id\": \"\",\"ser\": \"\",\"frame\": 0,\"vframe\": 0,\"time\": 0,"
           "\"sats\": 0,\"freq\": 402.70,\"rssi\": 0.0,\"afc\": 0,\"launchKT\": 0,\"burstKT\": 0,"
           "\"countKT\": 0,\"crefKT\": 0,\"launchsite\": \"\",\"res\": 1,\"user\":\"\"}");

    // 3: position without PTU or battery; no-position result code; M20 type name.
    SondeFix m20;
    m20.type = SondeType::M20;
    m20.id.assign("ME1234567");
    m20.serial.assign("123-4-56789");
    m20.latitudeDeg = -33.5;
    m20.longitudeDeg = 151.25;
    m20.altitudeM = 5.04f;
    m20.batteryV = 0.0f;  // "not available" in rdz terms: no batt key
    expect(packet({m20, RxMeta{.frequencyHz = 405900000, .rssiDbm = -110.0f}, RxResult::NoPosition,
                   "", "u"}),
           "{\"lat\": -33.50000,\"lon\": 151.25000,\"alt\": 5.0,\"type\":\"M20\","
           "\"id\": \"ME1234567\",\"ser\": \"123-4-56789\",\"frame\": 0,\"vframe\": 0,\"time\": 0,"
           "\"sats\": 0,\"freq\": 405.90,\"rssi\": -110.0,\"afc\": 0,\"launchKT\": 0,"
           "\"burstKT\": 0,\"countKT\": 0,\"crefKT\": 0,\"launchsite\": \"\",\"res\": 4,"
           "\"user\":\"u\"}");

    // 4-6: type names without subtype.
    SondeFix t;
    t.type = SondeType::Mp3h;
    expectTrue(packet({t, rx, RxResult::Ok, "", ""}).find("{\"type\":\"MRZ\",") == 0);
    t.type = SondeType::M10;
    expectTrue(packet({t, rx, RxResult::Ok, "", ""}).find("{\"type\":\"M10\",") == 0);
    t.type = SondeType::Dfm;
    t.subtype.assign("DFMxA");
    expectTrue(packet({t, rx, RxResult::Ok, "", ""}).find("{\"type\":\"DFMxA\",") == 0);

    // 7: RS41 calibration keys, all present.
    SondeFix cal = fullRs41();
    Rs41Calibration c;
    c.rowMask = 1ULL | 2ULL | (1ULL << 50);
    c.firmware = 20215;
    c.txMHz = 403.0f;
    c.board.assign("RSM412");
    c.cpuTempC = 23;
    c.radioTempC = -12;
    c.subframeIndex = 50;
    for (std::size_t i = 0; i < c.subframe.size(); ++i) {
        c.subframe[i] = static_cast<std::uint8_t>(i);
    }
    cal.rs41 = c;
    const std::string calTail =
        "\"res\": 0,\"batt\": 2.9,\"rs41CalibrationRows\":3,\"rs41SubframeIndex\":50,"
        "\"rs41SubframeHex\":\"000102030405060708090a0b0c0d0e0f\","
        "\"rs41CalibrationMask\":\"4000000000003\",\"rs41TxMHz\":403.00000,"
        "\"rs41Firmware\":20215,\"rs41Board\":\"RSM412\",\"rs41CpuC\":23,\"rs41RadioC\":-12,"
        "\"time_ms\":0,\"user\":\"station-1\"}";
    std::string got = packet({cal, rx, RxResult::Ok, "Jokioinen", "station-1"});
    expect(got.substr(got.find("\"res\"")), calTail);

    // 8: only one unrelated row: block present, dependent keys absent.
    c = Rs41Calibration{};
    c.rowMask = 1ULL << 4;
    c.subframeIndex = 4;
    cal.rs41 = c;
    cal.batteryV.reset();
    got = packet({cal, rx, RxResult::Ok, "Jokioinen", "station-1"});
    expect(got.substr(got.find("\"res\"")),
           "\"res\": 0,\"rs41CalibrationRows\":1,\"rs41SubframeIndex\":4,"
           "\"rs41SubframeHex\":\"00000000000000000000000000000000\","
           "\"rs41CalibrationMask\":\"0000000000010\",\"time_ms\":0,\"user\":\"station-1\"}");

    // 9: empty mask, or calibration on a non-RS41 fix: no rs41 keys.
    cal.rs41 = Rs41Calibration{};
    expectTrue(packet({cal, rx, RxResult::Ok, "", ""}).find("rs41") == std::string::npos);

    // 10: strings are escaped, so the payload stays valid JSON.
    SondeFix odd;
    odd.id.assign("A\"B");
    expectTrue(packet({odd, rx, RxResult::Ok, "x\\y", "a\nb"})
                   .find("\"id\": \"A\\\"B\",") != std::string::npos);
    expectTrue(packet({odd, rx, RxResult::Ok, "x\\y", "a\nb"})
                   .find("\"launchsite\": \"x\\\\y\",\"res\": 0,\"user\":\"a\\u000ab\"}") !=
               std::string::npos);

    // 12-13: a buffer that is too small gives 0 and an empty string, never a cut payload.
    const std::size_t need = packet({full, rx, RxResult::Ok, "Jokioinen", "station-1"}).size();
    std::string small(need, 'x');  // one short: no room for the terminator
    expectTrue(encodePacket(std::span<char>(small.data(), need),
                            {full, rx, RxResult::Ok, "Jokioinen", "station-1"}) == 0 &&
               small[0] == '\0');
    std::string exact(need + 1, 'x');
    expectTrue(encodePacket(std::span<char>(exact.data(), need + 1),
                            {full, rx, RxResult::Ok, "Jokioinen", "station-1"}) == need);
    expectTrue(encodePacket(std::span<char>(), {full, rx, RxResult::Ok, "", ""}) == 0);

    // 14: the RS41 extra fields, every group, with its key names.
    SondeFix ex = fullRs41();
    ex.timeMs = 250;
    ex.humiditySensorTempC = -41.26f;
    Rs41Extra x;
    x.has = 0x1ff;
    x.flightMode = 0x1234;
    x.cryptoMode = 2;
    x.referenceTempC = -10;
    x.errorFlags = 0x8001;
    x.heaterPwm = 800;
    x.txPower = 7;
    x.highestSubframe = 50;
    x.statusSubframe = 12;
    x.rawTemp = {160000, 130000, 190000};
    x.rawHumidity = {185000, 130001, 190001};
    x.rawTempHumi = {160002, 130002, 190002};
    x.rawPressure = {160003, 130003, 190003};
    x.ptuRaw = -1234;
    x.gpsMinPr = 20123456;
    x.gpsRawStatus = 0xC5;
    x.gpsSpeedAccuracy = 12;
    x.gpsPdop = 23;
    x.satellites[0] = {5, 0xBF};
    x.satellites[1] = {17, 0x40};
    x.satellites[2] = {30, 0xEA};
    x.satelliteCount = 3;
    x.mainboardSerial.assign("R1234567");
    x.pressureSensorSerial.assign("P7654321");
    x.burstkillStatus = 1;
    x.framesUntilKill = 10000;
    x.launchHeightM = 123;
    x.powerLevel = 4;
    x.softwareResets = 2;
    x.discardedGpsPackets = 9;
    x.gpsPacketsMissing = 3;
    x.xdata.assign("0501A2B3#raw:0200ff");
    ex.rs41x = x;
    got = packet({ex, rx, RxResult::Ok, "Jokioinen", "station-1"});
    expect(got.substr(got.find("\"time_ms\"")),
           "\"time_ms\":250,\"humidity_sensor_temp_c\":-41.3,"
           "\"flight_mode\":4660,\"crypto_mode\":2,\"reference_temp_c\":-10,\"error_flags\":32769,"
           "\"heater_pwm\":800,\"tx_power\":7,\"highest_subframe\":50,\"status_subframe\":12,"
           "\"raw_temp_main\":160000,\"raw_temp_ref1\":130000,\"raw_temp_ref2\":190000,"
           "\"raw_humidity_main\":185000,\"raw_humidity_ref1\":130001,\"raw_humidity_ref2\":190001,"
           "\"raw_temp_humi_main\":160002,\"raw_temp_humi_ref1\":130002,\"raw_temp_humi_ref2\":190002,"
           "\"raw_pressure_main\":160003,\"raw_pressure_ref1\":130003,\"raw_pressure_ref2\":190003,"
           "\"ptu_raw\":-1234,"
           "\"gps_min_pr\":20123456,\"gps_raw_status\":197,\"gps_status_hi2\":3,\"gps_agc_6bit\":5,"
           "\"gps_jam\":3,\"gps_agc\":5,\"gps_pdop_tenths\":23,\"gps_speed_acc_tenths_mps\":12,"
           "\"mainboard_serial\":\"R1234567\",\"pressure_sensor_serial\":\"P7654321\","
           "\"launch_height_m\":123,\"frames_until_kill\":10000,\"discarded_gps_packets\":9,"
           "\"gps_packets_missing\":3,\"software_resets\":2,\"power_level\":4,\"burstkill_status\":1,"
           "\"satellite_info\":[{\"prn\":5,\"quality\":191,\"mes_qi\":5,\"cno\":51},"
           "{\"prn\":17,\"quality\":64,\"mes_qi\":2,\"cno\":0},"
           "{\"prn\":30,\"quality\":234,\"mes_qi\":7,\"cno\":30}],"
           "\"xdata\":\"0501A2B3#raw:0200ff\",\"user\":\"station-1\"}");
    // nothing of it on another sonde type, and no keys for groups the frame did not give
    ex.type = SondeType::Dfm;
    expectTrue(packet({ex, rx, RxResult::Ok, "", ""}).find("flight_mode") == std::string::npos);
    ex.type = SondeType::Rs41;
    ex.rs41x = Rs41Extra{};
    got = packet({ex, rx, RxResult::Ok, "", ""});
    expectTrue(got.find("flight_mode") == std::string::npos && got.find("xdata") == std::string::npos &&
               got.find("satellite_info") == std::string::npos);

    // satellites of the newer GNSS block: status nibble, display value for cno, no mes_qi
    Rs41Extra g;
    g.satellitesGnss = true;
    g.satellites[0] = {1, 10};
    g.satellites[1] = {32, 7};
    g.satelliteCount = 2;
    ex.rs41x = g;
    got = packet({ex, rx, RxResult::Ok, "", "u"});
    expect(got.substr(got.find(",\"satellite_info\"")),
           ",\"satellite_info\":[{\"prn\":1,\"quality\":10,\"mes_qi\":0,\"cno\":45},"
           "{\"prn\":32,\"quality\":7,\"mes_qi\":0,\"cno\":36}],\"user\":\"u\"}");

    // the largest packet (full calibration, twelve channels, full XDATA, long names) fits the
    // 3072-byte buffer of the application
    x.satelliteCount = 12;
    for (std::size_t i = 0; i < 12; ++i) x.satellites[i] = {200, 255};
    x.xdata.assign(std::string(95, '\\'));
    x.gpsMinPr = 4294967295u;
    for (auto *r : {&x.rawTemp, &x.rawHumidity, &x.rawTempHumi, &x.rawPressure}) *r = {16777215, 16777215, 16777215};
    x.flightMode = x.errorFlags = x.heaterPwm = x.framesUntilKill = x.launchHeightM = 65535;
    x.ptuRaw = -32768;
    ex = fullRs41();
    ex.humiditySensorTempC = -99.9f;
    ex.timeMs = 999;
    ex.rs41x = x;
    c = Rs41Calibration{};
    c.rowMask = (1ULL << 51) - 1;
    c.firmware = 65535;
    c.txMHz = 405.99f;
    c.board.assign("RSM4xxxxxx");
    c.cpuTempC = -100;
    c.radioTempC = -100;
    ex.rs41 = c;
    const std::size_t largest =
        packet({ex, rx, RxResult::Ok, std::string(64, '"'), std::string(64, '"')}).size();
    expectTrue(largest > 1500 && largest < 3072 - 256);
    std::printf("largest RS41 packet: %zu bytes\n", largest);

    // 15-16: uptime with and without receiver position.
    expect(uptime({.uptimeMs = 123456,
                   .utcSeconds = 1766836800,
                   .user = "station-1",
                   .rxLatitudeDeg = 60.5,
                   .rxLongitudeDeg = 23.8,
                   .software = "CUFSonde",
                   .version = "0.2.0-dev"}),
           "{\"uptime\": 123.5, \"user\": \"station-1\", \"time\": \"2025-12-27 12:00:00\","
           " \"rxlat\": 60.50000, \"rxlon\": 23.80000, \"SW\": \"CUFSonde\","
           " \"VER\": \"0.2.0-dev\"}");
    expect(uptime({.uptimeMs = 0,
                   .utcSeconds = 951782399,
                   .user = "",
                   .rxLatitudeDeg = 60.5,
                   .rxLongitudeDeg = std::nullopt,
                   .software = "CUFSonde",
                   .version = "0.2.0"}),
           "{\"uptime\": 0.0, \"user\": \"\", \"time\": \"2000-02-28 23:59:59\","
           " \"SW\": \"CUFSonde\", \"VER\": \"0.2.0\"}");

    // The battery of the receiver, only what is known.
    expect(uptime({.uptimeMs = 1000, .utcSeconds = 951782399, .user = "u", .rxLatitudeDeg = {}, .rxLongitudeDeg = {},
                   .software = "CUFSonde", .version = "0.2.0", .batteryV = 3.916F, .batteryPercent = 66,
                   .batteryMa = -128, .batteryMinutes = 940, .cpuC = 51.66F, .powerChipC = -3.04F}),
           "{\"uptime\": 1.0, \"user\": \"u\", \"time\": \"2000-02-28 23:59:59\", \"SW\": \"CUFSonde\", \"VER\": \"0.2.0\","
           " \"batt\": 3.92, \"batt_percent\": 66, \"batt_ma\": -128, \"batt_min_left\": 940,"
           " \"cpu_temp\": 51.7, \"power_temp\": -3.0}");

    // 17-19: date arithmetic around leap days and the epoch.
    char time[20];
    expectTrue(formatUtc(time, 0) && std::string(time) == "1970-01-01 00:00:00");
    expectTrue(formatUtc(time, 951782400) && std::string(time) == "2000-02-29 00:00:00");
    expectTrue(formatUtc(time, 4107542399) && std::string(time) == "2100-02-28 23:59:59");

    std::printf("CUFSonde telemetry encoder: all %d checks passed\n", checks);
    return 0;
}
