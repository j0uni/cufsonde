// SPDX-License-Identifier: GPL-3.0-or-later
// The two prediction APIs (components/prediction): the questions, and answers in the shape the
// documentation of each gives, cut into pieces of every size. With a file name and "wind" or
// "path" it reads a saved answer instead and prints what it found.
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "check.hpp"
#include "cuf/predict_api.hpp"

using namespace cuf::prediction;

static bool has(const std::string &text, const char *part) { return text.find(part) != std::string::npos; }

template <typename Reader>
static bool read(Reader &reader, const std::string &text, std::size_t piece) {
    for (std::size_t i = 0; i < text.size(); i += piece) reader.feed(std::string_view(text).substr(i, piece));
    return reader.finish();
}

static std::string point(double lat, double lon, int seconds) {
    char out[160];
    std::snprintf(out, sizeof out, R"({"altitude": 900.5, "datetime": "2026-12-28T%02d:%02d:%02dZ", "latitude": %.6f, "longitude": %.6f})",
                  23 + seconds / 3600, seconds / 60 % 60, seconds % 60, lat, lon);
    return out;
}

int main(int argc, char **argv) {
    if (argc == 3) {
        std::ifstream in(argv[1], std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), {}};
        if (std::string(argv[2]) == "path") {
            PathReader r;
            const bool ok = read(r, text, 512);
            std::printf("path: %s, %zu points, %lld s\n", ok ? "ok" : "bad", r.path().size(), static_cast<long long>(r.seconds()));
            return ok ? 0 : 1;
        }
        WindReader r;
        const bool ok = read(r, text, 512);
        std::printf("wind: %s, ground %.0f m\n", ok ? "ok" : "bad", static_cast<double>(r.ground()));
        for (const Wind &w : r.winds()) std::printf("  %6.0f m  %6.1f east %6.1f north\n", static_cast<double>(w.height), static_cast<double>(w.east), static_cast<double>(w.north));
        return ok ? 0 : 1;
    }

    // The fall brought to sea level: 5 m/s there is about 17 m/s at 20 km.
    CHECK(std::abs(seaLevelSpeed(18.65F, 20000) - 5) < 0.05F && seaLevelSpeed(5, 0) == 5);

    // ---- the climb: 4.5 m/s, though each frame says something else
    Climb climb;
    std::uint32_t ms = 0xFFFFF000U;  // the clock may go round
    float height = 1000;
    climb.add(height, 5, ms);
    CHECK(climb.speed() == 0);
    for (int i = 1; i <= 400; ++i) {
        height += 4.5F;
        climb.add(height + (i % 2 ? 2.0F : 0.0F), i % 2 ? 7.5F : 2.0F, ms += 1000);
        if (i == 10) CHECK(climb.speed() == 0);
        if (i >= 30) CHECK(std::abs(climb.speed() - 4.5F) < 0.1F);
    }
    height += 200 * 4.5F;  // not heard for 200 s
    climb.add(height, 9, ms += 200000);
    CHECK(std::abs(climb.speed() - 4.5F) < 0.1F);
    // GPS trouble: the height jumps up and stays there, runs away, and comes back.
    for (const float jump : {3000.0F, 60.0F, 60.0F, 60.0F, -3180.0F}) climb.add(height += jump, 150, ms += 1000);
    CHECK(std::abs(climb.speed() - 4.5F) < 0.1F);
    climb.add(height, -20, ms += 1000);  // one false frame
    CHECK(climb.speed() == 0);
    climb.add(height += 9, 5, ms += 1000);
    CHECK(std::abs(climb.speed() - 4.5F) < 0.1F);
    for (int i = 0; i < 3; ++i) climb.add(height -= 20, -20, ms += 1000);  // burst
    CHECK(climb.speed() == 0);
    climb.add(height, 5, ms += 1000);
    CHECK(climb.speed() == 0);

    // ---- what Tawhiri is asked
    Flight f{60.5, -23.75, 8000.6F, -9, 0, 1798459230};  // 2026-12-28 12:00:30
    std::string url = tawhiriUrl("http://192.0.2.10:8000", f);
    CHECK(url.starts_with("http://192.0.2.10:8000/api/v1/?profile=standard_profile&launch_latitude=60.50000&launch_longitude=336.25000&launch_datetime=2026-12-28T12:00:30Z&"));
    CHECK(has(url, "launch_altitude=8000&") && has(url, "burst_altitude=8002&") && has(url, "ascent_rate=9.00&"));
    char down[32];
    std::snprintf(down, sizeof down, "descent_rate=%.2f", static_cast<double>(seaLevelSpeed(9, 8000.6F)));
    CHECK(has(url, down));
    f.fall = 6.25F;
    CHECK(has(tawhiriUrl("http://a", f), "descent_rate=6.25"));
    f.fall = 90;
    CHECK(has(tawhiriUrl("http://a", f), "descent_rate=25.00"));
    f.vertical = 5.5F;
    url = tawhiriUrl("https://a/own/path/", f);
    CHECK(url.starts_with("https://a/own/path/?profile") && has(url, "ascent_rate=5.50&burst_altitude=30001&descent_rate=9.00"));
    f.altitude = 33000;
    CHECK(has(tawhiriUrl("http://a/", f), "http://a/api/v1/?") && has(tawhiriUrl("http://a/", f), "burst_altitude=34001"));

    // ---- what Open-Meteo is asked: a rounded place
    url = openMeteoUrl("https://api.open-meteo.com/v1/forecast", 60.5204, 23.8121);
    CHECK(url.starts_with("https://api.open-meteo.com/v1/forecast?latitude=60.5&longitude=23.8&hourly=wind_speed_10m,wind_direction_10m,wind_speed_1000hPa,wind_direction_1000hPa,geopotential_height_1000hPa,"));
    CHECK(url.ends_with("geopotential_height_10hPa&models=gfs_global&wind_speed_unit=ms&timeformat=unixtime&forecast_hours=1") && url.size() < 1700);
    CHECK(openMeteoUrl("http://a:1", 1, 2).starts_with("http://a:1/v1/forecast?latitude=1.0&") && !has(openMeteoUrl("http://a:1", 1, 2), "models"));

    // ---- the path, over midnight, with everything else a server adds
    std::string body = R"({"metadata": {"start_datetime": "2020-01-01T00:00:00Z"}, "prediction": [{"stage": "ascent", "trajectory": [)" +
                       point(60, 359.5, 0) + "," + point(60.0001, 359.6, 1) + R"(]}, {"stage": "descent", "trajectory": [)";
    // Past 24 h the day changes; keep the hour field legal by hand.
    for (int i = 0; i < 100; ++i) body += point(60 + i * 0.01, 0.5 + i * 0.01, 2 + i * 30) + ",";
    body += R"({"altitude": -3, "datetime": "2026-12-29T00:10:00.5Z", "latitude": 61.5, "longitude": 1.75}]}],)"
            R"( "request": {"launch_latitude": 1.0, "launch_datetime": "2026-12-28T23:00:00Z", "dataset": "x \" } ] y"}, "warnings": {"w": {"count": 1, "description": "a, b"}}})";
    for (const std::size_t piece : {std::size_t{1}, std::size_t{7}, std::size_t{512}, body.size()}) {
        PathReader r;
        CHECK(read(r, body, piece));
        CHECK(r.path().size() >= 20 && r.path().size() <= 41 && r.seconds() == 70 * 60);
        CHECK(r.path().front().lon == -0.5 && r.path().back().lat == 61.5 && r.path().back().lon == 1.75);
        for (std::size_t i = 1; i < r.path().size(); ++i) CHECK(r.path()[i].lat > r.path()[i - 1].lat);
    }
    for (const std::string &bad : {std::string(), std::string("<html>"), std::string("{}"), body.substr(0, body.size() / 2),
                                   std::string(R"({"error": {"type": "RequestException", "description": "Parameter"}})")}) {
        PathReader r;
        CHECK(!read(r, bad, 64));
    }

    // ---- the wind
    const std::string forecast =
        R"({"latitude":60.5,"elevation":90.0,"hourly_units":{"time":"unixtime","wind_speed_10m":"m/s","wind_direction_10m":"°"},)"
        R"("hourly":{"time":[1798459200,1798462800],"wind_speed_10m":[4.0,9],"wind_direction_10m":[270,9],)"
        R"("wind_speed_1000hPa":[4],"wind_direction_1000hPa":[270],"geopotential_height_1000hPa":[60.0],)"
        R"("wind_speed_500hPa":[20.0],"wind_direction_500hPa":[180],"geopotential_height_500hPa":[5500.00],)"
        R"("wind_speed_300hPa":[null],"wind_direction_300hPa":[180],"geopotential_height_300hPa":[9000],)"
        R"("wind_speed_50hPa":[10],"wind_direction_50hPa":[90],"geopotential_height_50hPa":[20500]}})";
    for (const std::size_t piece : {std::size_t{1}, std::size_t{5}, forecast.size()}) {
        WindReader r;
        CHECK(read(r, forecast, piece) && r.ground() == 90 && r.winds().size() == 3);  // not the 1000 hPa in the ground, not the null
        CHECK(r.winds()[0].height == 100 && std::abs(r.winds()[0].east - 4) < 1e-4F && std::abs(r.winds()[0].north) < 1e-4F);
        CHECK(r.winds()[1].height == 5500 && std::abs(r.winds()[1].north - 20) < 1e-4F);
        CHECK(std::abs(r.winds()[2].east + 10) < 1e-4F);
    }
    for (const std::string &bad : {std::string("{}"), std::string(R"({"error":true,"reason":"x"})"), forecast.substr(0, 400)}) {
        WindReader r;
        CHECK(!read(r, bad, 64));
    }
    std::printf("prediction servers: %d checks passed\n", g_checks);
}
