// SPDX-License-Identifier: GPL-3.0-or-later
// Application state hub: the one snapshot of "what the receiver knows" that the HTTP API
// (/api/state and the event stream, docs/API.md), the display and the MQTT bridge read.
//
// Fed by the receiver observer (on the receiver task), the network poll and the settings;
// read by the HTTP server task, the UI task and the event task. Every method takes the
// internal mutex for a short copy or a JSON build; none of them waits for anything else.
// Times are the receiver clock: free-running milliseconds (wrap-safe 32-bit differences).
//
// Pure C++, no ESP-IDF includes: host-tested in firmware/test/app_state_test.cpp.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "battery.hpp"
#include "cuf/app_position.hpp"
#include "cuf/aprs_status.hpp"
#include "cuf/config.hpp"
#include "cuf/feeds.hpp"
#include "cuf/net.hpp"
#include "cuf/nmea.hpp"
#include "cuf/orbits.hpp"
#include "cuf/predictor.hpp"
#include "cuf/receiver.hpp"
#include "cuf/sonde.hpp"
#include "cuf/spectrum.hpp"
#include "cuf/ui/status_view.hpp"
#include "cuf/update_status.hpp"

namespace cuf::app {

class JsonOut;

inline constexpr std::size_t kMaxSondes = 16;  // docs/API.md: "at most 16"

// A failed receive window is reported on a sonde's object (its "res") only while the sonde
// was heard on that channel this recently.
inline constexpr std::uint32_t kSondeSlotMs = 60000;

struct DeviceInfo {
    std::string name;      // product name
    std::string version;
    std::string target;    // build target profile
    std::string build;     // 8 hex, tells two builds of one version apart
    bool trial = false;    // updated firmware, not yet confirmed
    std::string radio;     // radio chip of the build
    bool radioOk = false;  // the chip answered at boot
    std::string board;     // display/button profile in use
    std::string bootId;    // 8 hex, new on every boot
    std::string reset;     // why it started: "power_on", "software", "crash", ...
    std::vector<SondeType> decoders;  // channel types this build can decode
};

enum class WifiMode : std::uint8_t { Off, Station, AccessPoint };
enum class MqttView : std::uint8_t { Disabled, Connecting, Connected, AuthFailed, Unreachable };

// The part of cuf::net::Status the API and the display show.
struct NetView {
    WifiMode wifi = WifiMode::Off;
    bool joining = false;  // looking for or joining a saved network
    Text<33> ssid;
    Text<16> ip;
    std::optional<int> rssiDbm;
    MqttView mqtt = MqttView::Disabled;

    friend bool operator==(const NetView &a, const NetView &b) {
        return a.wifi == b.wifi && a.joining == b.joining && a.ssid.view() == b.ssid.view() &&
               a.ip.view() == b.ip.view() && a.rssiDbm == b.rssiDbm && a.mqtt == b.mqtt;
    }
};

NetView toNetView(const net::Status &status);

// Identity of a sonde in the table: its serial, or its id for a type without serial.
using SondeKey = Text<12>;

class StateHub {
public:
    void setDevice(DeviceInfo device);
    // The updated firmware has been confirmed.
    void endTrial();

    // Station name and position, lock rule, whether a write token is set, number of
    // channels. Call at boot and after every accepted settings change.
    void setConfig(const config::Settings &settings);

    // The receiver's channel list: how many stored channels, and the ones the SondeHub import
    // added. Call whenever the list is handed to the receiver, and after setConfig().
    void setChannels(std::size_t stored, std::vector<Channel> found);

    // Outcome of the latest SondeHub import: "ok", "no network", ... (empty: never tried),
    // how many sondes it listed and when (receiver clock).
    void setImport(std::string_view result, std::uint32_t count, std::uint32_t timeMs);

    // ---- receiver side (ReceiverObserver callbacks) ----------------------------------------

    // A decoded frame. Returns the key of its table entry; empty when the frame names no
    // sonde yet (neither serial nor id) and is therefore not listed.
    SondeKey onFrame(const FrameReport &report);

    // A finished receive window. Returns the key of the sonde whose "res" changed because
    // the window on its channel failed (Timeout, Error); empty otherwise.
    SondeKey onWindow(int channel, const ChannelState &state, std::uint32_t nowMs);

    void onReceiverState(const ReceiverState &state);

    // ---- the receiver's own GPS ---------------------------------------------------------------

    void setGps(const GnssReading &reading);
    // The position packet's arrival time on the uptime clock. Ignored after 60 seconds.
    void setAppPosition(const AppPosition &position, std::uint64_t receivedMs);
    std::optional<AppPosition> receiverPosition(std::uint64_t nowMs) const;
    bool writeKml(std::uint64_t nowMs, const std::function<bool(std::string_view)> &send) const;
    // True when it differs from what was set before.
    bool setBattery(const BatteryView &battery);
    // Inside the processor and the power controller; nullopt: not known.
    void setTemperatures(std::optional<float> cpuC, std::optional<float> powerChipC);

    // ---- the outputs besides MQTT, and the orbit data of the RS92 ------------------------------

    // True when something the API shows has changed. `sdSlot`: the board has one.
    bool setFeeds(const OutputStatus &feeds, bool sdSlot, const OrbitStatus &orbits);
    bool setAprsStatus(const AprsStatus &status);
    bool setUpdateStatus(const UpdateStatus &status);

    // ---- landing prediction --------------------------------------------------------------------

    struct Flying {
        std::string serial;
        std::optional<prediction::Flight> flight;  // utc is left to the caller
    };
    // The sonde whose position came last, unless that is over a minute ago.
    Flying flying(std::uint32_t nowMs) const;
    void setPrediction(std::shared_ptr<const prediction::Status> status);

    // ---- network ---------------------------------------------------------------------------

    // True when it differs from the previous view (RSSI changes below 5 dB do not count).
    bool setNet(const NetView &net);

    // ---- documents of docs/API.md ----------------------------------------------------------

    // GET /api/state and the `state` event. Only the sonde heard last carries `gnss` and `rs41`,
    // to bound the size; the `sonde` event always does.
    std::string stateJson(std::uint64_t uptimeMs, std::uint32_t seq) const;
    // The `receiver` event: the "receiver" object of the state alone.
    std::string receiverJson(std::uint32_t nowMs) const;
    // The `sonde` event; empty when the key is not in the table.
    std::string sondeJson(const SondeKey &key, std::uint32_t nowMs) const;
    // The `position` event.
    std::string positionJson(std::uint64_t nowMs) const;
    // The payload of the MQTT topic `gps`: the same position with the keys rdz_ttgo_sonde uses
    // there. `clock`: the time of day, 0 when it is not set.
    std::string gpsPacket(std::uint64_t nowMs, std::time_t clock, std::string_view user) const;

    // ---- other readers ---------------------------------------------------------------------

    void fillView(ui::StatusView &view, std::uint32_t nowMs) const;

    std::size_t sondeCount() const;
    ReceiverState receiverState() const;

private:
    static constexpr std::int8_t kNoWind = -128;
    static constexpr int kWindStepM = 500;
    static constexpr std::size_t kWindLayers = 72;  // to 36 km

    struct TrailPoint {
        std::int32_t lat = 0, lon = 0;  // millionths of a degree
    };
    static constexpr std::size_t kTrailPoints = 16;

    struct Entry {
        SondeKey key;
        SondeFix fix;                 // latest decoded state
        RxMeta meta;
        RxResult result = RxResult::Unknown;
        std::optional<float> rssiDbm; // latest level on its channel
        int channel = kNoChannel;
        std::uint32_t frequencyHz = 0;
        Text<18> launchsite;
        std::uint32_t heardMs = 0;
        // Last valid position and what came with it.
        bool hasPosition = false;
        double latitudeDeg = 0;
        double longitudeDeg = 0;
        std::optional<float> altitudeM;
        std::optional<float> verticalMs;
        std::optional<float> horizontalMs;
        std::optional<float> headingDeg;
        std::uint32_t positionMs = 0;
        std::array<TrailPoint, kTrailPoints> trail{};
        std::uint8_t trailNext = 0, trailCount = 0;
        std::uint32_t trailMs = 0;
        float fallMs = 0;  // coming down: a slow mean of its speed brought to sea level
        prediction::Climb climb;
        // The wind the sonde drifted with, metres per second towards east and north, in steps of
        // kWindStepM: what the pages estimate the landing place from. kNoWind: not been there.
        std::array<std::int8_t, kWindLayers> windEast{}, windNorth{};
    };

    Entry *find(const SondeKey &key);
    const Entry *find(const SondeKey &key) const;
    const Entry *onChannel(int channel, std::uint32_t frequencyHz) const;
    void writeSonde(JsonOut &json, const Entry &entry, std::uint32_t nowMs) const;
    static void writeDetail(JsonOut &json, const SondeFix &fix);
    static void noteWind(Entry &entry);
    static void writeWinds(JsonOut &json, const Entry &entry);
    const AppPosition *freshAppPosition(std::uint64_t nowMs) const;
    void writePosition(JsonOut &json, std::uint64_t nowMs) const;
    void writeReceiver(JsonOut &json, std::uint32_t nowMs) const;
    void writeFeeds(JsonOut &json, std::uint32_t nowMs) const;
    void writeUpdate(JsonOut &json) const;
    void writePrediction(JsonOut &json, std::uint32_t nowMs) const;

    mutable std::mutex mutex_;
    DeviceInfo device_;
    std::string station_;
    std::optional<double> stationLat_, stationLon_, stationAlt_;
    GnssReading gps_;
    std::optional<AppPosition> appPosition_;
    std::uint64_t appPositionMs_ = 0;
    BatteryView battery_;
    std::optional<float> cpuC_, powerChipC_;
    OutputStatus feeds_;
    AprsStatus aprs_;
    UpdateStatus update_;
    config::Update updateConfig_;
    bool sdSlot_ = false;
    OrbitStatus orbits_;
    config::PredictionKind predictionKind_ = config::PredictionKind::Sonde;
    std::shared_ptr<const prediction::Status> prediction_;
    int scanAltitudeM_ = 0;
    bool tokenRequired_ = false;
    std::size_t channelCount_ = 0;
    std::vector<Channel> found_;
    config::ScanMode scanMode_ = config::ScanMode::List;
    config::Follow follow_ = config::Follow::Descending;
    bool importOn_ = false;
    std::string importResult_;
    std::uint32_t importCount_ = 0;
    std::uint32_t importMs_ = 0;
    ReceiverState receiver_;
    std::optional<float> windowRssiDbm_;  // latest window on the current channel
    NetView net_;
    std::array<Entry, kMaxSondes> sondes_{};
    std::size_t sondeCount_ = 0;
};

// GET /api/spectrum and the `spectrum` event. `noiseFloor` is the median of the bins.
std::string spectrumJson(const Spectrum &spectrum, std::uint32_t nowMs);

}  // namespace cuf::app
