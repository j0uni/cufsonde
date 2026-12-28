// SPDX-License-Identifier: GPL-3.0-or-later
// SondeHub import without the network: the stream parser on a recorded answer cut at every
// chunk size and truncated at every length, hostile and odd documents, the type mapping, the
// request URL (position rounding), the nearest-24 selection and the fetch schedule.
#include <cmath>
#include <string>
#include <vector>

#include "check.hpp"
#include "cuf/net_nearby.hpp"
#include "sondehub_sample.hpp"

using namespace cuf::net;
using cuf::SondeType;

namespace {

struct Parsed {
    std::vector<NearbySonde> sondes;
    bool clean = false;
    std::size_t count = 0;
};

// Feeds `doc` in pieces of `chunk` bytes (0: all at once).
Parsed parse(std::string_view doc, std::size_t chunk = 0) {
    Parsed out;
    SondehubParser parser([&out](const NearbySonde &s) { out.sondes.push_back(s); });
    if (chunk == 0) chunk = doc.size() + 1;
    for (std::size_t at = 0; at < doc.size(); at += chunk) parser.feed(doc.substr(at, chunk));
    out.clean = parser.finish();
    out.count = parser.count();
    return out;
}

bool same(const NearbySonde &a, const NearbySonde &b) {
    auto eq = [](double x, double y) { return (std::isnan(x) && std::isnan(y)) || x == y; };
    return a.serial.view() == b.serial.view() && a.frequencyHz == b.frequencyHz && a.type == b.type &&
           eq(a.lat, b.lat) && eq(a.lon, b.lon) && eq(a.altM, b.altM);
}

bool same(const std::vector<NearbySonde> &a, const std::vector<NearbySonde> &b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!same(a[i], b[i])) return false;
    }
    return true;
}

bool near(double a, double b, double tolerance) { return std::fabs(a - b) <= tolerance; }

void test_types() {
    CHECK(sondehub_type("RS41") == SondeType::Rs41);
    CHECK(sondehub_type("RS41-SGP") == SondeType::Rs41);
    CHECK(sondehub_type("RS92") == SondeType::Rs92);
    CHECK(sondehub_type("DFM") == SondeType::Dfm);
    CHECK(sondehub_type("DFM17") == SondeType::Dfm);
    CHECK(sondehub_type("M10") == SondeType::M10);
    CHECK(sondehub_type("M20") == SondeType::M20);
    CHECK(sondehub_type("MRZ") == SondeType::Mp3h);
    for (const char *other : {"", "RS4", "rs41", "RD41", "RD94", "PS-15", "LMS6-403", "LMS6-1680", "iMet-4",
                              "iMet-54", "iMet-5x", "iMS-100", "RS-11G", "MTS01", "WxR-301D", "WxR-301D-5k",
                              "CF-06", "GTH6", "SRS-C50", "MRZ-N1", "Mxx", "M1"}) {
        CHECK(!sondehub_type(other));
    }
}

void test_sample() {
    const std::string_view doc = kSondehubSample;
    const Parsed all = parse(doc);
    CHECK(all.clean);
    CHECK(all.count == 3 && all.sondes.size() == 3);

    // RS41 with both frequencies: the nominal tx_frequency (404.0) wins over 403.999775.
    CHECK(all.sondes[0].serial.view() == "Y4132120");
    CHECK(all.sondes[0].frequencyHz == 404000000);
    CHECK(all.sondes[0].type == SondeType::Rs41);
    CHECK(near(all.sondes[0].lat, 67.8439, 1e-9) && near(all.sondes[0].lon, 28.50853, 1e-9));
    CHECK(near(all.sondes[0].altM, 16587.35, 0.01));
    // RS41 uploaded by rdzTTGOsonde: "frequency" only.
    CHECK(all.sondes[1].serial.view() == "Y3423213");
    CHECK(all.sondes[1].frequencyHz == 403000000);
    CHECK(all.sondes[1].type == SondeType::Rs41);
    CHECK(near(all.sondes[1].altM, 186.59, 0.01));
    // M20, an 11-character serial.
    CHECK(all.sondes[2].serial.view() == "403-2-01523");
    CHECK(all.sondes[2].frequencyHz == 405404625);
    CHECK(all.sondes[2].type == SondeType::M20);
    CHECK(near(all.sondes[2].lat, 63.5591, 1e-9) && near(all.sondes[2].lon, 12.06342, 1e-9));

    // Any chunk size gives the same.
    for (std::size_t chunk = 1; chunk <= doc.size(); ++chunk) {
        const Parsed p = parse(doc, chunk);
        CHECK(p.clean && same(p.sondes, all.sondes));
    }
    // One cut at every position.
    for (std::size_t cut = 0; cut <= doc.size(); ++cut) {
        Parsed p;
        SondehubParser parser([&p](const NearbySonde &s) { p.sondes.push_back(s); });
        parser.feed(doc.substr(0, cut));
        parser.feed(doc.substr(cut));
        CHECK(parser.finish() && same(p.sondes, all.sondes));
    }

    // A truncated body: not clean, and what was complete before the cut stays reported.
    std::size_t last = 0;
    for (std::size_t len = 0; len < doc.size(); ++len) {
        const Parsed p = parse(doc.substr(0, len), 7);
        CHECK(!p.clean);
        CHECK(p.count == p.sondes.size() && p.count >= last && p.count <= 3);
        for (std::size_t i = 0; i < p.sondes.size(); ++i) CHECK(same(p.sondes[i], all.sondes[i]));
        last = p.count;
    }
    CHECK(last == 3);  // everything but the final '}'
}

void test_odd_documents() {
    // Strings with braces, brackets, quotes, commas, colons and escapes; nested objects and
    // arrays, also with the keys this parser looks for; values of the wrong kind.
    const std::string_view doc = R"json(
    {
      "A1": {"comment": "}{ ][ \" , : \\", "type": "RS41", "frequency": 401.5,
             "nested": {"type": "iMet-4", "frequency": 999, "lat": 1, "deep": [{"lon": 2}, [3, {"alt": 4}]]},
             "list": [1, "}", {"tx_frequency": 405.0}], "lat": -33.5, "lon": 151.25, "alt": 1.5e3},
      "A2": {"type": "DFM", "subtype": "DFM17", "frequency": "402.700", "lat": null, "lon": 10, "alt": null},
      "A3": {"type": "iMet-4", "frequency": 403.0, "lat": 1, "lon": 2},
      "A4": {"type": "RS41", "frequency": 1680.0},
      "A5": {"type": "RS41"},
      "A6": {"frequency": 403.0},
      "A7": {"type": "MRZ", "frequency": 399.999, "tx_frequency": 400.0, "alt": "high"},
      "A8": {"type": "M10", "tx_frequency": 406.001, "frequency": 405.0},
      "A9": [{"type": "RS41", "frequency": 403.0}],
      "B1": "RS41 403.0",
      "B2": 403.0,
      "B3": null,
      "bad serial": {"type": "RS41", "frequency": 403.0},
      "x\"y": {"type": "RS41", "frequency": 403.0},
      "<b>": {"type": "RS41", "frequency": 403.0},
      "\u0041BC": {"type": "RS41", "frequency": 403.0},
      "": {"type": "RS41", "frequency": 403.0},
      "LONGSERIAL-123456789": {"type": "RS92", "frequency": 400.0, "lat": 91, "lon": 0},
      "C1": {"type": "RS41", "type": "LMS6-403", "frequency": 403.0},
      "C2": {"type": "LMS6-403", "type": "M10", "frequency": 406.0, "lat": 5, "lon": 181},
      "C3": {"type": "RS41", "frequency": 403.0, "frequency": 404.0,
             "a_key_that_is_much_longer_than_any_this_parser_knows_frequency": 405.0},
      "C4": {"type": "RS41", "frequency": 403.10000000000000000000000000000000000001},
      "C5": {"type" : "M20" , "frequency" : 4.0375e2 , "lat" : 0 , "lon" : 0 , "alt" : -12.5 },
      "C6": {"type": "RS41", "frequency": true},
      "C7": {"type": "RS41", "frequency": {"value": 403.0}},
      "C8": {"type": ["RS41"], "frequency": 403.0},
      "C9": {}
    }
    )json";
    const Parsed whole = parse(doc);
    CHECK(whole.clean);
    for (std::size_t chunk : {1U, 2U, 3U, 5U, 16U, 31U, 32U, 33U, 100U}) {
        const Parsed p = parse(doc, chunk);
        CHECK(p.clean && same(p.sondes, whole.sondes));
    }
    const std::vector<NearbySonde> &s = whole.sondes;
    CHECK(s.size() == 7);

    CHECK(s[0].serial.view() == "A1" && s[0].type == SondeType::Rs41 && s[0].frequencyHz == 401500000);
    CHECK(s[0].lat == -33.5 && s[0].lon == 151.25 && s[0].altM == 1500.0f);
    // A number in a string is read; a null position is "absent", and half a position is none.
    CHECK(s[1].serial.view() == "A2" && s[1].type == SondeType::Dfm && s[1].frequencyHz == 402700000);
    CHECK(std::isnan(s[1].lat) && std::isnan(s[1].lon) && std::isnan(s[1].altM));
    // A3 unsupported type, A4 out of band, A5 no frequency, A6 no type: not reported.
    // The band limits are inclusive; tx_frequency decides when both are there.
    CHECK(s[2].serial.view() == "A7" && s[2].type == SondeType::Mp3h && s[2].frequencyHz == 400000000);
    CHECK(std::isnan(s[2].altM));
    // A8: tx_frequency out of band. A9, B1..B3: the value is not an object. Then the serials
    // with characters that do not belong into a channel name.
    // A serial longer than 11 characters is cut; an impossible position is none.
    CHECK(s[3].serial.view() == "LONGSERIAL-" && s[3].type == SondeType::Rs92 && s[3].frequencyHz == 400000000);
    CHECK(std::isnan(s[3].lat) && std::isnan(s[3].lon));
    // C1: a repeated key, the last one counts (unsupported).
    CHECK(s[4].serial.view() == "C2" && s[4].type == SondeType::M10 && s[4].frequencyHz == 406000000);
    CHECK(std::isnan(s[4].lat) && std::isnan(s[4].lon));
    CHECK(s[5].serial.view() == "C3" && s[5].frequencyHz == 404000000);
    // C4: a number too long to be read is no frequency.
    CHECK(s[6].serial.view() == "C5" && s[6].type == SondeType::M20 && s[6].frequencyHz == 403750000);
    CHECK(s[6].lat == 0 && s[6].lon == 0 && s[6].altM == -12.5f);
    // C6, C7: no number. C8: the type is an array; C9: empty.
}

void test_not_documents() {
    CHECK(parse("{}").clean && parse("{}").count == 0);
    CHECK(parse(" \r\n{ }\n").clean);
    // An error answer of the API gateway is a clean document without sondes.
    const Parsed error = parse(R"({"message":"Too Many Requests"})");
    CHECK(error.clean && error.count == 0);

    for (const char *bad : {"", "   ", "[]", "[{\"A\":{\"type\":\"RS41\",\"frequency\":403}}]", "null", "403.0",
                            "\"text\"", "<html><body>503</body></html>", "}", "{", "{\"A\":{", "{\"A\":{}",
                            "{\"A\":{\"type\":\"RS41\",\"frequency\":403.0}} x", "{}{}", "{\"A\": \"open",
                            "{\"A\": \"esc\\"}) {
        const Parsed p = parse(bad);
        CHECK(!p.clean);
        const Parsed q = parse(bad, 1);
        CHECK(!q.clean && q.count == p.count);
    }
    // Reported before the document went wrong stays reported.
    const Parsed tail = parse("{\"A\":{\"type\":\"RS41\",\"frequency\":403.0}} x");
    CHECK(tail.count == 1 && tail.sondes[0].serial.view() == "A");

    // Deep nesting and long strings need no memory.
    std::string deep = "{\"D\":{\"type\":\"RS41\",\"junk\":";
    deep.append(5000, '[');
    deep.append("\"").append(5000, '{').append("\"");
    deep.append(5000, ']');
    deep.append(",\"frequency\":402.0}}");
    const Parsed d = parse(deep, 13);
    CHECK(d.clean && d.count == 1 && d.sondes[0].frequencyHz == 402000000);

    // Works without a sink.
    SondehubParser counting(nullptr);
    counting.feed(kSondehubSample);
    CHECK(counting.finish() && counting.count() == 3);
}

std::string url(const NearbyImportConfig &config) {
    char text[128];
    const std::size_t n = nearby_url(config, text);
    CHECK(std::string(text).size() == n);
    return std::string(text, n);
}

void test_url() {
    NearbyImportConfig c;
    c.lat = 63.0;
    c.lon = 26.0;
    c.distanceKm = 700;
    c.maxAgeH = 1;
    CHECK(url(c) == "https://api.v2.sondehub.org/sondes?lat=63.00&lon=26.00&distance=700000&last=3600");
    // Rounded to 0.01 degrees: nothing finer leaves the device.
    c = {60.169857, 24.938379, 150, 2, 15};
    CHECK(url(c) == "https://api.v2.sondehub.org/sondes?lat=60.17&lon=24.94&distance=150000&last=7200");
    c = {-33.946118, -70.6506, 150, 2, 15};
    CHECK(url(c) == "https://api.v2.sondehub.org/sondes?lat=-33.95&lon=-70.65&distance=150000&last=7200");
    c = {-0.004, 0.004, 150, 2, 15};
    CHECK(url(c) == "https://api.v2.sondehub.org/sondes?lat=0.00&lon=0.00&distance=150000&last=7200");
    c = {-0.006, -0.056, 150, 2, 15};
    CHECK(url(c) == "https://api.v2.sondehub.org/sondes?lat=-0.01&lon=-0.06&distance=150000&last=7200");
    c = {89.999, -179.999, 150, 2, 15};
    CHECK(url(c) == "https://api.v2.sondehub.org/sondes?lat=90.00&lon=-180.00&distance=150000&last=7200");
    // The limits of the settings.
    c = {1.0, 2.0, 100000, 1000, 15};
    CHECK(url(c) == "https://api.v2.sondehub.org/sondes?lat=1.00&lon=2.00&distance=700000&last=172800");
    c = {1.0, 2.0, 0, -3, 15};
    CHECK(url(c) == "https://api.v2.sondehub.org/sondes?lat=1.00&lon=2.00&distance=1000&last=3600");

    // No position, no request.
    const double nan = std::nan("");
    for (const NearbyImportConfig &bad :
         {NearbyImportConfig{nan, 26.0, 150, 2, 15}, NearbyImportConfig{63.0, nan, 150, 2, 15},
          NearbyImportConfig{90.5, 26.0, 150, 2, 15}, NearbyImportConfig{63.0, -180.5, 150, 2, 15},
          NearbyImportConfig{HUGE_VAL, 0.0, 150, 2, 15}}) {
        CHECK(!nearby_position_valid(bad));
        CHECK(url(bad).empty());
    }
    c = {63.0, 26.0, 150, 2, 15};
    CHECK(nearby_position_valid(c));
    char small[40];
    CHECK(nearby_url(c, small) == 0 && small[0] == '\0');
    CHECK(nearby_url(c, std::span<char>{}) == 0);

    // Same request: only what goes into the URL counts.
    NearbyImportConfig d = c;
    d.intervalMin = 60;
    d.lat = 63.004;
    CHECK(nearby_same_query(c, d));
    d.lat = 63.006;
    CHECK(!nearby_same_query(c, d));
    d = c;
    d.distanceKm = 151;
    CHECK(!nearby_same_query(c, d));
    d = c;
    d.maxAgeH = 3;
    CHECK(!nearby_same_query(c, d));
    d = c;
    d.lon = nan;
    CHECK(!nearby_same_query(c, d));
    NearbyImportConfig e = d;
    e.lat = nan;
    CHECK(nearby_same_query(d, e));  // both without a position
}

NearbySonde sonde(int n, double lat, double lon) {
    NearbySonde s;
    s.serial.assign("S" + std::to_string(n));
    s.frequencyHz = 403000000;
    s.lat = lat;
    s.lon = lon;
    s.altM = 0;
    return s;
}

void test_nearest() {
    const double nan = std::nan("");
    CHECK(near(nearby_distance_km(63, 26, 63, 26), 0, 1e-9));
    CHECK(near(nearby_distance_km(0, 0, 1, 0), 111.19, 0.01));
    CHECK(near(nearby_distance_km(60, 0, 60, 1), 55.6, 0.05));
    CHECK(near(nearby_distance_km(0, 179.5, 0, -179.5), 111.19, 0.01));
    CHECK(near(nearby_distance_km(90, 0, -90, 0), 20015.1, 0.1));

    // Fewer than the limit: all kept, nearest first, those without a position last in the
    // order they came.
    {
        NearestSet set(63.0, 26.0);
        CHECK(set.sorted().empty());
        set.add(sonde(1, nan, nan));
        set.add(sonde(2, 64.0, 26.0));
        set.add(sonde(3, 63.1, 26.0));
        set.add(sonde(4, nan, nan));
        set.add(sonde(5, 63.0, 26.1));
        const auto out = set.sorted();
        CHECK(out.size() == 5 && set.seen() == 5);
        CHECK(out[0].serial.view() == "S5" && out[1].serial.view() == "S3" && out[2].serial.view() == "S2");
        CHECK(out[3].serial.view() == "S1" && out[4].serial.view() == "S4");
    }
    // More than the limit, far ones first: the 24 nearest stay.
    {
        NearestSet set(63.0, 26.0);
        for (int i = 40; i >= 1; --i) {
            set.add(sonde(i, 63.0 + 0.1 * i, 26.0));
            if (i % 10 == 0) set.add(sonde(100 + i, nan, nan));
        }
        const auto out = set.sorted();
        CHECK(set.seen() == 44 && out.size() == kNearbyMax);
        for (std::size_t i = 0; i < out.size(); ++i) CHECK(out[i].serial.view() == "S" + std::to_string(i + 1));
    }
    // Without positions it is first come, first kept; one with a position still gets in.
    {
        NearestSet set(63.0, 26.0);
        for (int i = 1; i <= 30; ++i) set.add(sonde(i, nan, nan));
        auto out = set.sorted();
        CHECK(out.size() == kNearbyMax);
        for (std::size_t i = 0; i < out.size(); ++i) CHECK(out[i].serial.view() == "S" + std::to_string(i + 1));
        set.add(sonde(99, 10.0, 10.0));
        out = set.sorted();
        CHECK(out.size() == kNearbyMax && out[0].serial.view() == "S99");
        CHECK(out[1].serial.view() == "S1" && out[23].serial.view() == "S23");
    }
    // No station position: order of arrival.
    {
        NearestSet set(nan, nan);
        set.add(sonde(1, 10.0, 10.0));
        set.add(sonde(2, 63.0, 26.0));
        const auto out = set.sorted();
        CHECK(out.size() == 2 && out[0].serial.view() == "S1" && out[1].serial.view() == "S2");
    }
}

using Step = ImportSchedule::Step;
constexpr std::uint32_t kMin = 60'000;

void test_schedule() {
    // Started without a network: said once, nothing fetched.
    {
        ImportSchedule s;
        s.configure(15, true, 1000);
        CHECK(s.poll(true, 1000) == Step::NoNetwork);
        CHECK(s.poll(true, 2000) == Step::Idle);
        CHECK(s.poll(true, 500000) == Step::Idle);
        // Uplink at 600 s: first fetch 10 s later.
        s.link(true, 600000);
        CHECK(s.link_up());
        CHECK(s.poll(true, 600000) == Step::Idle);
        CHECK(s.poll(true, 609999) == Step::Idle);
        CHECK(s.poll(true, 610000) == Step::Fetch);
        s.done(true, 612000);
        // Then every interval.
        CHECK(s.poll(true, 613000) == Step::Idle);
        CHECK(s.poll(true, 612000 + 15 * kMin - 1) == Step::Idle);
        CHECK(s.poll(true, 612000 + 15 * kMin) == Step::Fetch);
        // Failures: 1, 2, 4, 8 minutes, then the interval.
        std::uint32_t t = 612000 + 15 * kMin;
        for (std::uint32_t wait : {1U, 2U, 4U, 8U, 15U, 15U}) {
            CHECK(s.retry_ms() == wait * kMin);
            s.done(false, t);
            CHECK(s.poll(true, t + wait * kMin - 1) == Step::Idle);
            t += wait * kMin;
            CHECK(s.poll(true, t) == Step::Fetch);
        }
        s.done(true, t);
        CHECK(s.retry_ms() == kMin);
        CHECK(s.poll(true, t + 15 * kMin - 1) == Step::Idle);

        // The link drops and comes back before the next fetch is due: no extra request.
        s.link(false, t + kMin);
        CHECK(!s.link_up());
        CHECK(s.poll(true, t + kMin) == Step::Idle);
        s.link(true, t + 2 * kMin);
        CHECK(s.poll(true, t + 2 * kMin + 10000) == Step::Idle);
        CHECK(s.poll(true, t + 15 * kMin) == Step::Fetch);
        s.done(true, t + 15 * kMin);
        t += 15 * kMin;
        // Down over the due time: nothing while down, 10 s after it is back.
        s.link(false, t + kMin);
        CHECK(s.poll(true, t + 20 * kMin) == Step::Idle);
        s.link(true, t + 40 * kMin);
        CHECK(s.poll(true, t + 40 * kMin + 9999) == Step::Idle);
        CHECK(s.poll(true, t + 40 * kMin + 10000) == Step::Fetch);
        s.done(true, t + 40 * kMin + 10000);
        // Due less than 10 s after the link is back: still 10 s of settling.
        t += 40 * kMin + 10000;
        s.link(false, t + 14 * kMin);
        s.link(true, t + 15 * kMin - 3000);
        CHECK(s.poll(true, t + 15 * kMin) == Step::Idle);
        CHECK(s.poll(true, t + 15 * kMin + 7000) == Step::Fetch);
    }
    // fetchNow.
    {
        ImportSchedule s;
        s.link(true, 0);
        s.configure(15, true, 0);
        s.request_now();
        CHECK(s.poll(true, 100) == Step::Fetch);
        s.done(true, 200);
        s.request_now();
        CHECK(s.poll(true, 300) == Step::Fetch);
        s.done(false, 400);
        CHECK(s.poll(true, 400 + kMin - 1) == Step::Idle);
        CHECK(s.poll(true, 400 + kMin) == Step::Fetch);
        s.done(true, 400 + kMin);
        // Without a network it is answered once and not kept for later.
        s.link(false, 100000);
        s.request_now();
        CHECK(s.poll(true, 100001) == Step::NoNetwork);
        CHECK(s.poll(true, 100002) == Step::Idle);
        s.link(true, 100003);
        CHECK(s.poll(true, 100004) == Step::Idle);
        CHECK(s.poll(true, 400 + 16 * kMin) == Step::Fetch);
    }
    // No station position: said when a fetch is due, tried again an interval later.
    {
        ImportSchedule s;
        s.configure(5, true, 0);
        s.link(true, 0);
        CHECK(s.poll(false, 9999) == Step::Idle);
        CHECK(s.poll(false, 10000) == Step::NoPosition);
        CHECK(s.poll(false, 10001) == Step::Idle);
        CHECK(s.poll(false, 10000 + 5 * kMin) == Step::NoPosition);
        // A position was set (a new query): 10 s later.
        s.configure(5, true, 400000);
        CHECK(s.poll(true, 409999) == Step::Idle);
        CHECK(s.poll(true, 410000) == Step::Fetch);
    }
    // A new interval with the same query does not fetch at once; a shorter one pulls the
    // next fetch in, a longer one applies after the next fetch.
    {
        ImportSchedule s;
        s.configure(60, true, 0);
        s.link(true, 0);
        CHECK(s.poll(true, 10000) == Step::Fetch);
        s.done(true, 10000);
        s.configure(10, false, 20000);
        CHECK(s.poll(true, 20000 + 10 * kMin - 1) == Step::Idle);
        CHECK(s.poll(true, 20000 + 10 * kMin) == Step::Fetch);
        s.done(true, 20000 + 10 * kMin);
        const std::uint32_t t = 20000 + 10 * kMin;
        s.configure(30, false, t + kMin);
        CHECK(s.poll(true, t + 10 * kMin - 1) == Step::Idle);
        CHECK(s.poll(true, t + 10 * kMin) == Step::Fetch);
        s.done(true, t + 10 * kMin);
        CHECK(s.poll(true, t + 40 * kMin - 1) == Step::Idle);
        CHECK(s.poll(true, t + 40 * kMin) == Step::Fetch);
        // The interval is kept within 5 min .. 24 h; the retry never exceeds it.
        s.configure(1, true, 0);
        s.done(false, 0);
        s.done(false, 0);
        s.done(false, 0);
        s.done(false, 0);
        CHECK(s.retry_ms() == 5 * kMin);
        s.configure(100000, true, 0);
        for (int i = 0; i < 40; ++i) s.done(false, 0);
        CHECK(s.retry_ms() == 1440 * kMin);
    }
    // The millisecond clock wraps after 49.7 days.
    {
        ImportSchedule s;
        const std::uint32_t t = 0xFFFFF000U;  // 4.096 s before the wrap
        s.configure(15, true, t);
        s.link(true, t);
        CHECK(s.poll(true, t + 4000) == Step::Idle);
        CHECK(s.poll(true, t + 9999) == Step::Idle);   // after the wrap
        CHECK(s.poll(true, t + 10000) == Step::Fetch);
        s.done(true, t + 10000);
        CHECK(s.poll(true, t + 10000 + 15 * kMin - 1) == Step::Idle);
        CHECK(s.poll(true, t + 10000 + 15 * kMin) == Step::Fetch);
    }
}

}  // namespace

int main() {
    test_types();
    test_sample();
    test_odd_documents();
    test_not_documents();
    test_url();
    test_nearest();
    test_schedule();
    std::printf("net_nearby_test: %d checks passed\n", g_checks);
    return 0;
}
