// SPDX-License-Identifier: GPL-3.0-or-later
#include "state_hub.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>

#include "convert.hpp"
#include "json_out.hpp"

namespace cuf::app {

namespace {

double seconds(std::uint32_t laterMs, std::uint32_t earlierMs) {
    return static_cast<double>(static_cast<std::uint32_t>(laterMs - earlierMs)) / 1000.0;
}

std::string_view modeName(const ReceiverState &rx) {
    if (rx.mode == RxMode::Spectrum) return "spectrum";
    if (rx.channel == kNoChannel) return "idle";  // nothing to receive: no radio, list or decoder
    return rx.mode == RxMode::Receive ? "receive" : "scan";
}

std::string_view mqttName(MqttView view) {
    switch (view) {
        case MqttView::Disabled: return "disabled";
        case MqttView::Connecting: return "connecting";
        case MqttView::Connected: return "connected";
        case MqttView::AuthFailed: return "auth_failed";
        case MqttView::Unreachable: return "unreachable";
    }
    return "disabled";
}

}  // namespace

NetView toNetView(const net::Status &status) {
    NetView view;
    if (status.link == net::LinkState::Up) view.wifi = WifiMode::Station;
    else if (status.ap_active) view.wifi = WifiMode::AccessPoint;
    view.joining = status.link == net::LinkState::Scanning || status.link == net::LinkState::Connecting;
    view.ssid.assign(status.ssid);
    view.ip.assign(status.ip);
    if (status.link == net::LinkState::Up && status.rssi != 0) view.rssiDbm = status.rssi;
    switch (status.broker) {
        case net::BrokerState::Disabled: view.mqtt = MqttView::Disabled; break;
        case net::BrokerState::Connected: view.mqtt = MqttView::Connected; break;
        case net::BrokerState::AuthRejected: view.mqtt = MqttView::AuthFailed; break;
        case net::BrokerState::Disconnected:
            // Without a network link the broker cannot be reached at all; with one, the
            // client is still trying.
            view.mqtt = status.link == net::LinkState::Up ? MqttView::Connecting : MqttView::Unreachable;
            break;
    }
    return view;
}

void StateHub::setDevice(DeviceInfo device) {
    const std::lock_guard lock(mutex_);
    device_ = std::move(device);
}

void StateHub::endTrial() {
    const std::lock_guard lock(mutex_);
    device_.trial = false;
}

void StateHub::setConfig(const config::Settings &settings) {
    const std::lock_guard lock(mutex_);
    station_ = settings.station.name;
    stationLat_ = settings.station.lat;
    stationLon_ = settings.station.lon;
    stationAlt_ = settings.station.alt_m;
    scanAltitudeM_ = settings.scan.altitude_m;
    tokenRequired_ = !settings.http.token.empty();
    channelCount_ = settings.channels.size();  // until setChannels() says otherwise
    found_.clear();
    scanMode_ = settings.scan.mode;
    follow_ = settings.scan.follow;
    importOn_ = settings.scan.imports();
    predictionKind_ = settings.prediction.kind;
    updateConfig_ = settings.update;
}

void StateHub::setChannels(std::size_t stored, std::vector<Channel> found) {
    const std::lock_guard lock(mutex_);
    channelCount_ = stored + found.size();
    found_ = std::move(found);
}

void StateHub::setImport(std::string_view result, std::uint32_t count, std::uint32_t timeMs) {
    const std::lock_guard lock(mutex_);
    importResult_ = std::string(result);
    importCount_ = count;
    importMs_ = timeMs;
}

StateHub::Entry *StateHub::find(const SondeKey &key) {
    for (std::size_t i = 0; i < sondeCount_; ++i) {
        if (sondes_[i].key.view() == key.view()) return &sondes_[i];
    }
    return nullptr;
}

const StateHub::Entry *StateHub::find(const SondeKey &key) const {
    return const_cast<StateHub *>(this)->find(key);
}

// The sonde most recently heard on this channel and frequency.
const StateHub::Entry *StateHub::onChannel(int channel, std::uint32_t frequencyHz) const {
    const Entry *best = nullptr;
    for (std::size_t i = 0; i < sondeCount_; ++i) {
        const Entry &e = sondes_[i];
        if (e.channel != channel || e.frequencyHz != frequencyHz) continue;
        if (!best || static_cast<std::int32_t>(e.heardMs - best->heardMs) > 0) best = &e;
    }
    return best;
}

SondeKey StateHub::onFrame(const FrameReport &report) {
    SondeKey key;
    key.assign(report.fix.serial.empty() ? report.fix.id.view() : report.fix.serial.view());
    if (key.empty()) return key;

    const std::lock_guard lock(mutex_);
    Entry *entry = find(key);
    if (!entry) {
        if (sondeCount_ < sondes_.size()) {
            entry = &sondes_[sondeCount_++];
        } else {
            // Full: the sonde not heard for the longest time makes room.
            entry = &sondes_[0];
            for (Entry &e : sondes_) {
                if (static_cast<std::uint32_t>(report.timeMs - e.heardMs) >
                    static_cast<std::uint32_t>(report.timeMs - entry->heardMs)) {
                    entry = &e;
                }
            }
        }
        *entry = Entry{};
        entry->windEast.fill(kNoWind);
        entry->key = key;
    }
    entry->fix = report.fix;
    entry->meta = report.meta;
    entry->result = report.result;
    entry->rssiDbm = report.meta.rssiDbm;
    entry->channel = report.channel;
    entry->frequencyHz = report.config.frequencyHz;
    entry->launchsite = report.config.launchsite;
    entry->heardMs = report.timeMs;
    if (report.result == RxResult::Ok && report.fix.hasPosition()) {
        entry->hasPosition = true;
        entry->latitudeDeg = *report.fix.latitudeDeg;
        entry->longitudeDeg = *report.fix.longitudeDeg;
        entry->altitudeM = report.fix.altitudeM;
        entry->verticalMs = report.fix.verticalMs;
        entry->horizontalMs = report.fix.horizontalMs;
        entry->headingDeg = report.fix.headingDeg;
        entry->positionMs = report.timeMs;
        if (std::abs(entry->latitudeDeg) <= 90 && std::abs(entry->longitudeDeg) <= 180 &&
            (!entry->trailCount || report.timeMs - entry->trailMs >= 10'000)) {
            const TrailPoint point{static_cast<std::int32_t>(std::lround(entry->latitudeDeg * 1e6)),
                                   static_cast<std::int32_t>(std::lround(entry->longitudeDeg * 1e6))};
            const auto &last = entry->trail[(entry->trailNext + kTrailPoints - 1) % kTrailPoints];
            if (!entry->trailCount || point.lat != last.lat || point.lon != last.lon) {
                entry->trail[entry->trailNext] = point;
                entry->trailNext = (entry->trailNext + 1) % kTrailPoints;
                if (entry->trailCount < kTrailPoints) ++entry->trailCount;
                entry->trailMs = report.timeMs;
            }
        }
        noteWind(*entry);
        if (entry->altitudeM && entry->verticalMs) entry->climb.add(*entry->altitudeM, *entry->verticalMs, entry->positionMs);
        // Under a parachute the speed swings from frame to frame: a slow mean of it.
        if (entry->altitudeM && entry->verticalMs && *entry->verticalMs < -0.5F) {
            const float v = prediction::seaLevelSpeed(-*entry->verticalMs, *entry->altitudeM);
            if (v <= prediction::kFallMost) entry->fallMs = entry->fallMs > 0 ? entry->fallMs + (v - entry->fallMs) * 0.1F : v;
        } else {
            entry->fallMs = 0;
        }
    }
    return key;
}

SondeKey StateHub::onWindow(int channel, const ChannelState &state, std::uint32_t nowMs) {
    const std::lock_guard lock(mutex_);
    if (channel == receiver_.channel) windowRssiDbm_ = state.rssiDbm;
    if (state.lastResult != RxResult::Timeout && state.lastResult != RxResult::Error) return {};
    const Entry *heard = onChannel(channel, state.config.frequencyHz);
    if (!heard || static_cast<std::uint32_t>(nowMs - heard->heardMs) > kSondeSlotMs) return {};
    Entry *entry = find(heard->key);
    entry->result = state.lastResult;
    entry->rssiDbm = state.rssiDbm;
    return entry->key;
}

void StateHub::onReceiverState(const ReceiverState &state) {
    const std::lock_guard lock(mutex_);
    if (state.channel != receiver_.channel || state.frequencyHz != receiver_.frequencyHz) {
        windowRssiDbm_.reset();
    }
    receiver_ = state;
}

bool StateHub::setNet(const NetView &net) {
    const std::lock_guard lock(mutex_);
    NetView same = net;
    if (net.rssiDbm && net_.rssiDbm && std::abs(*net.rssiDbm - *net_.rssiDbm) < 5) same.rssiDbm = net_.rssiDbm;
    if (same == net_) return false;
    net_ = net;
    return true;
}

bool StateHub::setFeeds(const OutputStatus &feeds, bool sdSlot, const OrbitStatus &orbits) {
    const std::lock_guard lock(mutex_);
    if (feeds == feeds_ && sdSlot == sdSlot_ && orbits == orbits_) return false;
    feeds_ = feeds;
    sdSlot_ = sdSlot;
    orbits_ = orbits;
    return true;
}

bool StateHub::setAprsStatus(const AprsStatus &status) {
    const std::lock_guard lock(mutex_);
    if (status == aprs_) return false;
    aprs_ = status;
    return true;
}

bool StateHub::setUpdateStatus(const UpdateStatus &status) {
    const std::lock_guard lock(mutex_);
    if (status == update_) return false;
    update_ = status;
    return true;
}

void StateHub::writeUpdate(JsonOut &json) const {
    constexpr std::string_view kStates[] = {"idle", "checking", "available", "downloading", "installing", "waiting", "failed"};
    json.boolean("supported", update_.supported);
    json.text("channel", config::to_string(updateConfig_.channel)).boolean("auto", updateConfig_.automatic);
    json.text("state", kStates[static_cast<std::size_t>(update_.state)]);
    json.textOrNull("available", update_.available).integer("progress", update_.progress).textOrNull("error", update_.error);
    json.integer("checkedAge", update_.checkedAge).integer("nextCheck", update_.nextCheck);
    json.integer("intervalDays", updateConfig_.interval_days);
    json.boolean("noRelease", update_.noRelease).boolean("pagesPending", update_.pagesPending);
}

void StateHub::writeFeeds(JsonOut &json, std::uint32_t nowMs) const {
    constexpr std::string_view kApp[] = {"off", "waiting", "connected", "failed"};
    constexpr std::string_view kChase[] = {"off", "on", "no_address"};
    constexpr std::string_view kSd[] = {"off", "no_card", "ok", "failed"};
    constexpr std::string_view kOrbits[] = {"off", "waiting", "ok", "failed"};
    constexpr std::string_view kAprs[] = {"off", "waiting", "connected", "rejected", "failed"};
    json.text("app", kApp[static_cast<std::size_t>(feeds_.app)]);
    json.text("chasemapper", kChase[static_cast<std::size_t>(feeds_.chasemapper)]);
    json.text("aprs", kAprs[static_cast<std::size_t>(aprs_.state)]);
    if (sdSlot_) json.text("sd", kSd[static_cast<std::size_t>(feeds_.sd)]);
    else json.null("sd");
    json.integer("sdFree", feeds_.sdFreeMb);
    json.text("orbits", kOrbits[static_cast<std::size_t>(orbits_.state)]);
    if (orbits_.satellites > 0) {
        json.integer("orbitSats", static_cast<long long>(orbits_.satellites));
        json.number("orbitAge", seconds(nowMs, orbits_.loadedMs), 0);
    } else {
        json.null("orbitSats").null("orbitAge");
    }
}

StateHub::Flying StateHub::flying(std::uint32_t nowMs) const {
    const std::lock_guard lock(mutex_);
    const Entry *latest = nullptr;
    for (std::size_t i = 0; i < sondeCount_; ++i) {
        const Entry &e = sondes_[i];
        if (!e.hasPosition || !e.altitudeM || !e.verticalMs || nowMs - e.positionMs > 60000) continue;
        if (!latest || nowMs - e.positionMs < nowMs - latest->positionMs) latest = &e;
    }
    Flying out;
    if (!latest) return out;
    out.serial = latest->key.view();
    const float climb = latest->climb.speed();
    // GPS trouble: a server would be asked about a flight that is not there.
    if (climb <= 0.5F && *latest->verticalMs > prediction::kClimbMost) return out;
    out.flight = prediction::Flight{latest->latitudeDeg, latest->longitudeDeg, *latest->altitudeM,
                                    climb > 0.5F ? climb : *latest->verticalMs, latest->fallMs, 0};
    return out;
}

void StateHub::setPrediction(std::shared_ptr<const prediction::Status> status) {
    const std::lock_guard lock(mutex_);
    prediction_ = std::move(status);
}

void StateHub::writePrediction(JsonOut &json, std::uint32_t nowMs) const {
    using prediction::State;
    json.text("type", config::to_string(predictionKind_));
    const prediction::Status *p = prediction_ && prediction_->state != State::Idle ? prediction_.get() : nullptr;
    if (!p) {
        json.null("ser").null("error").null("age");
        return;
    }
    json.text("ser", p->serial);
    if (p->error.empty()) json.null("error");
    else json.text("error", p->error);
    json.number("age", seconds(nowMs, p->askedMs), 0);
    std::array<char, 48> row;
    if (!p->path.empty()) {
        json.integer("seconds", p->seconds).boolean("burst", p->rising).beginArray("path");
        for (const auto &at : p->path) {
            std::snprintf(row.data(), row.size(), "[%.5f,%.5f]", at.lat, at.lon);
            json.elementRaw(row.data());
        }
        json.endArray();
    }
    if (!p->winds.empty()) {
        json.number("ground", p->ground, 0).beginArray("winds");
        for (const auto &w : p->winds) {
            std::snprintf(row.data(), row.size(), "[%.0f,%.1f,%.1f]", static_cast<double>(w.height), static_cast<double>(w.east), static_cast<double>(w.north));
            json.elementRaw(row.data());
        }
        json.endArray();
    }
}

void StateHub::setGps(const GnssReading &reading) {
    const std::lock_guard lock(mutex_);
    gps_ = reading;
}

void StateHub::setAppPosition(const AppPosition &position, std::uint64_t receivedMs) {
    const std::lock_guard lock(mutex_);
    appPosition_ = position;
    appPositionMs_ = receivedMs;
}

const AppPosition *StateHub::freshAppPosition(std::uint64_t nowMs) const {
    return !gps_.hasPosition && appPosition_ && nowMs - appPositionMs_ < 60'000 ? &*appPosition_ : nullptr;
}

std::optional<AppPosition> StateHub::receiverPosition(std::uint64_t nowMs) const {
    const std::lock_guard lock(mutex_);
    if (gps_.hasPosition) {
        return AppPosition{gps_.latitudeDeg, gps_.longitudeDeg, gps_.altitudeM, gps_.speedMs, gps_.courseDeg};
    }
    if (const auto *app = freshAppPosition(nowMs)) return *app;
    if (stationLat_ && stationLon_) {
        return AppPosition{*stationLat_, *stationLon_, stationAlt_, {}, {}};
    }
    return {};
}

bool StateHub::setBattery(const BatteryView &battery) {
    const std::lock_guard lock(mutex_);
    if (battery_ == battery) return false;
    battery_ = battery;
    return true;
}

void StateHub::setTemperatures(std::optional<float> cpuC, std::optional<float> powerChipC) {
    const std::lock_guard lock(mutex_);
    cpuC_ = cpuC;
    powerChipC_ = powerChipC;
}

// Once the GPS has given a position, that one is shown, with its age when the fix is lost: a
// receiver that is carried must not jump back to the place typed in the settings.
void StateHub::writePosition(JsonOut &json, std::uint64_t nowMs) const {
    const bool own = gps_.hasPosition;
    const auto *app = freshAppPosition(nowMs);
    const bool fixed = !own && !app && stationLat_ && stationLon_;
    json.text("source", own ? "gnss" : app ? "app" : fixed ? "fixed" : "none");
    if (own) {
        json.number("lat", gps_.latitudeDeg, 6).number("lon", gps_.longitudeDeg, 6).number("alt", gps_.altitudeM, 1);
    } else if (app) {
        json.number("lat", app->latitudeDeg, 6).number("lon", app->longitudeDeg, 6).number("alt", app->altitudeM, 1);
    } else if (fixed) {
        json.number("lat", stationLat_, 6).number("lon", stationLon_, 6).number("alt", stationAlt_, 1);
    } else {
        json.null("lat").null("lon").null("alt");
    }
    json.integer("sats", app ? std::nullopt : gps_.satellites);
    json.number("hs", app ? app->speedMs : gps_.speedMs, 1).number("dir", app ? app->courseDeg : gps_.courseDeg, 0);
    json.number("hdop", app ? std::nullopt : gps_.hdop, 1);
    if (own) json.integer("age", static_cast<long long>(gps_.state == GnssState::Fix ? 0 : (static_cast<std::uint32_t>(nowMs) - gps_.fixMs) / 1000));
    else if (app) json.integer("age", static_cast<long long>((nowMs - appPositionMs_) / 1000));
    else json.null("age");
    switch (gps_.state) {
        case GnssState::Absent: json.null("gps"); break;
        case GnssState::NoData: json.text("gps", "no_data"); break;
        case GnssState::Searching: json.text("gps", "searching"); break;
        case GnssState::Fix: json.text("gps", "fix"); break;
    }
}

void StateHub::writeSonde(JsonOut &json, const Entry &e, std::uint32_t nowMs) const {
    const SondeFix &f = e.fix;
    json.text("ser", e.key.view());
    json.textOrNull("id", f.id.view());
    json.text("type", telemetryTypeName(f));
    if (e.channel >= 0) json.integer("ch", e.channel + 1);
    else json.null("ch");
    json.number("freq", static_cast<double>(e.frequencyHz) / 1e6, 3);
    json.number("age", seconds(nowMs, e.heardMs), 1);
    json.integer("time", f.timeUtc).integer("frame", f.frame).integer("vframe", f.virtualFrame);
    json.integer("res", static_cast<int>(e.result));
    json.number("rssi", e.rssiDbm, 1);
    json.integer("afc", e.meta.afcHz);
    if (e.hasPosition) {
        json.number("lat", e.latitudeDeg, 5).number("lon", e.longitudeDeg, 5);
        json.number("alt", e.altitudeM, 1);
        json.number("posAge", seconds(nowMs, e.positionMs), 1);
        json.number("vs", e.verticalMs, 1).number("hs", e.horizontalMs, 1).number("dir", e.headingDeg, 1);
        if (e.climb.speed() > 0.5F) json.number("climb", e.climb.speed(), 1);
        else json.null("climb");
    } else {
        json.null("lat").null("lon").null("alt").null("posAge").null("vs").null("hs").null("dir").null("climb");
    }
    json.integer("sats", f.satellites);
    json.number("temp", f.temperatureC, 1).number("humidity", f.humidityPct, 1);
    json.number("pressure", f.pressureHpa, 1);
    if (f.batteryV && *f.batteryV > 0) json.number("batt", f.batteryV, 1);
    else json.null("batt");
    json.textOrNull("launchsite", e.launchsite.view());
    json.integer("launchKT", f.launchTimerS).integer("burstKT", f.burstTimerS);
    json.integer("countKT", f.countdownS).integer("crefKT", f.countdownFrame);
    if (f.type == SondeType::Rs41 && f.rs41 && f.rs41->rowMask != 0) {
        const Rs41Calibration &c = *f.rs41;
        json.integer("rs41CalibrationRows", std::popcount(c.rowMask));
        if (c.rowMask & 1ULL) json.number("rs41TxMHz", static_cast<double>(c.txMHz), 5);
        if (c.rowMask & 2ULL) json.integer("rs41Firmware", c.firmware);
        if (!c.board.empty()) json.text("rs41Board", c.board.view());
        if (c.rowMask & (1ULL << 50)) json.integer("rs41CpuC", c.cpuTempC).integer("rs41RadioC", c.radioTempC);
    }
}

// `gnss` and `rs41`: what the latest frame said about the sonde's receiver and electronics.
// null: the frame had nothing of the kind.
void StateHub::writeDetail(JsonOut &json, const SondeFix &f) {
    json.number("humidityTemp", f.humiditySensorTempC, 1);
    if (!f.rs41x) {
        json.null("gnss").null("rs41");
        return;
    }
    const Rs41Extra &x = *f.rs41x;
    const bool accuracy = x.has & Rs41Extra::kGpsAccuracy;
    if (!accuracy && x.satelliteCount == 0) {
        json.null("gnss");
    } else {
        json.beginObject("gnss");
        if (accuracy) json.number("pdop", x.gpsPdop / 10.0, 1).number("speedAcc", x.gpsSpeedAccuracy / 10.0, 1);
        else json.null("pdop").null("speedAcc");
        // The classic frame sends C/N0 (20 dBHz and up, 5 bits) and the u-blox quality of the
        // measurement; the newer one only a 4-bit status.
        json.text("levels", x.satellitesGnss ? "status" : "dbhz");
        json.beginArray("satellites");
        for (std::size_t i = 0; i < x.satelliteCount && i < x.satellites.size(); ++i) {
            const Rs41Extra::Satellite &sat = x.satellites[i];
            JsonOut one(48);
            one.beginObject().integer("prn", static_cast<long long>(sat.prn));
            const int level = sat.quality & 0x1f;
            if (x.satellitesGnss) one.integer("level", static_cast<long long>(sat.quality & 15)).null("quality");
            else {
                if (level == 0) one.null("level");
                else one.integer("level", static_cast<long long>(level + 20));
                one.integer("quality", static_cast<long long>(sat.quality >> 5));
            }
            one.endObject();
            json.elementRaw(one.take());
        }
        json.endArray().endObject();
    }
    json.beginObject("rs41");
    if (x.has & Rs41Extra::kStatus) {
        json.integer("txPower", static_cast<long long>(x.txPower));
        json.integer("referenceTemp", static_cast<long long>(x.referenceTempC));
        json.integer("errorFlags", static_cast<long long>(x.errorFlags));
    }
    if (x.has & Rs41Extra::kRow50) json.integer("launchHeight", static_cast<long long>(x.launchHeightM));
    if (x.has & Rs41Extra::kBurstkill) json.integer("burstKill", static_cast<long long>(x.burstkillStatus));
    if (x.has & Rs41Extra::kMainboardSerial) json.text("mainboard", x.mainboardSerial.view());
    if (x.has & Rs41Extra::kPressureSerial) json.text("pressureSensor", x.pressureSensorSerial.view());
    if (!x.xdata.empty()) json.text("xdata", x.xdata.view());
    json.endObject();
}

// A balloon and a parachute drift with the air, so the movement over ground is the wind.
void StateHub::noteWind(Entry &e) {
    if (!e.altitudeM || !e.horizontalMs || !e.headingDeg || !(*e.altitudeM >= 0) || !(*e.horizontalMs <= 120)) return;
    const auto layer = static_cast<std::size_t>(*e.altitudeM / kWindStepM);
    if (layer >= kWindLayers) return;
    const float angle = *e.headingDeg * std::numbers::pi_v<float> / 180.0F;
    e.windEast[layer] = static_cast<std::int8_t>(std::lround(*e.horizontalMs * std::sin(angle)));
    e.windNorth[layer] = static_cast<std::int8_t>(std::lround(*e.horizontalMs * std::cos(angle)));
}

void StateHub::writeWinds(JsonOut &json, const Entry &e) {
    json.beginArray("winds");
    for (std::size_t i = 0; i < kWindLayers; ++i) {
        if (e.windEast[i] == kNoWind) continue;
        char row[32];
        std::snprintf(row, sizeof row, "[%d,%d,%d]", static_cast<int>(i) * kWindStepM + kWindStepM / 2, e.windEast[i], e.windNorth[i]);
        json.elementRaw(row);
    }
    json.endArray();
}

// Members of the "receiver" object. Caller holds mutex_.
void StateHub::writeReceiver(JsonOut &json, std::uint32_t nowMs) const {
    const ReceiverState &rx = receiver_;
    const bool tuned = rx.mode != RxMode::Spectrum && rx.channel != kNoChannel && rx.frequencyHz != 0;
    json.text("mode", modeName(rx));
    if (tuned && rx.channel >= 0) json.integer("channel", rx.channel + 1);
    else json.null("channel");
    if (tuned) {
        json.number("freq", static_cast<double>(rx.frequencyHz) / 1e6, 3).text("type", apiTypeName(rx.type));
    } else {
        json.null("freq").null("type");
    }
    json.text("lock", rx.tuning == Tuning::AutoLock ? "auto" : rx.tuning == Tuning::Manual ? "manual" : "none");
    if (rx.tuning == Tuning::AutoLock && !rx.lockedId.empty()) {
        // The receiver follows the sonde by its id; the API names sondes by serial.
        std::string_view ser = rx.lockedId.view();
        for (std::size_t i = 0; i < sondeCount_; ++i) {
            if (sondes_[i].fix.id.view() == ser) ser = sondes_[i].key.view();
        }
        json.text("lockSer", ser);
    } else {
        json.null("lockSer");
    }
    if (rx.releaseMs) {
        const auto left = static_cast<std::int32_t>(*rx.releaseMs - nowMs);
        json.integer("lockLeft", static_cast<long long>(left > 0 ? (left + 999) / 1000 : 0));
    } else {
        json.null("lockLeft");
    }
    json.text("follow", config::to_string(follow_)).integer("scanAltitude", scanAltitudeM_);
    json.beginObject("finding");
    json.text("mode", config::to_string(scanMode_)).boolean("import", importOn_);
    json.integer("found", static_cast<long long>(found_.size()));
    json.textOrNull("importResult", importResult_);
    if (importResult_.empty()) json.null("importCount").null("importAge");
    else json.integer("importCount", importCount_).number("importAge", seconds(nowMs, importMs_), 0);
    json.endObject();
}

std::string StateHub::receiverJson(std::uint32_t nowMs) const {
    const std::lock_guard lock(mutex_);
    JsonOut json(384);
    json.beginObject();
    writeReceiver(json, nowMs);
    json.endObject();
    return json.take();
}

std::string StateHub::stateJson(std::uint64_t uptimeMs, std::uint32_t seq) const {
    const auto nowMs = static_cast<std::uint32_t>(uptimeMs);
    const std::lock_guard lock(mutex_);
    JsonOut json(2304 + found_.size() * 80 + sondeCount_ * 480);
    json.beginObject().integer("seq", seq);

    json.beginObject("device");
    json.text("name", device_.name).text("version", device_.version).text("target", device_.target);
    json.text("build", device_.build).boolean("trial", device_.trial);
    json.text("radio", device_.radio).boolean("radioOk", device_.radioOk);
    json.textOrNull("board", device_.board);
    json.beginArray("decoders");
    for (const SondeType type : device_.decoders) json.elementText(apiTypeName(type));
    json.endArray();
    json.textOrNull("station", station_);
    json.integer("uptime", static_cast<long long>(uptimeMs / 1000));
    json.text("bootId", device_.bootId).textOrNull("reset", device_.reset);
    json.endObject();

    json.beginObject("receiver");
    writeReceiver(json, nowMs);
    json.endObject();

    json.beginObject("position");
    writePosition(json, uptimeMs);
    json.endObject();

    if (battery_.measured) {
        json.beginObject("battery").boolean("present", battery_.present).boolean("external", battery_.external);
        json.boolean("charging", battery_.charging).integer("percent", battery_.percent);
        json.number("volts", battery_.volts, 2).integer("ma", battery_.milliamps);
        json.integer("minutesLeft", battery_.minutesLeft).endObject();
    } else {
        json.null("battery");
    }

    json.beginObject("temperature").number("cpu", cpuC_, 1).number("power", powerChipC_, 1).endObject();

    json.beginObject("network").beginObject("wifi");
    json.text("mode", net_.wifi == WifiMode::Station ? "sta" : net_.wifi == WifiMode::AccessPoint ? "ap" : "off");
    json.textOrNull("ssid", net_.ssid.view()).textOrNull("ip", net_.ip.view()).integer("rssi", net_.rssiDbm);
    json.endObject();
    json.beginObject("mqtt").text("state", mqttName(net_.mqtt)).endObject();
    json.endObject();

    json.beginObject("prediction");
    writePrediction(json, nowMs);
    json.endObject();
    json.beginObject("feeds");
    writeFeeds(json, nowMs);
    json.endObject();
    json.beginObject("update");
    writeUpdate(json);
    json.endObject();

    json.beginObject("auth").boolean("tokenRequired", tokenRequired_).endObject();

    json.beginArray("found");
    for (const Channel &ch : found_) {
        JsonOut one(80);
        one.beginObject();
        one.number("freq", static_cast<double>(ch.frequencyHz) / 1e6, 3).text("type", apiTypeName(ch.type));
        std::string_view ser = ch.launchsite.view();  // "@" + serial, see ChannelBook
        ser.remove_prefix(ser.empty() ? 0 : 1);
        one.textOrNull("ser", ser == "found" ? std::string_view() : ser);
        one.endObject();
        json.elementRaw(one.take());
    }
    json.endArray();

    // Newest first.
    std::array<const Entry *, kMaxSondes> order{};
    for (std::size_t i = 0; i < sondeCount_; ++i) order[i] = &sondes_[i];
    std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(sondeCount_),
              [nowMs](const Entry *a, const Entry *b) {
                  return static_cast<std::uint32_t>(nowMs - a->heardMs) < static_cast<std::uint32_t>(nowMs - b->heardMs);
              });
    json.beginArray("sondes");
    for (std::size_t i = 0; i < sondeCount_; ++i) {
        JsonOut one(480);
        one.beginObject();
        writeSonde(one, *order[i], nowMs);
        if (i == 0) {
            writeDetail(one, order[i]->fix);
            writeWinds(one, *order[i]);
        }
        one.endObject();
        json.elementRaw(one.take());
    }
    json.endArray();

    json.endObject();
    return json.take();
}

std::string StateHub::sondeJson(const SondeKey &key, std::uint32_t nowMs) const {
    const std::lock_guard lock(mutex_);
    const Entry *entry = find(key);
    if (!entry) return {};
    JsonOut json(1280);
    json.beginObject();
    writeSonde(json, *entry, nowMs);
    writeDetail(json, entry->fix);
    json.endObject();
    return json.take();
}

std::string StateHub::positionJson(std::uint64_t nowMs) const {
    const std::lock_guard lock(mutex_);
    JsonOut json(224);
    json.beginObject();
    writePosition(json, nowMs);
    json.endObject();
    return json.take();
}

std::string StateHub::gpsPacket(std::uint64_t nowMs, std::time_t clock, std::string_view user) const {
    char text[24] = "";
    std::tm utc{};
    if (clock > 1600000000 && gmtime_r(&clock, &utc) != nullptr) std::strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", &utc);
    const std::lock_guard lock(mutex_);
    const bool own = gps_.hasPosition;
    const auto *app = freshAppPosition(nowMs);
    const bool fixed = !own && !app && stationLat_ && stationLon_;
    JsonOut json(288);
    json.beginObject();
    json.integer("valid", app || gps_.state == GnssState::Fix ? 1LL : 0LL);
    json.text("source", own ? "gnss" : app ? "app" : fixed ? "fixed" : "none");
    json.textOrNull("systime", text).textOrNull("gpstime", app ? "" : gps_.utc.data());
    if (own) json.number("lat", gps_.latitudeDeg, 6).number("lon", gps_.longitudeDeg, 6).number("alt", gps_.altitudeM, 0);
    else if (app) json.number("lat", app->latitudeDeg, 6).number("lon", app->longitudeDeg, 6).number("alt", app->altitudeM, 0);
    else if (fixed) json.number("lat", stationLat_, 6).number("lon", stationLon_, 6).number("alt", stationAlt_, 0);
    else json.null("lat").null("lon").null("alt");
    json.number("course", app ? app->courseDeg : gps_.courseDeg, 0).number("speed", app ? app->speedMs : gps_.speedMs, 1);
    json.integer("sat", app ? std::nullopt : gps_.satellites).number("hdop", app ? std::nullopt : gps_.hdop, 1);
    if (own) json.integer("age", static_cast<long long>(gps_.state == GnssState::Fix ? 0 : (static_cast<std::uint32_t>(nowMs) - gps_.fixMs) / 1000));
    else if (app) json.integer("age", static_cast<long long>((nowMs - appPositionMs_) / 1000));
    else json.null("age");
    json.text("user", user);
    json.endObject();
    return json.take();
}

void StateHub::fillView(ui::StatusView &view, std::uint32_t nowMs) const {
    const std::lock_guard lock(mutex_);
    const ReceiverState &rx = receiver_;
    view.mode = rx.mode == RxMode::Spectrum ? ui::Mode::Spectrum
                : rx.mode == RxMode::Receive ? ui::Mode::Receive
                                             : ui::Mode::Scan;
    view.tuning = rx.tuning == Tuning::AutoLock ? ui::Tuning::Lock
                  : rx.tuning == Tuning::Manual ? ui::Tuning::Manual
                                                : ui::Tuning::None;
    view.no_channels = channelCount_ == 0 && scanMode_ == config::ScanMode::List;
    const bool tuned = rx.mode != RxMode::Spectrum && rx.channel != kNoChannel && rx.frequencyHz != 0;
    if (tuned) {
        view.frequency_hz = rx.frequencyHz;
        view.sonde_type.assign(displayName(rx.type));
        view.rssi_dbm = windowRssiDbm_;
        if (rx.channel >= 0 && channelCount_ > 0) {
            view.scan_index = static_cast<std::uint16_t>(rx.channel + 1);
            view.scan_count = static_cast<std::uint16_t>(channelCount_);
        }
        if (const Entry *e = onChannel(rx.channel, rx.frequencyHz)) {
            view.sonde_type.assign(displayName(e->fix.type));
            view.serial.assign(e->key.view());
            if (e->hasPosition) {
                view.latitude_deg = e->latitudeDeg;
                view.longitude_deg = e->longitudeDeg;
                view.altitude_m = e->altitudeM;
                view.vertical_ms = e->verticalMs;
                view.horizontal_ms = e->horizontalMs;
            }
            view.last_heard_s = static_cast<std::uint32_t>(nowMs - e->heardMs) / 1000U;
        }
    }
    view.wifi = net_.wifi == WifiMode::Station       ? ui::WifiState::Connected
                : net_.joining                       ? ui::WifiState::Connecting
                : net_.wifi == WifiMode::AccessPoint ? ui::WifiState::AccessPoint
                                                     : ui::WifiState::Off;
    view.mqtt = net_.mqtt == MqttView::Connected  ? ui::MqttState::Connected
                : net_.mqtt == MqttView::Disabled ? ui::MqttState::Off
                                                  : ui::MqttState::Connecting;
    view.ssid.assign(net_.ssid.view());
    view.ip.assign(net_.ip.view());
    view.version.assign(device_.version);
    view.battery_v = battery_.volts;
    view.battery_percent = battery_.percent;
    view.battery_ma = battery_.milliamps;
    view.battery_min_left = battery_.minutesLeft;
    view.battery_charging = battery_.charging;
}

std::size_t StateHub::sondeCount() const {
    const std::lock_guard lock(mutex_);
    return sondeCount_;
}

ReceiverState StateHub::receiverState() const {
    const std::lock_guard lock(mutex_);
    return receiver_;
}

std::string spectrumJson(const Spectrum &spectrum, std::uint32_t nowMs) {
    const std::size_t bins = std::min<std::size_t>(spectrum.bins, spectrum.dbm.size());
    JsonOut json(160 + bins * 7);
    json.beginObject();
    json.number("start", static_cast<double>(spectrum.binCentreHz(0)) / 1e6, 4);
    json.number("step", static_cast<double>(spectrum.binHz) / 1e6, 4);
    json.beginArray("rssi");
    for (std::size_t i = 0; i < bins; ++i) json.element(static_cast<double>(spectrum.dbm[i]), 1);
    json.endArray();
    if (bins > 0) {
        std::vector<float> sorted(spectrum.dbm.begin(), spectrum.dbm.begin() + static_cast<std::ptrdiff_t>(bins));
        std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(bins / 2), sorted.end());
        json.number("noiseFloor", static_cast<double>(sorted[bins / 2]), 1);
    } else {
        json.null("noiseFloor");
    }
    if (spectrum.peakHz != 0) {
        json.beginObject("peak");
        json.number("freq", static_cast<double>(spectrum.peakHz) / 1e6, 3);
        json.number("rssi", static_cast<double>(spectrum.peakDbm), 1);
        json.endObject();
    } else {
        json.null("peak");
    }
    json.number("age", seconds(nowMs, spectrum.timeMs), 1);
    json.endObject();
    return json.take();
}

}  // namespace cuf::app
