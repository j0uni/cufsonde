// SPDX-License-Identifier: GPL-3.0-or-later
#include "state_hub.hpp"

#include <cmath>
#include <cstdio>


namespace cuf::app {

namespace {

using Sink = std::function<bool(std::string_view)>;
constexpr std::string_view kStart =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<kml xmlns=\"http://www.opengis.net/kml/2.2\"><Document>";

class Kml {
public:
    explicit Kml(const Sink &send) : send_(send) { add(kStart); }

    void add(std::string_view text) {
        while (ok_ && !text.empty()) {
            const auto part = text.substr(0, buffer_.size() - used_);
            part.copy(buffer_.data() + used_, part.size());
            used_ += part.size();
            text.remove_prefix(part.size());
            if (used_ == buffer_.size()) flush();
        }
    }

    void text(std::string_view value) {
        for (const unsigned char c : value) {
            switch (c) {
                case '&': add("&amp;"); break;
                case '<': add("&lt;"); break;
                case '>': add("&gt;"); break;
                case '"': add("&quot;"); break;
                case '\'': add("&apos;"); break;
                default:
                    // Decoded radiosonde identifiers and types are ASCII.
                    if (c >= 32 && c < 127) {
                        const char letter = static_cast<char>(c);
                        add({&letter, 1});
                    }
            }
        }
    }

    void coord(double lat, double lon, std::optional<float> alt = {}) {
        std::array<char, 96> line;
        const int n = alt && std::isfinite(*alt)
            ? std::snprintf(line.data(), line.size(), "%.6f,%.6f,%.1f ", lon, lat, static_cast<double>(*alt))
            : std::snprintf(line.data(), line.size(), "%.6f,%.6f ", lon, lat);
        if (n > 0 && static_cast<std::size_t>(n) < line.size()) add({line.data(), static_cast<std::size_t>(n)});
    }

    void point(double lat, double lon, std::optional<float> alt = {}) {
        add("<Point>");
        if (alt && std::isfinite(*alt)) add("<altitudeMode>absolute</altitudeMode>");
        add("<coordinates>");
        coord(lat, lon, alt);
        add("</coordinates></Point>");
    }

    bool ok() const { return ok_; }

    bool finish() {
        add("</Document></kml>\n");
        flush();
        return ok_;
    }

private:
    void flush() {
        if (ok_ && used_) ok_ = send_({buffer_.data(), used_});
        used_ = 0;
    }

    const Sink &send_;
    std::array<char, 768> buffer_;
    std::size_t used_ = 0;
    bool ok_ = true;
};

bool valid(double lat, double lon) { return std::abs(lat) <= 90 && std::abs(lon) <= 180; }

}  // namespace

bool StateHub::writeKml(std::uint64_t nowMs, const Sink &send) const {
    Kml xml(send);
    const auto receiver = receiverPosition(nowMs);
    if (receiver && valid(receiver->latitudeDeg, receiver->longitudeDeg)) {
        xml.add("<Placemark><name>Receiver</name>");
        xml.point(receiver->latitudeDeg, receiver->longitudeDeg, receiver->altitudeM);
        xml.add("</Placemark>");
    }
    std::shared_ptr<const prediction::Status> prediction;
    {
        const std::lock_guard lock(mutex_);
        prediction = prediction_;
    }
    for (std::size_t i = 0; i < kMaxSondes && xml.ok(); ++i) {
        SondeKey serial;
        Text<24> type;
        double lat = 0, lon = 0;
        std::optional<float> height;
        std::uint32_t age = 0;
        std::array<TrailPoint, kTrailPoints> trail;
        std::size_t count = 0, next = 0;
        {
            // Copy one sonde at a time. Formatting and socket writes happen after unlocking.
            const std::lock_guard lock(mutex_);
            if (i >= sondeCount_) break;
            const auto &sonde = sondes_[i];
            if (!sonde.hasPosition || !valid(sonde.latitudeDeg, sonde.longitudeDeg)) continue;
            serial = sonde.key;
            type.assign(telemetryTypeName(sonde.fix));
            lat = sonde.latitudeDeg;
            lon = sonde.longitudeDeg;
            height = sonde.altitudeM;
            const auto elapsed = static_cast<std::uint32_t>(nowMs) - sonde.positionMs;
            // A new frame may have arrived after the HTTP task sampled the clock.
            age = elapsed > UINT32_MAX - 60'000 ? 0 : elapsed / 1000;
            trail = sonde.trail;
            count = sonde.trailCount;
            next = sonde.trailNext;
        }

        xml.add("<Folder><name>");
        xml.text(serial.view());
        xml.add("</name><Placemark><name>");
        xml.text(serial.view());
        xml.add("</name><description>");
        xml.text(type.view());
        std::array<char, 96> description;
        if (height && std::isfinite(*height)) {
            std::snprintf(description.data(), description.size(), ", %.1f m, position %lu s old",
                          static_cast<double>(*height), static_cast<unsigned long>(age));
        } else {
            std::snprintf(description.data(), description.size(), ", position %lu s old", static_cast<unsigned long>(age));
        }
        xml.add(description.data());
        xml.add("</description>");
        xml.point(lat, lon, height);
        xml.add("</Placemark>");

        if (count) {
            const auto &last = trail[(next + kTrailPoints - 1) % kTrailPoints];
            const bool newer = std::lround(lat * 1e6) != last.lat || std::lround(lon * 1e6) != last.lon;
            if (count > 1 || newer) {
                xml.add("<Placemark><name>Trail</name><LineString><tessellate>1</tessellate><coordinates>");
                for (std::size_t j = 0; j < count; ++j) {
                    const auto &p = trail[(next + kTrailPoints - count + j) % kTrailPoints];
                    xml.coord(p.lat / 1e6, p.lon / 1e6);
                }
                if (newer) xml.coord(lat, lon);
                xml.add("</coordinates></LineString></Placemark>");
            }
        }

        if (prediction && prediction->serial == serial.view() && !prediction->path.empty()) {
            const auto &landing = prediction->path.back();
            if (valid(landing.lat, landing.lon)) {
                xml.add("<Placemark><name>Estimated landing</name>");
                xml.point(landing.lat, landing.lon);
                xml.add("</Placemark>");
            }
        }
        xml.add("</Folder>");
    }
    return xml.finish();
}

}  // namespace cuf::app
