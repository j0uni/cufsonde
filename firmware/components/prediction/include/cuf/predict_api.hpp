// SPDX-License-Identifier: GPL-3.0-or-later
// The two prediction APIs a receiver can be pointed at: what to ask and how to read the answer.
//
//   Tawhiri     (Cambridge University Spaceflight, https://github.com/cuspaceflight/tawhiri):
//               answers with the path of the balloon until it lands.
//   Open-Meteo  (https://open-meteo.com/en/docs): answers with the wind at pressure levels; the
//               pages work out the path from it (web/src/predict.js).
//
// Answers are read as they arrive, so their size does not matter. Pure C++, host-tested.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cuf::prediction {

// The latest known place of a sonde.
struct Flight {
    double lat = 0;
    double lon = 0;
    float altitude = 0;     // metres above the sea
    float vertical = 0;     // metres per second, up is positive
    float fall = 0;         // coming down: its speed brought to sea level; 0: not known
    std::int64_t utc = 0;   // when it was there
    bool rising() const { return vertical > 0.5F; }
    bool falling() const { return vertical < -0.5F; }
};

inline constexpr float kBurstM = 30000;    // a usual burst height, for a balloon still going up
// And a usual landing speed. By SondeHub's list of launch sites it is about 5 m/s at most of them
// but about 12 at many, also in Finland. Which one is not known before the burst: between.
inline constexpr float kLandingMs = 9;

// The speed at sea level of something that falls at `speed` at height `h`: under a parachute it
// follows the density of the air (ICAO standard atmosphere).
float seaLevelSpeed(float speed, float h);

// What sondes do. With GPS trouble the height may jump by kilometres, or run at 60 m/s.
inline constexpr float kClimbMost = 15;    // metres per second
inline constexpr float kFallMost = 30;     // the same, brought to sea level

// How fast a balloon has gone up during the last minutes. The speed in one frame swings by tens
// of per cent, which moves the landing by tens of kilometres; heights over time do not.
class Climb {
public:
    void add(float altitude, float vertical, std::uint32_t ms);
    // 0: not going up, or not known yet.
    float speed() const { return falls_ == 0 && seconds_ >= kLeastS ? mean_ : 0; }

private:
    static constexpr float kOverS = 150, kLeastS = 20;
    static constexpr int kFalls = 3;  // so many frames in a row: burst, not one false frame
    bool started_ = false;
    int falls_ = 0;
    float altitude_ = 0, mean_ = 0, seconds_ = 0;
    std::uint32_t ms_ = 0;
};

// `base`: the address in the settings, http(s)://host[:port][/path]. Without a path the usual
// one of that API is added.
std::string tawhiriUrl(std::string_view base, const Flight &flight);
// Sends the place rounded to 0.1 degrees (about 10 km) and nothing else of the flight.
std::string openMeteoUrl(std::string_view base, double lat, double lon);

// Finds the members with a plain value in a JSON text of any size. A value in an array is
// reported with the key of the array. Nothing is checked beyond what is needed to follow it.
class JsonScan {
public:
    using Value = std::function<void(std::string_view key, std::string_view value, bool quoted)>;
    explicit JsonScan(Value value) : value_(std::move(value)) {}
    void feed(std::string_view text);
    // A whole document has been read.
    bool complete() const { return seen_ && depth_ == 0 && !string_ && !broken_; }

private:
    void end();
    Value value_;
    std::string key_, text_;
    int depth_ = 0;
    bool seen_ = false, string_ = false, escape_ = false, quoted_ = false, have_ = false, broken_ = false;
};

struct Point {
    double lat = 0;
    double lon = 0;
};

// The answer of Tawhiri: a point for every minute or less, of which an even selection is kept.
class PathReader {
public:
    PathReader();
    PathReader(const PathReader &) = delete;
    PathReader &operator=(const PathReader &) = delete;
    void feed(std::string_view text) { scan_.feed(text); }
    // Call once at the end. False: not a prediction.
    bool finish();
    const std::vector<Point> &path() const { return path_; }
    std::int64_t seconds() const { return last_ - first_; }  // from the first point to the landing
private:
    static constexpr std::size_t kMost = 40;
    void take(std::string_view key, std::string_view value, bool quoted);
    void point();
    JsonScan scan_;
    std::vector<Point> path_;
    Point at_;
    unsigned have_ = 0;  // 1 latitude, 2 longitude, 4 time
    std::int64_t time_ = 0, first_ = 0, last_ = 0;
    std::size_t count_ = 0, every_ = 1;
};

struct Wind {
    float height = 0;  // metres above the sea
    float east = 0;    // where it blows to, metres per second
    float north = 0;
};

// The answer of Open-Meteo for one hour.
class WindReader {
public:
    WindReader();
    WindReader(const WindReader &) = delete;
    WindReader &operator=(const WindReader &) = delete;
    void feed(std::string_view text) { scan_.feed(text); }
    // Call once at the end. False: not a forecast. Fills winds(), from the ground up.
    bool finish();
    const std::vector<Wind> &winds() const { return winds_; }
    float ground() const { return ground_; }
private:
    static constexpr std::size_t kLevels = 17;
    void take(std::string_view key, std::string_view value, bool quoted);
    JsonScan scan_;
    // speed, direction it comes from, height; the last row is 10 m above the ground
    std::array<std::array<float, 3>, kLevels + 1> level_;
    std::vector<Wind> winds_;
    float ground_ = 0;
};

}  // namespace cuf::prediction
