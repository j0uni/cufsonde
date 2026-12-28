// SPDX-License-Identifier: GPL-3.0-or-later
// Import of the sondes flying near the station from SondeHub ("rdzsonde style" finding).
// This header has no ESP-IDF includes. Everything except NearbyImport is plain C++ and is
// compiled on the host by scripts/cuf-test.sh (src/nearby_core.cpp).
//
// Follows the SondeHub frequency import of rdz_ttgo_sonde (RX_FSK/src/ShFreqImport.cpp and
// conn-sondehub.cpp, Hansi Reiser DL9RDZ and contributors, GPL-2.0-or-later): the query, the
// fields taken per sonde, "tx_frequency before frequency" and the type mapping. See CREDITS.md.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "cuf/sonde.hpp"

namespace cuf::net {

// One sonde of the SondeHub answer that this firmware can listen to.
struct NearbySonde {
    Text<12> serial;                // SondeHub key (same as its "serial" value)
    std::uint32_t frequencyHz = 0;  // tx_frequency preferred over frequency (MHz in the JSON)
    SondeType type = SondeType::Rs41;  // mapped; unsupported types are not reported
    double lat = 0, lon = 0;        // NaN if absent (both or neither)
    float altM = 0;                 // NaN if absent
};

// SondeHub "type" string to SondeType; empty for a type this firmware cannot decode.
// The table and its sources are in src/nearby_core.cpp.
std::optional<SondeType> sondehub_type(std::string_view type);

// Stream parser for the answer of GET /sondes: one JSON object keyed by serial, each value
// an object with the latest telemetry of that sonde. Feed the HTTP body in arbitrary chunks.
// Constant memory (about 150 bytes), no allocation after construction. Reported are sondes
// with a frequency of 400..406 MHz, a decodable type and a serial of [A-Za-z0-9._-] only
// (the values come from anyone who uploads to SondeHub; they end up in channel names).
class SondehubParser {
public:
    explicit SondehubParser(std::function<void(const NearbySonde &)> sink);
    void feed(std::string_view chunk);
    bool finish();              // true: the document ended cleanly
    std::size_t count() const;  // sondes reported

private:
    enum class Field : std::uint8_t { None, Lat, Lon, Alt, Frequency, TxFrequency, Type };
    enum class Capture : std::uint8_t { None, Serial, Key, Value };

    void put(char c);
    void open(char c);
    void close();
    void begin_string();
    void end_string();
    void append(char c);
    void finish_value();
    void emit();

    std::function<void(const NearbySonde &)> sink_;
    std::size_t count_ = 0;
    std::uint32_t depth_ = 0;     // 0 outside the document, 1 in it, 2 in a sonde, more: skipped
    bool failed_ = false;         // not a JSON object at all
    bool done_ = false;           // the outer object was closed
    bool trailing_ = false;       // something other than white space after it
    bool in_string_ = false;
    bool escape_ = false;
    bool expect_key_ = false;     // at depth 1 or 2: the next string is a key
    bool sonde_object_ = false;   // the value at depth 2 is an object (not an array)
    Capture capture_ = Capture::None;
    Field field_ = Field::None;
    std::array<char, 32> text_{};  // key or value being read; longer text matches nothing
    std::uint8_t text_len_ = 0;
    bool text_overflow_ = false;

    // The sonde being read.
    Text<12> serial_;
    bool serial_ok_ = false;
    bool type_ok_ = false;
    SondeType type_ = SondeType::Rs41;
    double lat_ = 0, lon_ = 0, alt_ = 0, frequency_ = 0, tx_frequency_ = 0;
};

// What to ask for and how often. distanceKm, maxAgeH and intervalMin are brought into the
// limits of the settings (1..700, 1..48, 5..1440) wherever they are used.
struct NearbyImportConfig {
    double lat = 0, lon = 0;  // station position, degrees; NaN = not set
    int distanceKm = 150;
    int maxAgeH = 2;
    int intervalMin = 15;
};

struct NearbyImportStatus {
    enum class Result : std::uint8_t { Never, Ok, NoNetwork, NoPosition, HttpError, ParseError };
    Result result = Result::Never;
    int httpStatus = 0;           // of the last request that got an answer; 0 otherwise
    std::uint32_t lastTryMs = 0;  // uptime of the last attempt (also NoNetwork / NoPosition)
    std::uint32_t count = 0;      // sondes handed over by the last successful fetch
};

inline constexpr std::size_t kNearbyMax = 24;             // sondes kept from one answer
inline constexpr std::size_t kNearbyBodyLimit = 256 * 1024;
inline constexpr std::uint32_t kNearbyFirstDelayMs = 10'000;  // after the uplink came up
inline constexpr std::uint32_t kNearbyRetryMs = 60'000;       // first retry after a failure

bool nearby_position_valid(const NearbyImportConfig &config);

// Writes the request URL with the position rounded to 0.01 degrees (about 1 km; the only
// thing this feature sends). Returns its length, or 0 without a valid position or when `out`
// is too small (128 bytes are enough). The text is NUL-terminated, empty when 0 is returned.
std::size_t nearby_url(const NearbyImportConfig &config, std::span<char> out);

// True when two configurations lead to the same request (the interval may differ).
bool nearby_same_query(const NearbyImportConfig &a, const NearbyImportConfig &b);

// Great-circle distance in km.
double nearby_distance_km(double lat1, double lon1, double lat2, double lon2);

// Keeps the kNearbyMax sondes nearest to a position; sondes without a position come after
// all others, in the order they arrived.
class NearestSet {
public:
    NearestSet(double lat, double lon) : lat_(lat), lon_(lon) {}
    void add(const NearbySonde &sonde);
    std::size_t seen() const { return seen_; }
    // Nearest first. Sorts in place; valid until the next add().
    std::span<const NearbySonde> sorted();

private:
    struct Rank {
        float km;           // infinity without a position
        std::uint32_t seq;  // order of arrival
    };
    static bool before(const Rank &a, const Rank &b) {
        return a.km < b.km || (a.km == b.km && a.seq < b.seq);
    }
    double lat_, lon_;
    std::array<NearbySonde, kNearbyMax> sondes_{};
    std::array<Rank, kNearbyMax> ranks_{};
    std::size_t size_ = 0;
    std::uint32_t seen_ = 0;
};

// When to fetch. A millisecond uptime clock goes in (wrap-around is handled); no side
// effects. First fetch kNearbyFirstDelayMs after the uplink came up or the query changed,
// then every interval; after a failure in 1 min, doubling up to the interval. When the
// uplink comes back, a fetch that fell due meanwhile is done after kNearbyFirstDelayMs; one
// that is not due yet keeps its time.
class ImportSchedule {
public:
    enum class Step : std::uint8_t {
        Idle,        // nothing to do now
        Fetch,       // do the request, then call done()
        NoNetwork,   // a fetch was asked for but the uplink is down (reported once)
        NoPosition,  // a fetch is due but there is no station position (next try in one interval)
    };

    void configure(int intervalMin, bool queryChanged, std::uint32_t nowMs);
    void link(bool up, std::uint32_t nowMs);
    void request_now();  // fetchNow(): as soon as the uplink allows
    Step poll(bool hasPosition, std::uint32_t nowMs);
    void done(bool ok, std::uint32_t nowMs);  // result of a Fetch

    bool link_up() const { return up_; }
    std::uint32_t retry_ms() const;  // delay the next failure would get

private:
    std::uint32_t interval_ms_ = 15 * 60'000;
    std::uint32_t due_ms_ = 0;
    std::uint32_t failures_ = 0;
    bool up_ = false;
    bool scheduled_ = false;  // due_ms_ is set
    bool now_ = false;     // request_now() pending
    bool report_ = false;  // say NoNetwork once
};

// The fetch task (src/nearby_import.cpp, ESP-IDF). HTTPS with the certificate bundle, 10 s
// time-outs, at most kNearbyBodyLimit of body, the kNearbyMax nearest sondes kept. Runs only
// while the station network is up (cuf::net::status().link). All methods are safe from any
// task. Instances are independent; the application needs one.
class NearbyImport {
public:
    // Called on the import task after a successful fetch (also with an empty span when
    // nobody is flying). The span is valid during the call only. Must not call start() or
    // stop() of the same object.
    using Sink = std::function<void(std::span<const NearbySonde>)>;

    NearbyImport();
    ~NearbyImport();
    NearbyImport(const NearbyImport &) = delete;
    NearbyImport &operator=(const NearbyImport &) = delete;

    // When supplied, sampled by the import task before deciding whether to fetch.
    using PositionSource = std::function<std::optional<std::pair<double, double>>()>;
    void start(const NearbyImportConfig &, Sink, PositionSource position = {});
    void stop();       // no sink call after this returns; a request in flight is abandoned
    void fetchNow();
    NearbyImportStatus status() const;  // thread-safe

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace cuf::net
