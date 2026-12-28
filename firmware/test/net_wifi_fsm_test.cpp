// SPDX-License-Identifier: GPL-3.0-or-later
// Wi-Fi state machine: join, AP fallback, retries, bad password, broker-aware failover.
#include <initializer_list>
#include <vector>

#include "check.hpp"
#include "wifi_fsm.hpp"

using namespace cuf::net;
using Kind = WifiAction::Kind;
using Phase = WifiFsm::Phase;

static bool is(const WifiActions& got, std::initializer_list<Kind> want) {
    if (got.size() != want.size()) return false;
    std::size_t i = 0;
    for (const Kind k : want)
        if (got[i++].kind != k) return false;
    return true;
}

static std::vector<ScanHit> air(std::initializer_list<std::pair<const char*, int>> nets) {
    std::vector<ScanHit> hits;
    std::uint8_t n = 0;
    for (const auto& [ssid, rssi] : nets) {
        ++n;
        hits.push_back({ssid, static_cast<std::int8_t>(rssi), static_cast<std::uint8_t>(n), {{0xAA, 0, 0, 0, 0, n}}});
    }
    return hits;
}

// Brings a fresh machine to Up on the strongest of `nets`.
static void join(WifiFsm& f, std::initializer_list<std::pair<const char*, int>> nets, std::uint32_t now) {
    CHECK(is(f.start(now), {Kind::StartScan}));
    CHECK(is(f.on_scan_done(air(nets), now), {Kind::Connect}));
    f.on_got_ip(now);
    CHECK(f.phase() == Phase::Up);
}

int main() {
    {   // No saved network: the AP is the only way in, and it never scans.
        WifiFsm f({});
        CHECK(is(f.start(0), {Kind::StartAp}));
        CHECK(f.phase() == Phase::ApWait && f.ap_active());
        for (std::uint32_t t = 0; t < 120000; t += 1000) CHECK(f.tick(t).empty());
        CHECK(f.on_broker(true, false, 200000).empty());
    }
    {   // Strongest saved network wins; unknown networks are ignored; no AP is started.
        WifiFsm f({"A", "B"});
        CHECK(is(f.start(0), {Kind::StartScan}));
        CHECK(f.phase() == Phase::Scanning && !f.ap_active());
        const WifiActions a = f.on_scan_done(air({{"Other", -30}, {"A", -70}, {"B", -55}}), 100);
        CHECK(is(a, {Kind::Connect}) && a[0].network == 1 && a[0].channel == 3 && a[0].bssid[5] == 3);
        CHECK(f.phase() == Phase::Connecting && f.network() == 1);
        CHECK(f.on_got_ip(900).empty());
        CHECK(f.phase() == Phase::Up && f.network() == 1 && f.auth_failed_network() == -1);
        CHECK(f.on_scan_done(air({{"A", -10}}), 1000).empty());  // stray scan result changes nothing
    }
    {   // Nothing visible: fallback AP, which stays while a client uses it; retries when idle.
        WifiFsm f({"A"});
        f.start(0);
        CHECK(is(f.on_scan_done(air({{"Other", -40}}), 2000), {Kind::StartAp}));
        CHECK(f.phase() == Phase::ApWait && f.ap_active());
        CHECK(f.tick(16999).empty());
        f.on_ap_clients(1);
        for (std::uint32_t t = 17000; t < 300000; t += 1000) CHECK(f.tick(t).empty());
        CHECK(f.ap_clients() == 1 && f.ap_active());
        f.on_ap_clients(0);
        CHECK(is(f.tick(300000), {Kind::StartScan}));
        CHECK(f.ap_active());                                         // AP is not dropped for a scan
        CHECK(f.on_scan_done({}, 302000).empty());                    // still nothing: AP stays, no second StartAp
        CHECK(f.phase() == Phase::ApWait);
        CHECK(is(f.tick(317000), {Kind::StartScan}));
        CHECK(is(f.on_scan_done(air({{"A", -60}}), 319000), {Kind::Connect}));
        CHECK(f.ap_active());                                         // reachable until the join has succeeded
        CHECK(is(f.on_got_ip(321000), {Kind::StopAp}));
        CHECK(f.phase() == Phase::Up && !f.ap_active() && f.ap_clients() == 0);
    }
    {   // Scan that never reports back ends in the AP too.
        WifiFsm f({"A"});
        f.start(0);
        CHECK(f.tick(11999).empty());
        CHECK(is(f.tick(12000), {Kind::StartAp}));
    }
    {   // Wrong password: retried once, then flagged as an authentication problem and
        // put on cooldown; an unreachable network is not flagged.
        WifiFsm f({"A", "B"});
        f.start(0);
        f.on_scan_done(air({{"A", -50}, {"B", -80}}), 0);
        CHECK(f.network() == 0);
        CHECK(f.on_disconnected(DropReason::AuthFailed, 3000).empty());
        CHECK(f.phase() == Phase::Backoff && f.auth_failed_network() == -1);
        CHECK(f.tick(4999).empty());
        CHECK(is(f.tick(5000), {Kind::Connect}));
        f.on_disconnected(DropReason::AuthFailed, 8000);
        CHECK(is(f.tick(10000), {Kind::StartScan}));
        CHECK(f.auth_failed_network() == 0);
        // A is still the strongest but is on cooldown: B is joined.
        const WifiActions a = f.on_scan_done(air({{"A", -50}, {"B", -80}}), 11000);
        CHECK(is(a, {Kind::Connect}) && a[0].network == 1);
        f.on_disconnected(DropReason::NotFound, 12000);
        f.tick(14000);
        f.on_disconnected(DropReason::Other, 15000);
        CHECK(is(f.tick(17000), {Kind::StartScan}));
        CHECK(f.auth_failed_network() == 0);                          // B was unreachable, not refused
        CHECK(is(f.on_scan_done(air({{"A", -50}, {"B", -80}}), 18000), {Kind::StartAp}));  // both cooling down
        // After A's two minutes the idle AP scan finds it again; a good join clears the flag.
        CHECK(is(f.tick(131000), {Kind::StartScan}));
        const WifiActions b = f.on_scan_done(air({{"A", -50}, {"B", -80}}), 132000);
        CHECK(is(b, {Kind::Connect}) && b[0].network == 0);
        CHECK(is(f.on_got_ip(133000), {Kind::StopAp}));
        CHECK(f.auth_failed_network() == -1);
    }
    {   // Join that hangs: aborted after 15 s; the echo of our own disconnect is not a failure.
        WifiFsm f({"A"});
        f.start(0);
        f.on_scan_done(air({{"A", -50}}), 0);
        CHECK(f.tick(14999).empty());
        CHECK(is(f.tick(15000), {Kind::Disconnect}));
        CHECK(f.on_disconnected(DropReason::Other, 15010).empty() && f.phase() == Phase::Backoff);
        CHECK(f.on_got_ip(15020).empty() && f.phase() == Phase::Backoff);  // too late, already aborted
        CHECK(is(f.tick(17000), {Kind::Connect}));
        CHECK(f.on_got_ip(18000).empty() && f.phase() == Phase::Up);
    }
    {   // Link lost while up: look again at once, without the AP and without a cooldown.
        WifiFsm f({"A"});
        join(f, {{"A", -50}}, 0);
        CHECK(is(f.on_disconnected(DropReason::Other, 50000), {Kind::StartScan}));
        CHECK(!f.ap_active());
        CHECK(is(f.on_scan_done(air({{"A", -50}}), 52000), {Kind::Connect}));
        f.on_got_ip(53000);
        CHECK(is(f.on_lost_ip(60000), {Kind::Disconnect, Kind::StartScan}));
        CHECK(f.on_disconnected(DropReason::Other, 60010).empty() && f.phase() == Phase::Scanning);
    }
    {   // Broker-aware failover: 30 s on a live link without CONNACK, then two minutes off.
        WifiFsm f({"A", "B"});
        join(f, {{"A", -50}, {"B", -70}}, 0);
        CHECK(f.network() == 0);
        for (std::uint32_t t = 1000; t < 30000; t += 1000) CHECK(f.on_broker(true, false, t).empty());
        CHECK(is(f.on_broker(true, false, 30000), {Kind::Disconnect, Kind::StartScan}));
        CHECK(f.on_disconnected(DropReason::Other, 30010).empty());   // echo of the deliberate disconnect
        const WifiActions a = f.on_scan_done(air({{"A", -50}, {"B", -70}}), 32000);
        CHECK(is(a, {Kind::Connect}) && a[0].network == 1);           // the alternative, though weaker
        f.on_got_ip(33000);
        // B has the broker: stays for good, and a later short outage is tolerated.
        for (std::uint32_t t = 34000; t < 400000; t += 1000) CHECK(f.on_broker(true, true, t).empty());
        for (std::uint32_t t = 400000; t < 429000; t += 1000) CHECK(f.on_broker(true, false, t).empty());
        CHECK(f.on_broker(true, true, 429000).empty());
        // Then B loses the broker for good; A's cooldown is long over.
        for (std::uint32_t t = 430000; t < 459000; t += 1000) CHECK(f.on_broker(true, false, t).empty());
        CHECK(is(f.on_broker(true, false, 459000), {Kind::Disconnect, Kind::StartScan}));
        const WifiActions b = f.on_scan_done(air({{"A", -50}, {"B", -40}}), 461000);
        CHECK(is(b, {Kind::Connect}) && b[0].network == 0);
        f.on_got_ip(462000);
        // A still has no broker: off after 30 s, B is on cooldown, so the AP comes up.
        CHECK(f.on_broker(true, false, 491999).empty());
        CHECK(is(f.on_broker(true, false, 492000), {Kind::Disconnect, Kind::StartScan}));
        CHECK(is(f.on_scan_done(air({{"A", -50}, {"B", -40}}), 494000), {Kind::StartAp}));
        CHECK(is(f.tick(509000), {Kind::StartScan}));
        CHECK(f.on_scan_done(air({{"A", -50}, {"B", -40}}), 511000).empty());  // 459 s + 120 s not reached
        CHECK(is(f.tick(580000), {Kind::StartScan}));
        const WifiActions c = f.on_scan_done(air({{"A", -50}, {"B", -40}}), 581000);
        CHECK(is(c, {Kind::Connect}) && c[0].network == 1);           // B is eligible again, A not yet
    }
    {   // Refused broker login counts as a reachable broker; MQTT off means plain Wi-Fi.
        WifiFsm f({"A", "B"});
        join(f, {{"A", -50}, {"B", -70}}, 0);
        for (std::uint32_t t = 0; t < 600000; t += 1000) CHECK(f.on_broker(true, true, t).empty());
        WifiFsm g({"A", "B"});
        join(g, {{"A", -50}, {"B", -70}}, 0);
        for (std::uint32_t t = 0; t < 600000; t += 1000) CHECK(g.on_broker(false, false, t).empty());
    }
    {   // One saved network: there is no alternative, so it is never left for the broker's
        // sake, and a later link loss rejoins it at once.
        WifiFsm f({"A"});
        join(f, {{"A", -50}}, 0);
        for (std::uint32_t t = 0; t < 600000; t += 1000) CHECK(f.on_broker(true, false, t).empty());
        CHECK(f.phase() == Phase::Up);
        f.on_disconnected(DropReason::Other, 600000);
        CHECK(is(f.on_scan_done(air({{"A", -50}}), 601000), {Kind::Connect}));
    }
    {   // The millisecond clock wraps after 49 days.
        const std::uint32_t t0 = UINT32_MAX - 10000;
        WifiFsm f({"A", "B"});
        join(f, {{"A", -50}, {"B", -70}}, t0);
        CHECK(f.on_broker(true, false, t0 + 29999).empty());
        CHECK(is(f.on_broker(true, false, t0 + 30000), {Kind::Disconnect, Kind::StartScan}));  // wrapped to 19999
        CHECK(f.tick(t0 + 41999).empty());
        CHECK(is(f.tick(t0 + 42000), {Kind::StartAp}));
    }
    std::printf("CUFSonde Wi-Fi state machine: %d checks passed\n", g_checks);
}
