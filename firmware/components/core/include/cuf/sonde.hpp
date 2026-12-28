// SPDX-License-Identifier: GPL-3.0-or-later
// Sonde data types shared by decoders, scanner, telemetry and UI. No ESP-IDF includes.
//
// The set of fields follows rdz_ttgo_sonde's SondeInfo/SondeData (RX_FSK/src/Sonde.h) so that
// every one of the seven decoders has a place for what it decodes. Unlike there, a value that
// was not decoded is an empty std::optional, never NaN or a magic zero.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace cuf {

// Order and count match rdz `enum SondeType`; do not reorder (stored in channel lists).
// M10M20 is the "detect which of the two" receive mode: a channel may be configured with it,
// a decoded fix reports M10 or M20 once the frame type is known.
enum class SondeType : std::uint8_t { Dfm, Rs41, Rs92, M10M20, M10, M20, Mp3h };

inline constexpr std::size_t kSondeTypeCount = 7;

// Short name for displays and logs.
constexpr std::string_view displayName(SondeType t) {
    constexpr std::string_view names[kSondeTypeCount] = {"DFM", "RS41", "RS92", "Mxx",
                                                         "M10", "M20",  "MP3H"};
    return names[static_cast<std::size_t>(t)];
}

// Name used in the MQTT packet "type" key when no finer subtype is known (SondeHub naming,
// rdz `sondeTypeStrSH`). Part of the telemetry contract.
constexpr std::string_view telemetryName(SondeType t) {
    constexpr std::string_view names[kSondeTypeCount] = {"DFM", "RS41", "RS92", "Mxx",
                                                         "M10", "M20",  "MRZ"};
    return names[static_cast<std::size_t>(t)];
}

constexpr bool isMeteomodem(SondeType t) {
    return t == SondeType::M10M20 || t == SondeType::M10 || t == SondeType::M20;
}

// Outcome of one receive window. Numeric values are the rdz `RxResult` values and go out
// unchanged as the "res" key of the MQTT packet.
enum class RxResult : std::uint8_t {
    Ok = 0,          // header and all data good, position valid
    Timeout = 1,     // no header detected in the window
    Error = 2,       // header detected but data not decodable (CRC, parity, incomplete cycle)
    Unknown = 3,     // nothing received on this channel yet
    NoPosition = 4,  // frame good but it carries no valid position
};

// Fixed-capacity NUL-terminated text (N includes the terminator). Longer input is cut.
template <std::size_t N>
struct Text {
    std::array<char, N> data{};

    constexpr void assign(std::string_view s) {
        const std::size_t n = s.size() < N - 1 ? s.size() : N - 1;
        for (std::size_t i = 0; i < n; ++i) {
            data[i] = s[i];
        }
        for (std::size_t i = n; i < N; ++i) {
            data[i] = '\0';
        }
    }
    constexpr void clear() { data.fill('\0'); }
    constexpr bool empty() const { return data[0] == '\0'; }
    constexpr const char *c_str() const { return data.data(); }
    constexpr std::string_view view() const {
        std::size_t n = 0;
        while (n < N && data[n] != '\0') {
            ++n;
        }
        return std::string_view(data.data(), n);
    }
};

// What the radio reported while the bytes of a frame were received.
struct RxMeta {
    // Tuned (nominal channel) frequency.
    std::uint32_t frequencyHz = 0;
    // Received signal strength, negative dBm.
    std::optional<float> rssiDbm = std::nullopt;
    // Frequency correction applied by the radio's AFC; empty on radios without AFC readout.
    std::optional<std::int32_t> afcHz = std::nullopt;
};

// One entry of the frequency list the scanner walks through.
struct Channel {
    std::uint32_t frequencyHz = 0;
    SondeType type = SondeType::Rs41;
    bool active = false;
    Text<18> launchsite;                   // free text, goes out as "launchsite"
};

// RS41 calibration metadata collected from CRC-checked subframe rows (CUFSonde addition).
// `rowMask` bit n is set when calibration row n (0..50) has been received; the other fields
// are meaningful only as far as their rows are present: bit 0 -> txMHz, bit 1 -> firmware,
// bit 50 -> cpuTempC/radioTempC. `board` is empty until its rows are complete.
struct Rs41Calibration {
    std::uint64_t rowMask = 0;
    std::uint16_t firmware = 0;
    float txMHz = 0;
    Text<11> board;
    std::int8_t cpuTempC = 0;
    std::int8_t radioTempC = 0;
    std::uint8_t subframeIndex = 0;           // index of the most recent row
    std::array<std::uint8_t, 16> subframe{};  // its 16 bytes
};

// RS41: what one frame carries besides the usual telemetry (CUFSonde addition). Field
// selection, offsets and the MQTT key names follow earlier
// unpublished code by the CUFSonde author, which took the offsets from rs1729's rs41mod.c
// and bazjo's RS41_Decoding. Raw values as sent; nothing here is calibrated. Belongs to the
// latest frame only. `has` says which groups that frame (and the calibration rows received
// so far) gave.
struct Rs41Extra {
    enum : std::uint16_t {
        kStatus = 1 << 0,       // status block: flightMode .. statusSubframe
        kMeasurement = 1 << 1,  // raw temperature, humidity and humidity-sensor temperature
        kPressure = 1 << 2,     // raw pressure and ptuRaw (long measurement block only)
        kGpsRaw = 1 << 3,       // gpsMinPr, gpsRawStatus
        kGpsAccuracy = 1 << 4,  // gpsSpeedAccuracy, gpsPdop
        kMainboardSerial = 1 << 5,
        kPressureSerial = 1 << 6,
        kBurstkill = 1 << 7,    // calibration row 2
        kRow50 = 1 << 8,        // framesUntilKill .. gpsPacketsMissing
    };
    std::uint16_t has = 0;

    std::uint16_t flightMode = 0;
    std::uint8_t cryptoMode = 0;
    std::int8_t referenceTempC = 0;
    std::uint16_t errorFlags = 0;
    std::uint16_t heaterPwm = 0;
    std::uint8_t txPower = 0;
    std::uint8_t highestSubframe = 0;
    std::uint8_t statusSubframe = 0;

    // 24-bit counts: main, reference 1, reference 2.
    std::array<std::uint32_t, 3> rawTemp{};
    std::array<std::uint32_t, 3> rawHumidity{};
    std::array<std::uint32_t, 3> rawTempHumi{};
    std::array<std::uint32_t, 3> rawPressure{};
    std::int16_t ptuRaw = 0;

    std::uint32_t gpsMinPr = 0;
    std::uint8_t gpsRawStatus = 0;        // packed byte: top 2 bits and low 6 bits are sent apart
    std::uint8_t gpsSpeedAccuracy = 0;    // 0.1 m/s
    std::uint8_t gpsPdop = 0;             // 0.1

    struct Satellite {
        std::uint8_t prn = 0;
        std::uint8_t quality = 0;         // as sent: signal level in the low 5 bits, quality above
    };
    std::array<Satellite, 12> satellites{};
    std::uint8_t satelliteCount = 0;      // entries of `satellites` that are tracked (prn != 0)
    // true: from the satellite block of the newer GNSS frames (0x83); `quality` is then its
    // 4-bit status of the satellite, not the quality byte of the classic GPS info block.
    bool satellitesGnss = false;

    Text<11> mainboardSerial;
    Text<11> pressureSensorSerial;
    std::uint8_t burstkillStatus = 0;
    std::uint16_t framesUntilKill = 0;
    std::uint16_t launchHeightM = 0;
    std::uint8_t powerLevel = 0;
    std::uint8_t softwareResets = 0;
    std::uint8_t discardedGpsPackets = 0;
    std::uint8_t gpsPacketsMissing = 0;

    // XDATA (block 0x7E, additional instruments such as an ozone sensor): the text of each
    // block of the frame, joined with '#'. A block that is not plain text is given as
    // "raw:" and its bytes in hex. Cut to what fits.
    Text<96> xdata;
};

// Everything known about the sonde on the current channel. A decoder owns one SondeFix,
// clears it in reset() and updates it frame by frame (several types spread a full fix over
// more than one frame), so it is the accumulated state after the latest frame.
struct SondeFix {
    SondeType type = SondeType::Rs41;      // actual type (M10 or M20 once known)
    Text<11> subtype;                      // finer model name for the "type" key, e.g.
                                           // "RS41-SGP", "DFM09", "DFM17", "DFMxA"; empty if unknown
    Text<10> id;                           // APRS-style object id (rdz `id`)
    Text<12> serial;                       // manufacturer serial (rdz `ser`)

    std::optional<double> latitudeDeg;     // WGS84, north positive
    std::optional<double> longitudeDeg;    // WGS84, east positive
    std::optional<float> altitudeM;        // GPS altitude
    std::optional<float> verticalMs;       // climb rate, up positive
    std::optional<float> horizontalMs;     // ground speed
    std::optional<float> headingDeg;       // course over ground, 0..360
    std::optional<std::uint8_t> satellites;

    std::optional<std::uint32_t> timeUtc;  // Unix seconds, UTC
    std::uint16_t timeMs = 0;              // fraction of timeUtc (RS41)
    std::optional<std::uint32_t> frame;    // frame counter as sent by the sonde
    std::optional<std::uint32_t> virtualFrame;  // monotonic counter: frame if the sonde has a
                                                // continuous one, else derived from GPS time

    // RS41 shut-down timers, seconds.
    std::optional<std::uint16_t> launchTimerS;     // rdz launchKT
    std::optional<std::uint16_t> burstTimerS;      // rdz burstKT
    std::optional<std::uint16_t> countdownS;       // rdz countKT
    std::optional<std::uint16_t> countdownFrame;   // rdz crefKT: frame in which countdownS was sent

    std::optional<float> temperatureC;
    std::optional<float> humiditySensorTempC;
    std::optional<float> humidityPct;
    std::optional<float> pressureHpa;
    std::optional<float> batteryV;

    std::optional<Rs41Calibration> rs41;
    std::optional<Rs41Extra> rs41x;        // of the latest frame; empty for other types

    constexpr bool hasPosition() const {
        return latitudeDeg.has_value() && longitudeDeg.has_value();
    }
};

// The "type" string of the MQTT packet for a fix: its subtype if known, else the type name.
constexpr std::string_view telemetryTypeName(const SondeFix &fix) {
    return fix.subtype.empty() ? telemetryName(fix.type) : fix.subtype.view();
}

}  // namespace cuf
