// SPDX-License-Identifier: GPL-3.0-or-later
#include "aprs_fixture.hpp"
#include "aprs_old_glue.hpp"
#include "cuf/aprs_packet.hpp"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>

using namespace cuf;
using namespace cuf::aprs;

namespace {

constexpr auto kCall = "N0TEST-11";

void compare(const SondeFix &fix, const char *objectCall = "") {
    std::array<char, kPacketSize> bytes;
    const auto length = encodePacket(bytes, fix, kAprsMeta, RxResult::Ok, kCall, objectCall);
    const std::string_view newPacket(bytes.data(), length);
    const auto reference = oldAprsPacket(fix, kAprsMeta, kCall, objectCall);
    if (newPacket != reference) {
        std::fprintf(stderr, "new: %.*s\nrdz: %.*s\n", static_cast<int>(newPacket.size()), newPacket.data(),
                     static_cast<int>(reference.size()), reference.data());
    }
    assert(newPacket == reference);
}

void packet() {
    auto fix = aprsFixture();
    compare(fix);
    fix.subtype.assign("RS41-SGP");
    compare(fix, "n0obj");
    ++*fix.virtualFrame;  // countdown's reference is now 51 frames old
    compare(fix);
    fix.virtualFrame = 159;  // unsigned age after an out-of-order frame
    compare(fix);
    fix.id.assign("DFM9TEST9");
    fix.serial.assign("DFMTEST1234");
    fix.subtype.assign("DFM09");
    fix.pressureHpa.reset();
    fix.temperatureC.reset();
    fix.humidityPct.reset();
    fix.horizontalMs = 0.5f;
    fix.altitudeM = 0.5f;
    fix.timeUtc.reset();
    fix.latitudeDeg = 0;
    fix.longitudeDeg = -0.0;
    for (const auto type : {SondeType::Dfm, SondeType::Rs92, SondeType::M10M20, SondeType::M10,
                            SondeType::M20, SondeType::Mp3h}) {
        fix.type = type;
        compare(fix);
    }
    fix.latitudeDeg = 90;
    fix.longitudeDeg = -180;
    compare(fix);
    fix = aprsFixture();
    fix.latitudeDeg = std::nextafter(12.0f, 0.0f);
    fix.longitudeDeg = std::nextafter(-170.0f, 0.0f);
    compare(fix);
    std::mt19937 rng(14041);
    std::uniform_real_distribution<double> lat(-90, 90), lon(-180, 180);
    for (unsigned i = 0; i < 10'000; ++i) {
        fix.latitudeDeg = lat(rng);
        fix.longitudeDeg = lon(rng);
        fix.timeUtc = rng();
        compare(fix);
    }
}

void ineligible() {
    std::array<char, kPacketSize> bytes;
    auto fix = aprsFixture();
    for (const auto result : {RxResult::Error, RxResult::NoPosition, RxResult::Timeout, RxResult::Unknown}) {
        assert(!encodePacket(bytes, fix, kAprsMeta, result, kCall));
    }
    assert(!encodePacket(std::span(bytes).first(50), fix, kAprsMeta, RxResult::Ok, kCall));
    assert(!encodePacket({}, fix, kAprsMeta, RxResult::Ok, kCall));
    assert(!encodePacket(bytes, fix, kAprsMeta, RxResult::Ok, "T\nEST"));
    fix.serial.clear();
    assert(!encodePacket(bytes, fix, kAprsMeta, RxResult::Ok, kCall));
    fix = aprsFixture();
    fix.latitudeDeg.reset();
    assert(!encodePacket(bytes, fix, kAprsMeta, RxResult::Ok, kCall));
    fix.latitudeDeg = std::numeric_limits<double>::quiet_NaN();
    assert(!encodePacket(bytes, fix, kAprsMeta, RxResult::Ok, kCall));
    fix.latitudeDeg = 90.01;
    assert(!encodePacket(bytes, fix, kAprsMeta, RxResult::Ok, kCall));
    fix = aprsFixture();
    fix.id.assign("X\nLOGIN");
    assert(!encodePacket(bytes, fix, kAprsMeta, RxResult::Ok, kCall));
}

void rate() {
    ReportRate rate;
    assert(!rate.due("", 0));
    assert(rate.due("TEST1", 0));
    rate.sent("TEST1", 0);
    assert(!rate.due("TEST1", kReportIntervalMs - 1));
    assert(rate.due("TEST1", kReportIntervalMs));
    assert(rate.due("TEST2", 100));
    rate.sent("TEST2", 100);
    const std::string_view more[] = {"S02", "S03", "S04", "S05", "S06", "S07", "S08", "S09",
                                     "S10", "S11", "S12", "S13", "S14", "S15"};
    for (auto serial : more) {
        assert(rate.due(serial, 100));
        rate.sent(serial, 100);
    }
    assert(!rate.due("NEW", kReportIntervalMs - 1));
    assert(rate.due("NEW", kReportIntervalMs));
    rate.sent("NEW", kReportIntervalMs);
    assert(!rate.due("TEST2", kReportIntervalMs));
}

}  // namespace

int main() {
    packet();
    ineligible();
    rate();
    std::puts("APRS packet matches rdz and report rate is per serial");
}
