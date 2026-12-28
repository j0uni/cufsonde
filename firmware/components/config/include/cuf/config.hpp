// SPDX-License-Identifier: GPL-3.0-or-later
// CUFSonde settings: one typed model, stored and exchanged as one JSON document.
// Pure C++ (no ESP-IDF includes); the NVS store is in config_store.hpp.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cuf::config {

inline constexpr int kSchemaVersion = 1;
inline constexpr std::size_t kMaxNetworks = 9;    // station networks, besides the receiver's own AP
inline constexpr std::size_t kMaxChannels = 24;
inline constexpr std::size_t kMaxJsonBytes = 5376;  // stored document; see store.cpp for the reason

enum class BoardType : std::uint8_t { Auto, TBeam, TBeam07, LoRa32V21, M5Core, M5Core2, Cyd, Custom };
std::string_view to_string(BoardType type);

struct BoardPins {
    int radio_sck = -1;
    int radio_miso = -1;
    int radio_mosi = -1;
    int radio_cs = -1;
    int radio_reset = -1;
    int oled_sda = -1;
    int oled_scl = -1;
    int oled_reset = -1;
    int button = -1;
    int gps_rx = -1;
    bool operator==(const BoardPins&) const = default;
};

struct Board {
    BoardType type = BoardType::Auto;
    BoardPins pins;
    bool operator==(const Board&) const = default;
};

enum class UpdateChannel : std::uint8_t { Prod, Dev };
std::string_view to_string(UpdateChannel channel);

struct Update {
    UpdateChannel channel = UpdateChannel::Prod;
    bool automatic = true;
    int interval_days = 7;
    bool operator==(const Update&) const = default;
};

// What a channel listens for. M10M20 is the combined detector of rdz ("Mxx").
enum class SondeKind : std::uint8_t { Rs41, Rs92, Dfm, M10M20, M10, M20, Mp3h };
inline constexpr std::size_t kSondeKinds = 7;
std::string_view to_string(SondeKind kind);  // "RS41", "RS92", "DFM", "M10M20", "M10", "M20", "MP3H"
std::optional<SondeKind> sonde_kind_from(std::string_view text);

// Receiver bandwidths are set per decoder family, as in rdz config.txt.
enum class Family : std::uint8_t { Rs41, Rs92, Dfm, M10M20, Mp3h };
inline constexpr std::size_t kFamilies = 5;
Family family_of(SondeKind kind);
std::string_view key_of(Family family);  // "rs41", "rs92", "dfm", "m10m20", "mp3h"

struct Network {
    std::string ssid;
    std::string password;  // empty = open network
    bool operator==(const Network&) const = default;
};

struct Station {
    std::string name = "cufsonde";  // hostname and MQTT client id stem
    std::optional<double> lat;      // degrees; unset = no fixed receiver position
    std::optional<double> lon;
    std::optional<double> alt_m;
    bool gps = true;                // use the board's GPS module, when it has one
    int battery_mah = 0;            // capacity of the battery, 0 = not known
    bool operator==(const Station&) const = default;
};

struct Wifi {
    Network ap{"CUFSonde", "CUFSonde-setup"};  // the receiver's own fallback access point
    std::vector<Network> networks;             // tried in order of signal strength
    bool operator==(const Wifi&) const = default;
};

struct Mqtt {
    bool enabled = false;
    std::string host;
    std::uint16_t port = 1883;
    std::string user;
    std::string password;
    // Topics are the prefix + "packet" / "uptime" / "status" / "gps". "{station}" in it stands for
    // the station name, so that receivers with the same settings do not share topics.
    std::string prefix = "cufsonde/{station}/";
    std::uint32_t report_interval_s = 60;
    std::uint32_t position_interval_s = 0;  // "gps": where the receiver is; 0 = not sent
    bool operator==(const Mqtt&) const = default;
};

// Where decoded frames go besides MQTT. Read at boot.
struct Chasemapper {
    bool enabled = false;
    std::string host;            // the computer Chasemapper runs on
    std::uint16_t port = 55672;  // its "Horus UDP" input
    bool operator==(const Chasemapper&) const = default;
};

struct Aprs {
    bool enabled = false;
    std::string host = "radiosondy.info";
    std::uint16_t port = 14580;
    std::string callsign;
    std::string passcode;
    bool operator==(const Aprs&) const = default;
};

struct Outputs {
    bool rdz_app = false;  // wait for the rdzSonde Android app on TCP port 14570
    Chasemapper chasemapper;
    bool sd_card = false;  // log to the board's SD card, when it has a slot
    Aprs aprs{};
    bool operator==(const Outputs&) const = default;
};

// Who works out where a sonde comes down.
enum class PredictionKind : std::uint8_t {
    Off,
    Sonde,      // the pages, from the wind the sonde itself has met; no server
    OpenMeteo,  // the same with a wind forecast from an Open-Meteo server
    Tawhiri,    // a Tawhiri server
};
std::string_view to_string(PredictionKind kind);  // "off", "sonde", "open_meteo", "tawhiri"

struct Prediction {
    PredictionKind kind = PredictionKind::Sonde;
    std::string url;  // http(s)://host[:port][/path], up to 127; OpenMeteo: empty = the public server
    bool operator==(const Prediction&) const = default;
};

// Fetch the sondes flying near the station from SondeHub and scan their frequencies
// (rdz_ttgo_sonde "SondeHub frequency import"). Sends the station position, rounded to 0.01
// degree; off by default. Used with ScanMode::List only.
struct ScanImport {
    bool enabled = false;
    int distance_km = 150;  // 1..700
    int max_age_h = 2;      // 1..48: how recently the sonde must have been heard by anyone
    int interval_min = 15;  // 5..1440
    bool operator==(const ScanImport&) const = default;
};

// Step through a band and listen on every step for each of `types`.
inline constexpr std::size_t kMaxSweepTypes = 4;
inline constexpr int kMaxSweepSteps = 1000;
struct ScanSweep {
    int start_khz = 400000;
    int end_khz = 406000;  // inclusive
    int step_khz = 100;
    std::vector<SondeKind> types{SondeKind::Rs41};  // 1..kMaxSweepTypes, no repeats
    bool operator==(const ScanSweep&) const = default;
};

// Where the receiver looks for sondes: one or the other, never both.
enum class ScanMode : std::uint8_t {
    List,   // the active stored channels, and those of the import when it is on
    Sweep,  // every step of ScanSweep; the channels stay selectable by hand
};
std::string_view to_string(ScanMode mode);  // "list", "sweep"

// Which sonde it stays on, in both scan modes.
enum class Follow : std::uint8_t {
    First,       // the first one heard, for as long as it transmits
    Descending,  // one that is coming down at or below Scan::altitude_m
};
std::string_view to_string(Follow follow);  // "first", "descending"

struct Scan {
    ScanMode mode = ScanMode::List;
    ScanImport import;
    ScanSweep sweep;
    Follow follow = Follow::Descending;
    int altitude_m = 1500;    // for Follow::Descending; 0: never stay, always scan
    int manual_lock_min = 15;  // a frequency chosen by hand is let go after this; 0: never
    bool rs92_orbits = true;   // download the GPS orbits an RS92 position needs, when one is listened for
    bool imports() const { return mode == ScanMode::List && import.enabled; }
    bool operator==(const Scan&) const = default;
};

struct Bandwidth {
    std::uint32_t rx_hz;
    std::uint32_t afc_hz;
    bool operator==(const Bandwidth&) const = default;
};

struct Radio {
    std::int32_t freq_offset_hz = 0;
    // Indexed by Family. Defaults are those of rdz_ttgo_sonde (Sonde.cpp).
    std::array<Bandwidth, kFamilies> bandwidth{{
        {6300, 12500}, {12500, 12500}, {10400, 20800}, {12500, 20800}, {12500, 12500}}};
    const Bandwidth& bandwidth_for(SondeKind kind) const {
        return bandwidth[static_cast<std::size_t>(family_of(kind))];
    }
    bool operator==(const Radio&) const = default;
};

struct Channel {
    std::uint32_t freq_hz = 0;
    SondeKind kind = SondeKind::Rs41;
    bool active = true;
    std::string name;  // launch site or free text, up to 16 bytes
    bool operator==(const Channel&) const = default;
};

struct Display {
    int saver_mode = 0;  // 0 never off, 1 always off after saver_s, 2 off when nothing is received
    int saver_s = 0;
    int contrast = -1;   // OLED 0..255, -1 = panel default
    int tft_orient = 1;  // 0..3
    bool operator==(const Display&) const = default;
};

struct Spectrum {
    int start_mhz = 400;
    int channel_khz = 10;
    int noise_floor_dbm = -125;
    bool marker = true;
    bool operator==(const Spectrum&) const = default;
};

struct History {
    int mode = 0;  // 0 off, 1 last reception, 2 last reception and sampled track
    bool operator==(const History&) const = default;
};

// Access to the HTTP API (docs/API.md). The token guards writes and the settings read.
struct Http {
    std::string token;  // empty = open to the local network, else 12 to 64 printable ASCII
    bool operator==(const Http&) const = default;
};

struct Settings {
    Board board;
    Station station;
    Wifi wifi;
    Mqtt mqtt;
    Outputs outputs;
    Prediction prediction;
    Scan scan;
    Radio radio;
    std::vector<Channel> channels;
    Display display;
    Spectrum spectrum;
    History history;
    Http http;
    Update update;
    bool operator==(const Settings&) const = default;
};

// mqtt.prefix with the station name filled in.
std::string topic_prefix(const Settings& s);

// nullopt when the settings are usable, else "path: reason" for the first problem found.
std::optional<std::string> validate(const Settings& settings);

enum class Secrets { Include, Redact, Stored };

// Redact leaves every password out and writes "password_set": true|false in its place, and
// "token_set" and "passcode_set" instead of the HTTP token and APRS passcode. Use Redact
// for anything shown, logged or sent to a browser. Stored includes secrets but leaves out
// unused board pins.
std::string to_json(const Settings& settings, Secrets secrets = Secrets::Include);

// Compact NVS document, or nullopt when its encoded bytes exceed the storage limit.
std::optional<std::string> encode_for_store(const Settings& settings);

struct ParseResult {
    std::optional<Settings> settings;  // set only when the document parsed and validated
    std::string error;
};

// Keys that are absent keep the value of `base` (defaults when base is null), so a stored
// document from an older version and a partial update from the UI both work. `networks`
// and `channels` are replaced as a whole when present. A network, the AP or the broker
// without a "password" key keeps the password `base` has for it (network matched by SSID),
// which is how a redacted document is saved back without losing secrets; the same holds for
// "http.token" and "outputs.aprs.passcode". An empty string clears a secret. The redaction
// flags are ignored.
// Without `base` the text is a stored document: one written before "scan.mode" and
// "scan.follow" existed has its switches "list", "sweep.enabled" and "skip_high" translated.
ParseResult from_json(std::string_view text, const Settings* base = nullptr);

}  // namespace cuf::config
