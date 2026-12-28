// SPDX-License-Identifier: GPL-3.0-or-later
// Application state hub: the /api/state document and the sonde, position and spectrum
// documents against docs/API.md; the display view; the sonde table.
#include <cstdio>
#include <initializer_list>
#include <string>

#include "check.hpp"
#include "cuf/config_json.hpp"       // cuf::config::json, the strict parser of the settings
#include "state_hub.hpp"

using namespace cuf;
using namespace cuf::app;
using config::json::Value;

static Value parsed(const std::string &text) {
    std::string error;
    const auto doc = config::json::parse(text, &error);
    if (!doc) {
        std::fprintf(stderr, "not JSON (%s): %s\n", error.c_str(), text.c_str());
        std::exit(1);
    }
    return *doc;
}

// The object has exactly these keys, in this order.
static bool keys(const Value &object, std::initializer_list<const char *> expected) {
    if (object.kind != Value::Kind::Object || object.object.size() != expected.size()) return false;
    std::size_t i = 0;
    for (const char *name : expected) {
        if (object.object[i++].first != name) return false;
    }
    return true;
}

static const Value &at(const Value &object, const char *key) {
    const Value *v = object.find(key);
    if (!v) {
        std::fprintf(stderr, "missing key %s\n", key);
        std::exit(1);
    }
    return *v;
}
static bool isNull(const Value &v) { return v.kind == Value::Kind::Null; }
static bool isText(const Value &v, std::string_view text) { return v.kind == Value::Kind::String && v.string == text; }
static bool isNum(const Value &v, double n) {
    return v.kind == Value::Kind::Number && v.number > n - 1e-6 && v.number < n + 1e-6;
}

static DeviceInfo device() {
    DeviceInfo d;
    d.name = "CUFSonde";
    d.version = "0.2.0-test";
    d.target = "esp32-sx127x-40";
    d.build = "ab12cd34";
    d.trial = true;
    d.radio = "SX127x";
    d.radioOk = true;
    d.board = "TTGO LoRa32 v2.1_1.6";
    d.bootId = "5f3a9c01";
    d.reset = "brownout";
    d.decoders = {SondeType::Rs41, SondeType::Dfm};
    return d;
}

struct Frame {
    Channel config;
    SondeFix fix;
    RxMeta meta;
    FrameReport report(int channel, RxResult result, std::uint32_t timeMs, Tuning tuning = Tuning::None) const {
        return FrameReport{channel, config, result, fix, meta, timeMs, RxMode::Scan, tuning};
    }
};

static Frame rs41(const char *serial, double lat, float alt) {
    Frame f;
    f.config.frequencyHz = 403500000;
    f.config.type = SondeType::Rs41;
    f.config.active = true;
    f.config.launchsite.assign("Jokioinen");
    f.fix.type = SondeType::Rs41;
    f.fix.subtype.assign("RS41-SGP");
    f.fix.id.assign(serial);
    f.fix.serial.assign(serial);
    f.fix.latitudeDeg = lat;
    f.fix.longitudeDeg = 23.8;
    f.fix.altitudeM = alt;
    f.fix.verticalMs = -7.1f;
    f.fix.horizontalMs = 5.2f;
    f.fix.headingDeg = 45.0f;
    f.fix.satellites = 10;
    f.fix.timeUtc = 1798372800;
    f.fix.frame = 5400;
    f.fix.virtualFrame = 5400;
    f.fix.burstTimerS = 30600;
    f.fix.batteryV = 2.7f;
    f.meta.frequencyHz = 403500000;
    f.meta.rssiDbm = -75.0f;
    f.meta.afcHz = 1200;
    return f;
}

int main() {
    StateHub hub;
    hub.setDevice(device());

    // ---- nothing known yet: idle receiver, no position, no network -------------------------
    {
        const Value doc = parsed(hub.stateJson(5231999, 0));
        CHECK(keys(doc, {"seq", "device", "receiver", "position", "battery", "temperature", "network", "prediction", "feeds", "update", "auth", "found", "sondes"}));
        CHECK(keys(at(doc, "device"), {"name", "version", "target", "build", "trial", "radio", "radioOk", "board", "decoders",
                                       "station", "uptime", "bootId", "reset"}));
        CHECK(keys(at(doc, "receiver"), {"mode", "channel", "freq", "type", "lock", "lockSer", "lockLeft", "follow", "scanAltitude", "finding"}));
        const Value &f = at(at(doc, "receiver"), "finding");
        CHECK(keys(f, {"mode", "import", "found", "importResult", "importCount", "importAge"}));
        CHECK(isNum(at(f, "found"), 0) && at(f, "importResult").kind == Value::Kind::Null);
        CHECK(keys(at(doc, "position"), {"source", "lat", "lon", "alt", "sats", "hs", "dir", "hdop", "age", "gps"}));
        CHECK(keys(at(doc, "network"), {"wifi", "mqtt"}));
        CHECK(keys(at(at(doc, "network"), "wifi"), {"mode", "ssid", "ip", "rssi"}));
        CHECK(keys(at(at(doc, "network"), "mqtt"), {"state"}));
        CHECK(keys(at(doc, "auth"), {"tokenRequired"}));
        const Value &feeds = at(doc, "feeds");
        CHECK(keys(feeds, {"app", "chasemapper", "aprs", "sd", "sdFree", "orbits", "orbitSats", "orbitAge"}));
        CHECK(isText(at(feeds, "aprs"), "off"));
        const Value &update = at(doc, "update");
        CHECK(keys(update, {"supported", "channel", "auto", "state", "available", "progress", "error", "checkedAge", "nextCheck", "intervalDays", "noRelease", "pagesPending"}));
        CHECK(!at(update, "supported").boolean && at(update, "auto").boolean);
        CHECK(isNum(at(update, "intervalDays"), 7) && !at(update, "noRelease").boolean && !at(update, "pagesPending").boolean);
        CHECK(isText(at(update, "channel"), "prod") && isText(at(update, "state"), "idle"));
        for (auto key : {"available", "progress", "error", "checkedAge", "nextCheck"}) CHECK(isNull(at(update, key)));
        CHECK(isText(at(feeds, "app"), "off") && isText(at(feeds, "orbits"), "off") && isNull(at(feeds, "sd")) && isNull(at(feeds, "orbitAge")));
        {
            StateHub own;
            own.setDevice(device());
            const OutputStatus on{AppFeed::Connected, ChaseFeed::NoHost, SdFeed::Ok, 3700U};
            const OrbitStatus orbits{OrbitState::Ok, 31, 1000};
            CHECK(own.setFeeds(on, true, orbits) && !own.setFeeds(on, true, orbits));
            const Value state = parsed(own.stateJson(61000, 0));
            const Value &f2 = at(state, "feeds");
            CHECK(isText(at(f2, "app"), "connected") && isText(at(f2, "chasemapper"), "no_address") && isText(at(f2, "sd"), "ok"));
            CHECK(isNum(at(f2, "sdFree"), 3700) && isNum(at(f2, "orbitSats"), 31) && isNum(at(f2, "orbitAge"), 60));
        }

        const Value &dev = at(doc, "device");
        CHECK(isText(at(dev, "name"), "CUFSonde") && isText(at(dev, "radio"), "SX127x") && at(dev, "radioOk").boolean);
        CHECK(isText(at(dev, "build"), "ab12cd34") && at(dev, "trial").boolean);
        hub.endTrial();
        const Value later = parsed(hub.stateJson(5231999, 0));
        CHECK(!at(at(later, "device"), "trial").boolean);
        CHECK(isNum(at(dev, "uptime"), 5231) && isText(at(dev, "bootId"), "5f3a9c01"));
        CHECK(isNull(at(dev, "station")));  // not configured: null, not ""
        CHECK(at(dev, "decoders").array.size() == 2 && isText(at(dev, "decoders").array[0], "RS41"));

        const Value &rx = at(doc, "receiver");
        CHECK(isText(at(rx, "mode"), "idle") && isNull(at(rx, "channel")) && isNull(at(rx, "freq")));
        CHECK(isNull(at(rx, "type")) && isText(at(rx, "lock"), "none") && isNull(at(rx, "lockSer")));

        const Value &pos = at(doc, "position");
        CHECK(isText(at(pos, "source"), "none") && isNull(at(pos, "lat")) && isNull(at(pos, "alt")));
        const Value &wifi = at(at(doc, "network"), "wifi");
        CHECK(isText(at(wifi, "mode"), "off") && isNull(at(wifi, "ssid")) && isNull(at(wifi, "rssi")));
        CHECK(isText(at(at(at(doc, "network"), "mqtt"), "state"), "disabled"));
        CHECK(at(doc, "sondes").kind == Value::Kind::Array && at(doc, "sondes").array.empty());
    }

    // ---- settings ---------------------------------------------------------------------------
    config::Settings settings;
    settings.station = {"oh3xyz-1", 60.49, 23.8, 112.0};
    settings.scan.altitude_m = 1200;
    settings.http.token = "bench-token-0001";
    settings.channels = {{402700000, config::SondeKind::Dfm, true, ""}, {403500000, config::SondeKind::Rs41, true, "Jokioinen"}};
    hub.setConfig(settings);
    {
        const Value doc = parsed(hub.stateJson(1000, 7));
        CHECK(isNum(at(doc, "seq"), 7));
        CHECK(isText(at(at(doc, "device"), "station"), "oh3xyz-1"));
        CHECK(isNum(at(at(doc, "receiver"), "scanAltitude"), 1200));
        CHECK(at(at(doc, "auth"), "tokenRequired").boolean);
        const Value &pos = at(doc, "position");
        CHECK(isText(at(pos, "source"), "fixed") && isNum(at(pos, "lat"), 60.49) && isNum(at(pos, "alt"), 112.0));
        CHECK(isNull(at(pos, "sats")) && isNull(at(pos, "hs")) && isNull(at(pos, "dir")));
        CHECK(hub.stateJson(1000, 7).find("bench-token") == std::string::npos);
        const Value event = parsed(hub.positionJson(1000));
        CHECK(keys(event, {"source", "lat", "lon", "alt", "sats", "hs", "dir", "hdop", "age", "gps"}) && isNum(at(event, "lon"), 23.8));
    }
    {
        StateHub own;
        auto configured = settings;
        configured.update = {config::UpdateChannel::Dev, false, 12};
        own.setConfig(configured);
        constexpr std::string_view aprsStates[] = {"off", "waiting", "connected", "rejected", "failed"};
        for (std::size_t i = 0; i < std::size(aprsStates); ++i) {
            const AprsStatus status{static_cast<AprsStatus::State>(i)};
            CHECK(own.setAprsStatus(status) == (i != 0));
            CHECK(!own.setAprsStatus(status));
            CHECK(isText(at(at(parsed(own.stateJson(0, 0)), "feeds"), "aprs"), aprsStates[i]));
        }
        constexpr std::string_view updateStates[] = {"idle", "checking", "available", "downloading", "installing", "waiting", "failed"};
        for (std::size_t i = 0; i < std::size(updateStates); ++i) {
            const UpdateStatus status{
                .supported = true, .state = static_cast<UpdateStatus::State>(i),
                .noRelease = i == 0, .pagesPending = i >= 3, .available = "0.3",
                .progress = 75, .error = "Sample error", .checkedAge = 60, .nextCheck = 120,
            };
            CHECK(own.setUpdateStatus(status) && !own.setUpdateStatus(status));
            const auto update = at(parsed(own.stateJson(0, 0)), "update");
            CHECK(isText(at(update, "channel"), "dev") && !at(update, "auto").boolean && at(update, "supported").boolean);
            CHECK(isNum(at(update, "intervalDays"), 12));
            CHECK(at(update, "noRelease").boolean == (i == 0) && at(update, "pagesPending").boolean == (i >= 3));
            CHECK(isText(at(update, "state"), updateStates[i]) && isText(at(update, "available"), "0.3"));
            CHECK(isNum(at(update, "progress"), 75) && isText(at(update, "error"), "Sample error"));
            CHECK(isNum(at(update, "checkedAge"), 60) && isNum(at(update, "nextCheck"), 120));
        }
    }

    // App position beats fixed, expires after a minute, and never beats the last GPS fix.
    {
        StateHub own;
        own.setConfig(settings);
        constexpr std::uint64_t received = 0xfffffff0;
        own.setAppPosition({10.5, 20.25, std::nullopt, 1.5F, 30.F}, received);
        CHECK(own.receiverPosition(received + 1000)->latitudeDeg == 10.5);
        CHECK(own.receiverPosition(received + 60'000)->latitudeDeg == *settings.station.lat);
        auto p = at(parsed(own.stateJson(received + 1000, 0)), "position");
        CHECK(isText(at(p, "source"), "app") && isNum(at(p, "lat"), 10.5) && isNum(at(p, "age"), 1));
        CHECK(isNull(at(p, "alt")) && isNum(at(p, "hs"), 1.5) && isNum(at(p, "dir"), 30));
        const auto m = parsed(own.gpsPacket(received + 59'999, 0, ""));
        CHECK(isText(at(m, "source"), "app") && isNum(at(m, "valid"), 1) && isNull(at(m, "sat")));
        CHECK(isText(at(parsed(own.positionJson(received + 60'000)), "source"), "fixed"));
        CHECK(isText(at(parsed(own.positionJson(received + (1ULL << 32))), "source"), "fixed"));
        own.setAppPosition({10.75, 20.5, 12.F, {}, {}}, received + 60'000);
        CHECK(isNum(at(parsed(own.positionJson(received + 61'000)), "lat"), 10.75));
        GnssReading gps;
        gps.state = GnssState::Searching;
        gps.hasPosition = true;
        own.setGps(gps);
        CHECK(isText(at(parsed(own.positionJson(received + 61'000)), "source"), "gnss"));
        CHECK(own.receiverPosition(received + 61'000)->latitudeDeg == gps.latitudeDeg);
    }

    // ---- the receiver's own GPS -----------------------------------------------------------------
    {
        StateHub own;
        own.setDevice(device());
        own.setConfig(settings);
        CHECK(isNull(at(parsed(own.positionJson(0)), "gps")) && isNull(at(parsed(own.positionJson(0)), "age")));
        GnssReading g;
        g.state = GnssState::Searching;
        g.satellites = 2;
        own.setGps(g);
        Value p = parsed(own.positionJson(1000));
        CHECK(isText(at(p, "gps"), "searching") && isText(at(p, "source"), "fixed") && isNum(at(p, "sats"), 2));
        g = {.state = GnssState::Fix, .hasPosition = true, .latitudeDeg = 60.5, .longitudeDeg = 23.75, .altitudeM = 98.5F,
             .fixMs = 2000, .speedMs = 1.25F, .courseDeg = 45.0F, .hdop = 0.9F, .satellites = 9, .utc = {}};
        std::snprintf(g.utc.data(), g.utc.size(), "2026-12-28 10:15:00");
        own.setGps(g);
        p = parsed(own.positionJson(2500));
        CHECK(isText(at(p, "gps"), "fix") && isText(at(p, "source"), "gnss") && isNum(at(p, "lat"), 60.5) && isNum(at(p, "alt"), 98.5));
        CHECK(isNum(at(p, "sats"), 9) && isNum(at(p, "dir"), 45) && isNum(at(p, "age"), 0));
        const Value m = parsed(own.gpsPacket(2500, 1798452900, "rx"));
        CHECK(keys(m, {"valid", "source", "systime", "gpstime", "lat", "lon", "alt", "course", "speed", "sat", "hdop", "age", "user"}));
        CHECK(isNum(at(m, "valid"), 1) && isText(at(m, "gpstime"), "2026-12-28 10:15:00") && isText(at(m, "systime"), "2026-12-28 10:15:00"));
        CHECK(isNum(at(m, "lon"), 23.75) && isNum(at(m, "sat"), 9) && isText(at(m, "user"), "rx"));
        // Lost under the trees: the place where it was, not the one typed in the settings.
        g.state = GnssState::Searching;
        g.speedMs.reset(); g.courseDeg.reset(); g.hdop.reset(); g.utc = {};
        own.setGps(g);
        p = parsed(own.positionJson(62000));
        CHECK(isText(at(p, "source"), "gnss") && isNum(at(p, "lat"), 60.5) && isNum(at(p, "age"), 60) && isNull(at(p, "hs")));
        const Value lost = parsed(own.gpsPacket(62000, 0, ""));
        CHECK(isNum(at(lost, "valid"), 0) && isNull(at(lost, "systime")) && isNull(at(lost, "gpstime")) && isNum(at(lost, "age"), 60));
        // Without a GPS: the typed position, and nothing at all when there is none.
        const Value fixed = parsed(hub.gpsPacket(0, 0, ""));
        CHECK(isNum(at(fixed, "valid"), 0) && isText(at(fixed, "source"), "fixed") && isNum(at(fixed, "lat"), 60.49));
        CHECK(isNull(at(parsed(StateHub().gpsPacket(0, 0, "")), "lat")));
    }

    // ---- network view -------------------------------------------------------------------------
    {
        net::Status st;
        st.link = net::LinkState::AccessPoint;
        st.ap_active = true;
        std::snprintf(st.ssid, sizeof st.ssid, "CUFSonde");
        std::snprintf(st.ip, sizeof st.ip, "192.168.4.1");
        CHECK(hub.setNet(toNetView(st)));
        CHECK(!hub.setNet(toNetView(st)));
        Value wifi = at(at(parsed(hub.stateJson(0, 0)), "network"), "wifi");
        CHECK(isText(at(wifi, "mode"), "ap") && isText(at(wifi, "ip"), "192.168.4.1") && isNull(at(wifi, "rssi")));

        st.link = net::LinkState::Up;
        st.ap_active = false;
        st.rssi = -61;
        st.broker = net::BrokerState::Disconnected;
        std::snprintf(st.ssid, sizeof st.ssid, "bench");
        std::snprintf(st.ip, sizeof st.ip, "192.168.1.40");
        CHECK(hub.setNet(toNetView(st)));
        st.rssi = -63;
        CHECK(!hub.setNet(toNetView(st)));  // small RSSI change is not a state change
        st.rssi = -70;
        CHECK(hub.setNet(toNetView(st)));
        const Value net = at(parsed(hub.stateJson(0, 0)), "network");
        wifi = at(net, "wifi");
        CHECK(isText(at(wifi, "mode"), "sta") && isText(at(wifi, "ssid"), "bench") && isNum(at(wifi, "rssi"), -70));
        CHECK(isText(at(at(net, "mqtt"), "state"), "connecting"));

        st.broker = net::BrokerState::Connected;
        CHECK(toNetView(st).mqtt == MqttView::Connected);
        st.broker = net::BrokerState::AuthRejected;
        CHECK(toNetView(st).mqtt == MqttView::AuthFailed);
        st.broker = net::BrokerState::Disconnected;
        st.link = net::LinkState::Connecting;
        CHECK(toNetView(st).mqtt == MqttView::Unreachable && toNetView(st).joining);
        st.broker = net::BrokerState::Disabled;
        CHECK(toNetView(st).mqtt == MqttView::Disabled);
    }

    // ---- receiver state ---------------------------------------------------------------------
    ReceiverState rx;
    rx.mode = RxMode::Scan;
    rx.channel = 1;
    rx.frequencyHz = 403500000;
    rx.type = SondeType::Rs41;
    hub.onReceiverState(rx);
    {
        const Value r = at(parsed(hub.stateJson(0, 0)), "receiver");
        CHECK(isText(at(r, "mode"), "scan") && isNum(at(r, "channel"), 2) && isNum(at(r, "freq"), 403.5));
        CHECK(isText(at(r, "type"), "RS41") && isText(at(r, "lock"), "none"));
        // The `receiver` event is the same object alone.
        const Value alone = parsed(hub.receiverJson(0));
        CHECK(isText(at(alone, "mode"), "scan") && isNum(at(alone, "channel"), 2) && isNum(at(alone, "freq"), 403.5));
        CHECK(isText(at(alone, "lock"), "none") && isText(at(at(alone, "finding"), "mode"), "list") && isText(at(alone, "follow"), "descending"));
    }

    // ---- a decoded frame --------------------------------------------------------------------
    const Frame a = rs41("X0123456", 60.52, 1640.0f);
    const SondeKey keyA = hub.onFrame(a.report(1, RxResult::Ok, 10000));
    CHECK(keyA.view() == "X0123456" && hub.sondeCount() == 1);
    {
        const Value s = parsed(hub.sondeJson(keyA, 12500));
        CHECK(keys(s, {"ser", "id", "type", "ch", "freq", "age", "time", "frame", "vframe", "res", "rssi", "afc",
                       "lat", "lon", "alt", "posAge", "vs", "hs", "dir", "climb", "sats", "temp", "humidity", "pressure",
                       "batt", "launchsite", "launchKT", "burstKT", "countKT", "crefKT",
                       "humidityTemp", "gnss", "rs41"}));
        CHECK(isText(at(s, "ser"), "X0123456") && isText(at(s, "type"), "RS41-SGP") && isNum(at(s, "ch"), 2));
        CHECK(isNum(at(s, "freq"), 403.5) && isNum(at(s, "age"), 2.5) && isNum(at(s, "posAge"), 2.5));
        CHECK(isNum(at(s, "res"), 0) && isNum(at(s, "rssi"), -75.0) && isNum(at(s, "afc"), 1200));
        CHECK(isNum(at(s, "lat"), 60.52) && isNum(at(s, "alt"), 1640.0) && isNum(at(s, "vs"), -7.1) && isNull(at(s, "climb")));
        CHECK(isNum(at(s, "sats"), 10) && isNum(at(s, "batt"), 2.7) && isText(at(s, "launchsite"), "Jokioinen"));
        // Unknown is null, never 0.
        CHECK(isNull(at(s, "temp")) && isNull(at(s, "humidity")) && isNull(at(s, "pressure")));
        CHECK(isNull(at(s, "launchKT")) && isNum(at(s, "burstKT"), 30600) && isNull(at(s, "countKT")));
    }

    // A later frame without position: res 4, the last position stays and ages.
    {
        Frame later = a;
        later.fix.latitudeDeg.reset();
        later.fix.longitudeDeg.reset();
        later.fix.altitudeM.reset();
        later.fix.frame = 5401;
        CHECK(hub.onFrame(later.report(1, RxResult::NoPosition, 11000)).view() == "X0123456");
        const Value s = parsed(hub.sondeJson(keyA, 12000));
        CHECK(isNum(at(s, "res"), 4) && isNum(at(s, "frame"), 5401));
        CHECK(isNum(at(s, "lat"), 60.52) && isNum(at(s, "alt"), 1640.0));
        CHECK(isNum(at(s, "age"), 1.0) && isNum(at(s, "posAge"), 2.0));
    }

    // A failed window on its channel shows as res on the sonde; on another channel it does not.
    {
        ChannelState window;
        window.config = a.config;
        window.lastResult = RxResult::Timeout;
        window.rssiDbm = -118.5f;
        CHECK(hub.onWindow(0, window, 12000).empty());
        CHECK(hub.onWindow(1, window, 12000).view() == "X0123456");
        const Value s = parsed(hub.sondeJson(keyA, 12000));
        CHECK(isNum(at(s, "res"), 1) && isNum(at(s, "rssi"), -118.5) && isNum(at(s, "age"), 1.0));
        CHECK(hub.onWindow(1, window, 11000 + kSondeSlotMs + 1).empty());  // long gone: no more slots
        window.lastResult = RxResult::Ok;
        CHECK(hub.onWindow(1, window, 12000).empty());  // decoded windows come through onFrame
    }

    // A sonde with neither serial nor id is not listed; one with only an id is keyed by it.
    {
        Frame anon = a;
        anon.fix.serial.clear();
        anon.fix.id.clear();
        CHECK(hub.onFrame(anon.report(0, RxResult::NoPosition, 12000)).empty() && hub.sondeCount() == 1);

        Frame dfm;
        dfm.config.frequencyHz = 402700000;
        dfm.config.type = SondeType::Dfm;
        dfm.fix.type = SondeType::Dfm;
        dfm.fix.id.assign("D21001234");
        dfm.meta.rssiDbm = -104.5f;
        const SondeKey keyB = hub.onFrame(dfm.report(kFreeChannel, RxResult::NoPosition, 13000));
        CHECK(keyB.view() == "D21001234" && hub.sondeCount() == 2);
        const Value s = parsed(hub.sondeJson(keyB, 13000));
        CHECK(isText(at(s, "type"), "DFM") && isNull(at(s, "ch")) && isNull(at(s, "lat")) && isNull(at(s, "posAge")));
        CHECK(isNull(at(s, "time")) && isNull(at(s, "frame")) && isNull(at(s, "afc")) && isNull(at(s, "batt")));
        CHECK(isNull(at(s, "launchsite")) && isNum(at(s, "res"), 4));

        // Newest first in the state document.
        const Value doc = parsed(hub.stateJson(14000, 1));
        CHECK(at(doc, "sondes").array.size() == 2);
        CHECK(isText(at(at(doc, "sondes").array[0], "ser"), "D21001234"));
        CHECK(isText(at(at(doc, "sondes").array[1], "ser"), "X0123456"));
        CHECK(hub.sondeJson(SondeKey{}, 0).empty());
    }

    // RS41 calibration keys appear once known.
    {
        Frame cal = a;
        Rs41Calibration c;
        c.rowMask = 0x3 | (1ULL << 50);
        c.firmware = 20701;
        c.txMHz = 403.5f;
        c.board.assign("RSM425");
        c.cpuTempC = 20;
        c.radioTempC = 22;
        cal.fix.rs41 = c;
        hub.onFrame(cal.report(1, RxResult::Ok, 15000));
        const Value s = parsed(hub.sondeJson(keyA, 15000));
        CHECK(isNum(at(s, "rs41CalibrationRows"), 3) && isNum(at(s, "rs41Firmware"), 20701));
        CHECK(isText(at(s, "rs41Board"), "RSM425") && isNum(at(s, "rs41CpuC"), 20) && isNum(at(s, "rs41RadioC"), 22));
    }

    // What the sonde's own satellite receiver said: in its event always, in the state only for
    // the sonde heard last.
    {
        Frame g = a;
        Rs41Extra x;
        x.has = Rs41Extra::kGpsAccuracy | Rs41Extra::kStatus | Rs41Extra::kMainboardSerial;
        x.gpsPdop = 18; x.gpsSpeedAccuracy = 4; x.txPower = 7; x.referenceTempC = -3;
        x.mainboardSerial.assign("S1234567");
        x.satellites[0] = {5, static_cast<std::uint8_t>(7 << 5 | 24)};
        x.satellites[1] = {31, 0};
        x.satelliteCount = 2;
        g.fix.rs41x = x;
        g.fix.humiditySensorTempC = -5.5f;
        hub.onFrame(g.report(1, RxResult::Ok, 15500));
        const Value s = parsed(hub.sondeJson(keyA, 15500));
        const Value &gnss = at(s, "gnss");
        CHECK(isNum(at(gnss, "pdop"), 1.8) && isNum(at(gnss, "speedAcc"), 0.4) && isText(at(gnss, "levels"), "dbhz"));
        const auto &sats = at(gnss, "satellites").array;
        CHECK(sats.size() == 2 && isNum(at(sats[0], "prn"), 5) && isNum(at(sats[0], "level"), 44) && isNum(at(sats[0], "quality"), 7));
        CHECK(isNull(at(sats[1], "level")) && isNum(at(sats[1], "quality"), 0));
        CHECK(isNum(at(at(s, "rs41"), "txPower"), 7) && isNum(at(at(s, "rs41"), "referenceTemp"), -3));
        CHECK(isText(at(at(s, "rs41"), "mainboard"), "S1234567") && isNum(at(s, "humidityTemp"), -5.5));

        const Value doc = parsed(hub.stateJson(15600, 1));
        // The wind it met, one row for each 500 m, for the latest sonde only.
        CHECK(!at(at(doc, "sondes").array[0], "winds").array.empty());
        CHECK(at(at(doc, "sondes").array[0], "winds").array[0].array.size() == 3);
        CHECK(at(doc, "sondes").array[1].find("winds") == nullptr);
        CHECK(at(doc, "sondes").array[0].find("gnss") != nullptr);
        CHECK(at(doc, "sondes").array[1].find("gnss") == nullptr);

        // The newer frame: a status instead of a level, no accuracy.
        x.has = 0;
        x.satellitesGnss = true;
        x.satellites[0] = {5, 9};
        x.satelliteCount = 1;
        g.fix.rs41x = x;
        hub.onFrame(g.report(1, RxResult::Ok, 15700));
        const Value n = parsed(hub.sondeJson(keyA, 15700));
        CHECK(isNull(at(at(n, "gnss"), "pdop")) && isText(at(at(n, "gnss"), "levels"), "status"));
        CHECK(isNum(at(at(at(n, "gnss"), "satellites").array[0], "level"), 9));

        // The largest one still fits what a stream client may have waiting (16 KB) many times.
        x.satellitesGnss = false;
        x.has = 0x1ff;
        x.satelliteCount = 12;
        for (auto &sat : x.satellites) sat = {200, 0xff};
        x.xdata.assign(std::string(95, 'A'));
        x.pressureSensorSerial.assign("P7654321");
        g.fix.rs41x = x;
        hub.onFrame(g.report(1, RxResult::Ok, 15800));
        CHECK(hub.sondeJson(keyA, 15800).size() < 1700);

        hub.onFrame(a.report(1, RxResult::Ok, 15900));
        CHECK(isNull(at(parsed(hub.sondeJson(keyA, 15900)), "gnss")));
    }

    // A lock by hand says how long it lasts; without an end, null.
    {
        ReceiverState byHand = rx;
        byHand.mode = RxMode::Receive;
        byHand.tuning = Tuning::Manual;
        byHand.releaseMs = 900000;
        hub.onReceiverState(byHand);
        CHECK(isNum(at(parsed(hub.receiverJson(16000)), "lockLeft"), 884));
        CHECK(isNum(at(parsed(hub.receiverJson(899500)), "lockLeft"), 1));
        CHECK(isNum(at(parsed(hub.receiverJson(900300)), "lockLeft"), 0));
        byHand.releaseMs.reset();
        hub.onReceiverState(byHand);
        CHECK(isNull(at(parsed(hub.receiverJson(16000)), "lockLeft")));
        hub.onReceiverState(rx);
    }

    // ---- automatic lock: LOCK on the display, lockSer in the API ----------------------------
    rx.mode = RxMode::Receive;
    rx.tuning = Tuning::AutoLock;
    rx.lockedId.assign("X0123456");
    hub.onReceiverState(rx);
    {
        const Value r = at(parsed(hub.stateJson(16000, 2)), "receiver");
        CHECK(isText(at(r, "mode"), "receive") && isText(at(r, "lock"), "auto") && isText(at(r, "lockSer"), "X0123456"));
        ui::StatusView view;
        hub.fillView(view, 17900);
        CHECK(view.mode == ui::Mode::Receive && view.tuning == ui::Tuning::Lock);
        CHECK(view.frequency_hz == 403500000u && view.sonde_type.view() == "RS41" && view.serial.view() == "X0123456");
        CHECK(view.altitude_m && *view.altitude_m == 1640.0f && view.last_heard_s == 2u);
        CHECK(view.scan_index == 2 && view.scan_count == 2);
        CHECK(!view.no_channels);
        ui::StatusView freshView;
        StateHub().fillView(freshView, 0);
        CHECK(freshView.no_channels);  // nothing configured: the display shows how to add a channel
        {
            // Found channels count as channels; a sweep needs no list at all.
            StateHub other;
            config::Settings empty;
            other.setConfig(empty);
            other.fillView(freshView, 0);
            CHECK(freshView.no_channels);
            other.setChannels(2, {});
            other.fillView(freshView, 0);
            CHECK(!freshView.no_channels);
            empty.scan.mode = config::ScanMode::Sweep;
            other.setConfig(empty);  // back to the stored count (0) until the app says otherwise
            other.fillView(freshView, 0);
            CHECK(!freshView.no_channels);
            empty.scan.mode = config::ScanMode::List;
            empty.scan.import.enabled = true;
            other.setConfig(empty);
            Channel found;
            found.frequencyHz = 404300000;
            found.type = SondeType::M20;
            found.active = true;
            found.launchsite.assign("@V7654321");
            Channel nameless = found;
            nameless.launchsite.assign("@found");
            other.setChannels(1, {found, nameless});
            other.setImport("ok", 4, 60000);
            const Value whole = parsed(other.stateJson(180000, 1));
            const Value fj = at(at(whole, "receiver"), "finding");
            const auto &rows = at(whole, "found").array;
            CHECK(rows.size() == 2 && keys(rows[0], {"freq", "type", "ser"}) && isNum(at(rows[0], "freq"), 404.3));
            CHECK(isText(at(rows[0], "type"), "M20") && isText(at(rows[0], "ser"), "V7654321") && at(rows[1], "ser").kind == Value::Kind::Null);
            CHECK(isNum(at(fj, "found"), 2) && isText(at(fj, "importResult"), "ok") && isNum(at(fj, "importCount"), 4));
            CHECK(isNum(at(fj, "importAge"), 120) && isText(at(fj, "mode"), "list") && at(fj, "import").boolean);
        }
        CHECK(view.version.view() == "0.2.0-test" && view.ssid.view() == "bench");
        CHECK(view.wifi == ui::WifiState::Connected && view.mqtt == ui::MqttState::Connecting);
    }
    rx.tuning = Tuning::Manual;
    rx.lockedId.clear();
    hub.onReceiverState(rx);
    {
        const Value r = at(parsed(hub.stateJson(16000, 2)), "receiver");
        CHECK(isText(at(r, "lock"), "manual") && isNull(at(r, "lockSer")));
        ui::StatusView view;
        hub.fillView(view, 17000);
        CHECK(view.tuning == ui::Tuning::Manual);
    }
    rx.mode = RxMode::Spectrum;
    rx.tuning = Tuning::None;
    hub.onReceiverState(rx);
    {
        const Value r = at(parsed(hub.stateJson(16000, 2)), "receiver");
        CHECK(isText(at(r, "mode"), "spectrum") && isNull(at(r, "channel")) && isNull(at(r, "freq")));
        ui::StatusView view;
        hub.fillView(view, 17000);
        CHECK(view.mode == ui::Mode::Spectrum && !view.frequency_hz && view.serial.empty());
    }

    // ---- the table keeps the 16 most recently heard ----------------------------------------
    {
        StateHub many;
        for (int i = 0; i < 20; ++i) {
            char serial[12];
            std::snprintf(serial, sizeof serial, "S%07d", i);
            many.onFrame(rs41(serial, 60.0, 1000.0f).report(0, RxResult::Ok, 1000u * static_cast<unsigned>(i)));
        }
        CHECK(many.sondeCount() == kMaxSondes);
        const Value doc = parsed(many.stateJson(20000, 0));
        CHECK(at(doc, "sondes").array.size() == 16);
        CHECK(isText(at(at(doc, "sondes").array[0], "ser"), "S0000019"));
        CHECK(isText(at(at(doc, "sondes").array[15], "ser"), "S0000004"));
    }

    // ---- landing prediction --------------------------------------------------------------------
    {
        StateHub air;
        air.setDevice(device());
        config::Settings cfg;
        cfg.prediction = {config::PredictionKind::Tawhiri, "http://192.0.2.10/"};
        air.setConfig(cfg);
        const auto shown = [&](std::uint32_t now) { return at(parsed(air.stateJson(now, 1)), "prediction"); };
        CHECK(keys(shown(1000), {"type", "ser", "error", "age"}) && isText(at(shown(1000), "type"), "tawhiri") && isNull(at(shown(1000), "ser")));
        CHECK(!air.flying(1000).flight);

        Frame r;
        r.config = {403'500'000, SondeType::Rs41, true, {}};
        r.fix.serial.assign("X0123456");
        r.fix.latitudeDeg = 60.5; r.fix.longitudeDeg = 23.8;
        r.fix.altitudeM = 5000.0F; r.fix.verticalMs = -8.0F;
        air.onFrame(r.report(1, RxResult::Ok, 2000));
        const auto now = air.flying(3000);
        CHECK(now.serial == "X0123456" && now.flight && now.flight->falling() && now.flight->fall > 6 && now.flight->fall < 6.5F);
        CHECK(!air.flying(63000).flight);  // silent for more than a minute

        // Going up: the mean of the last minutes, not what one frame says.
        StateHub rise;
        SondeKey key;
        for (std::uint32_t i = 0; i <= 60; ++i) {
            r.fix.altitudeM = 5000.0F + 4.0F * static_cast<float>(i);
            r.fix.verticalMs = i % 2 ? 2.0F : 7.0F;
            key = rise.onFrame(r.report(1, RxResult::Ok, 2000 + i * 1000));
        }
        const auto up = rise.flying(62500);
        CHECK(up.flight && up.flight->rising() && std::abs(up.flight->vertical - 4) < 0.05F);
        StateHub mad;  // GPS trouble from the start: no flight to ask about
        r.fix.verticalMs = 150.0F;
        mad.onFrame(r.report(1, RxResult::Ok, 2000));
        CHECK(!mad.flying(3000).flight);
        CHECK(isNum(at(parsed(rise.sondeJson(key, 62500)), "vs"), 7) && isNum(at(parsed(rise.sondeJson(key, 62500)), "climb"), 4));

        auto answer = std::make_shared<prediction::Status>();
        answer->state = prediction::State::Ok;
        answer->serial = "X0123456";
        answer->askedMs = 3000;
        answer->path = {{60.5, 23.8}, {60.51234, -0.5}};
        answer->seconds = 600;
        air.setPrediction(answer);
        const Value ok = shown(5000);
        CHECK(keys(ok, {"type", "ser", "error", "age", "seconds", "burst", "path"}) && isNum(at(ok, "age"), 2) && isNum(at(ok, "seconds"), 600));
        CHECK(isNum(at(ok, "path").array[1].array[0], 60.51234) && isNum(at(ok, "path").array[1].array[1], -0.5) && isNull(at(ok, "error")));

        auto wind = std::make_shared<prediction::Status>();
        wind->state = prediction::State::Ok;
        wind->winds = {{110, 1.25F, -2}, {5500, 20, 0}};
        wind->ground = 100;
        air.setPrediction(wind);
        CHECK(isNum(at(shown(5000), "winds").array[1].array[0], 5500) && isNum(at(shown(5000), "ground"), 100));

        auto failed = std::make_shared<prediction::Status>();
        failed->state = prediction::State::Failed;
        failed->error = "HTTP 404";
        air.setPrediction(failed);
        CHECK(isText(at(shown(5000), "error"), "HTTP 404") && shown(5000).find("path") == nullptr);
    }

    // KML keeps a bounded trail, escapes decoded text, and omits unavailable heights.
    {
        StateHub hub;
        hub.setAppPosition({4, -5, {}, {}, {}}, 199'000);
        Frame flight = rs41("A<&>", 0, 1000.0F);
        flight.fix.subtype.assign("type&<");
        for (int i = 0; i < 20; ++i) {
            flight.fix.latitudeDeg = i;
            hub.onFrame(flight.report(1, RxResult::Ok, i * 10'000));
        }
        flight.fix.latitudeDeg = 19.5;
        flight.fix.altitudeM.reset();
        hub.onFrame(flight.report(1, RxResult::Ok, 195'000));
        auto unseen = rs41("NOFIX", 0, 0);
        unseen.fix.latitudeDeg.reset();
        hub.onFrame(unseen.report(2, RxResult::Ok, 196'000));
        auto answer = std::make_shared<prediction::Status>();
        answer->serial = "A<&>";
        answer->path = {{19.5, 23.8}, {1, 2}};
        hub.setPrediction(answer);
        std::string xml;
        unsigned chunks = 0;
        CHECK(hub.writeKml(200'000, [&](std::string_view part) {
            CHECK(part.size() <= 768);
            CHECK(hub.receiverPosition(200'000)->latitudeDeg == 4);  // no hub lock in this callback
            xml += part;
            ++chunks;
            return true;
        }));
        CHECK(chunks > 1);
        CHECK(xml.starts_with("<?xml") && xml.ends_with("</Document></kml>\n"));
        CHECK(xml.find("<name>A&lt;&amp;&gt;</name>") != std::string::npos);
        CHECK(xml.find("type&amp;&lt;, position 5 s old") != std::string::npos);
        CHECK(xml.find("23.800000,0.000000 ") == std::string::npos);
        CHECK(xml.find("23.800000,4.000000 ") != std::string::npos);
        CHECK(xml.find("23.800000,19.000000 23.800000,19.500000 ") != std::string::npos);
        CHECK(xml.find("<name>Receiver</name><Point><coordinates>-5.000000,4.000000 ") != std::string::npos);
        CHECK(xml.find("<name>Estimated landing</name><Point><coordinates>2.000000,1.000000 ") != std::string::npos);
        CHECK(xml.find("NOFIX") == std::string::npos);
        CHECK(!hub.writeKml(200'000, [](std::string_view) { return false; }));
    }

    // ---- battery ----------------------------------------------------------------------------
    {
        StateHub hub;
        const auto battery = [&] { return at(parsed(hub.stateJson(1000, 1)), "battery"); };
        const auto warm = [&] { return at(parsed(hub.stateJson(1000, 1)), "temperature"); };
        CHECK(isNull(at(warm(), "cpu")) && isNull(at(warm(), "power")));
        hub.setTemperatures(51.7F, std::nullopt);
        CHECK(isNum(at(warm(), "cpu"), 51.7) && isNull(at(warm(), "power")));
        CHECK(isNull(battery()) && !hub.setBattery({}));  // a board that cannot tell
        BatteryView b;
        b.measured = b.external = true;
        CHECK(hub.setBattery(b) && !hub.setBattery(b));
        CHECK(keys(battery(), {"present", "external", "charging", "percent", "volts", "ma", "minutesLeft"}));
        CHECK(!at(battery(), "present").boolean && isNull(at(battery(), "percent")) && isNull(at(battery(), "volts")));
        b.present = true;
        b.external = false;
        b.percent = 0;
        b.volts = 3.304F;
        b.milliamps = -128;
        b.minutesLeft = 0;
        CHECK(hub.setBattery(b));
        CHECK(isNum(at(battery(), "percent"), 0) && isNum(at(battery(), "volts"), 3.3) && isNum(at(battery(), "ma"), -128));
        CHECK(isNum(at(battery(), "minutesLeft"), 0));
        ui::StatusView view;
        hub.fillView(view, 1000);
        CHECK(view.battery_percent == 0 && view.battery_ma == -128 && view.battery_min_left == 0 && !view.battery_charging);
    }

    // ---- spectrum ---------------------------------------------------------------------------
    {
        Spectrum sp;
        sp.sequence = 1;
        sp.timeMs = 5000;
        sp.startHz = 400000000;
        sp.hopHz = 10000;
        sp.binHz = 50000;
        sp.bins = 5;
        sp.dbm = {-121.5f, -120.0f, -97.5f, -119.0f, -122.0f};
        sp.peakHz = 400120000;
        sp.peakDbm = -95.5f;
        const Value doc = parsed(spectrumJson(sp, 6200));
        CHECK(keys(doc, {"start", "step", "rssi", "noiseFloor", "peak", "age"}));
        CHECK(isNum(at(doc, "start"), 400.02) && isNum(at(doc, "step"), 0.05) && at(doc, "rssi").array.size() == 5);
        CHECK(isNum(at(doc, "rssi").array[2], -97.5) && isNum(at(doc, "noiseFloor"), -120.0));
        CHECK(isNum(at(at(doc, "peak"), "freq"), 400.12) && isNum(at(at(doc, "peak"), "rssi"), -95.5));
        CHECK(isNum(at(doc, "age"), 1.2));
        sp.peakHz = 0;
        CHECK(isNull(at(parsed(spectrumJson(sp, 6200)), "peak")));
    }

    std::printf("CUFSonde application state: %d checks passed\n", g_checks);
}
