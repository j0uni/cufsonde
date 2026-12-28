// SPDX-License-Identifier: GPL-3.0-or-later
// Receiver controller on FakeRadio/FakeClock with scripted decoders: scan order, automatic
// descent lock and its release, manual precedence (MAN/LOCK), commands, per-channel state,
// heard table, observer reports, the spectrum sweep and the sweep slot (pedantic scan).
#include "cuf/fake_clock.hpp"
#include "cuf/fake_radio.hpp"
#include "cuf/receiver.hpp"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <source_location>
#include <string>
#include <vector>

using namespace cuf;

namespace {

int checks = 0;

void expect(bool ok, std::source_location at = std::source_location::current()) {
    ++checks;
    if (!ok) {
        std::fprintf(stderr, "receiver_test.cpp:%u: check failed\n", unsigned(at.line()));
        std::abort();
    }
}

constexpr std::uint32_t kF0 = 402300000;
constexpr std::uint32_t kF1 = 402500000;
constexpr std::uint32_t kF2 = 403000000;
constexpr std::uint32_t kF3 = 404000000;
constexpr std::uint32_t kF4 = 405000000;

// FakeRadio whose receptions are scripted per frequency: what is "on air" does not depend on
// the order in which the receiver visits channels. Nothing queued = silence.
class ChannelRadio : public FakeRadio {
public:
    std::map<std::uint32_t, std::deque<Reception>> air;

    RadioStatus startReceive() override {
        auto &q = air[frequencyHz()];
        if (q.empty()) {
            queueReception(Reception{.bytes = {}, .preamble = false});
        } else {
            queueReception(std::move(q.front()));
            q.pop_front();
        }
        return FakeRadio::startReceive();
    }

    std::vector<std::uint32_t> tuned() const {
        std::vector<std::uint32_t> out;
        for (const Call &c : calls) {
            if (c.op == Op::SetFrequency) {
                out.push_back(c.hz);
            }
        }
        return out;
    }
};

// Each received byte is one frame: its value is an index into `frames`.
class ScriptDecoder : public Decoder {
public:
    struct Frame {
        RxResult result;
        SondeFix fix;
    };

    ScriptDecoder(SondeType type, std::uint32_t windowMs, bool acquire = false) : type_(type) {
        RadioProfile p;
        p.sync = SyncWord{0x66};
        plan_.windowMs = windowMs;
        if (acquire) {
            p.bitRate = 9600;
            p.frameLength = 0;  // continuous, AFC held
            RadioProfile a = p;
            a.bitRate = 4800;
            a.preamble = PreambleDetector{.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 10};
            a.afc = AfcMode::Auto;
            plan_.acquire = AcquireStep{.profile = a, .timeoutMs = 1000};
        } else {
            p.frameLength = 1;
        }
        plan_.profile = p;
    }

    std::vector<Frame> frames;
    int resets = 0;

    std::uint8_t add(RxResult result, const SondeFix &fix) {
        frames.push_back(Frame{result, fix});
        return static_cast<std::uint8_t>(frames.size() - 1);
    }

    SondeType type() const override { return type_; }
    ReceivePlan plan() const override { return plan_; }
    void reset() override {
        ++resets;
        fix_ = SondeFix{};
    }
    void begin() override { have_ = false; }
    FeedStatus feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) override {
        index_ = bytes[0];
        have_ = true;
        meta_ = meta;
        return FeedStatus::FrameReady;
    }
    RxResult end(WindowEnd reason) override {
        if (reason == WindowEnd::Timeout || !have_) {
            return RxResult::Timeout;
        }
        const Frame &f = frames.at(index_);
        if (f.result != RxResult::Error) {
            fix_ = f.fix;
        }
        return f.result;
    }
    const SondeFix &fix() const override { return fix_; }
    const RxMeta &frameMeta() const override { return meta_; }

private:
    SondeType type_;
    ReceivePlan plan_;
    SondeFix fix_;
    RxMeta meta_;
    std::uint8_t index_ = 0;
    bool have_ = false;
};

struct Decoders : DecoderProvider {
    ScriptDecoder rs41{SondeType::Rs41, 1000};
    ScriptDecoder dfm{SondeType::Dfm, 1300};
    ScriptDecoder mxx{SondeType::M10M20, 1100, true};

    Decoder *decoderFor(SondeType type) override {
        switch (type) {
        case SondeType::Rs41:
            return &rs41;
        case SondeType::Dfm:
            return &dfm;
        case SondeType::M10M20:
            return &mxx;
        default:
            return nullptr;  // RS92 and MP3-H1 are "not in this build"
        }
    }
};

struct Recorder : ReceiverObserver {
    struct Seen {
        int channel;
        std::string id;
        RxResult result;
        std::uint32_t hz;
        std::optional<float> rssi;
        Tuning tuning;
        std::uint32_t configHz;
        SondeType configType;
    };
    std::vector<Seen> frames;
    std::vector<ReceiverState> states;
    std::vector<int> skipped;
    int windows = 0;
    int spectra = 0;

    void onFrame(const FrameReport &r) override {
        frames.push_back({r.channel, std::string(r.fix.id.view()), r.result, r.meta.frequencyHz,
                          r.meta.rssiDbm, r.tuning, r.config.frequencyHz, r.config.type});
    }
    void onWindow(int, const ChannelState &) override { ++windows; }
    void onState(const ReceiverState &s) override { states.push_back(s); }
    void onChannelSkipped(int channel, const Channel &) override { skipped.push_back(channel); }
    void onSpectrum(const Spectrum &) override { ++spectra; }
};

Channel channel(std::uint32_t hz, SondeType type, bool active = true) {
    Channel c;
    c.frequencyHz = hz;
    c.type = type;
    c.active = active;
    return c;
}

SondeFix fixOf(const char *id, std::optional<float> altitude, std::optional<float> vertical,
               std::optional<float> horizontal = 5.0f) {
    SondeFix f;
    f.type = SondeType::Rs41;
    f.id.assign(id);
    f.serial.assign(id);
    f.latitudeDeg = 60.8;
    f.longitudeDeg = 23.5;
    f.altitudeM = altitude;
    f.verticalMs = vertical;
    f.horizontalMs = horizontal;
    return f;
}

// Everything a test needs, with the five-entry list most tests use:
// 0 RS41, 1 RS41 inactive, 2 DFM, 3 MP3-H1 (no decoder), 4 RS41.
struct Rig {
    ChannelRadio radio;
    FakeClock clock;
    Decoders decoders;
    Recorder seen;
    Receiver rx;

    explicit Rig(const ReceiverSettings &settings = {}) : rx(radio, clock, decoders, settings) {
        rx.setObserver(&seen);
        const Channel list[] = {channel(kF0, SondeType::Rs41), channel(kF1, SondeType::Rs41, false),
                                channel(kF2, SondeType::Dfm), channel(kF3, SondeType::Mp3h),
                                channel(kF4, SondeType::Rs41)};
        expect(rx.setChannels(list) == 5);
    }

    // Puts one frame on air and returns its script index.
    void air(std::uint32_t hz, ScriptDecoder &decoder, RxResult result, const SondeFix &fix,
             float rssi = -90.0f) {
        const std::uint8_t index = decoder.add(result, fix);
        radio.air[hz].push_back(FakeRadio::Reception{.bytes = {index}, .rssiDbm = rssi});
    }

    // One step in which a frame is expected: a frame arrives at once on the fake radio, so
    // the second the real sonde would take is added by hand.
    StepResult stepFrame() {
        const StepResult r = rx.step();
        clock.advance(1000);
        return r;
    }
};

void roundRobin() {
    Rig rig;
    expect(rig.rx.state().mode == RxMode::Scan && rig.rx.state().channel == kNoChannel);
    for (int i = 0; i < 7; ++i) {
        expect(rig.rx.step() == StepResult::Window);
    }
    // Active, decodable channels in list order; the inactive one and the one without a
    // decoder are never tuned.
    const std::vector<std::uint32_t> want = {kF0, kF2, kF4, kF0, kF2, kF4, kF0};
    expect(rig.radio.tuned() == want);
    expect(rig.seen.skipped == std::vector<int>{3});  // reported once, not every round
    const auto ch = rig.rx.channels();
    expect(ch.size() == 5 && ch[3].noDecoder && !ch[3].visited && !ch[0].noDecoder);
    expect(!ch[1].visited && ch[1].lastResult == RxResult::Unknown);
    expect(ch[0].visited && ch[0].lastResult == RxResult::Timeout && ch[0].consecutiveTimeouts == 3);
    expect(ch[2].consecutiveTimeouts == 2 && !ch[0].heard && ch[0].frames == 0);
    // Each visit lasts the window of the channel's type: 3 x RS41 1000 + 2 x DFM 1300 + ...
    const std::uint32_t t = rig.clock.nowMs();
    expect(t >= 5 * 1000 + 2 * 1300 && t < 5 * 1000 + 2 * 1300 + 50);
    // The decoder forgets the previous channel at every hop.
    expect(rig.decoders.rs41.resets == 5 && rig.decoders.dfm.resets == 2);
    expect(rig.seen.windows == 7 && rig.seen.frames.empty());
    // A state report per channel change, sequence counting up.
    expect(rig.seen.states.size() == 8 && rig.seen.states[0].channel == 0 &&
           rig.seen.states[1].channel == 2 && rig.seen.states[1].frequencyHz == kF2 &&
           rig.seen.states[1].type == SondeType::Dfm && rig.seen.states[7].sequence == 8);
    expect(tuningLabel(rig.rx.state().tuning).empty());
}

void framesReportedOnce() {
    Rig rig;
    rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("A1", 12000.0f, 5.0f), -81.5f);
    rig.air(kF2, rig.decoders.dfm, RxResult::NoPosition, fixOf("D7", std::nullopt, std::nullopt));
    rig.air(kF4, rig.decoders.rs41, RxResult::Error, fixOf("XX", 100.0f, -9.0f));
    rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("A1", 12010.0f, 5.0f), -80.0f);
    for (int i = 0; i < 6; ++i) {
        rig.stepFrame();
    }
    expect(rig.seen.windows == 6);
    expect(rig.seen.frames.size() == 3);  // the bad frame and the silent windows are no frames
    expect(rig.seen.frames[0].channel == 0 && rig.seen.frames[0].id == "A1" &&
           rig.seen.frames[0].result == RxResult::Ok && rig.seen.frames[0].hz == kF0 &&
           rig.seen.frames[0].rssi == -81.5f && rig.seen.frames[0].tuning == Tuning::None);
    expect(rig.seen.frames[1].channel == 2 && rig.seen.frames[1].id == "D7" &&
           rig.seen.frames[1].result == RxResult::NoPosition && rig.seen.frames[1].hz == kF2);
    expect(rig.seen.frames[2].channel == 0 && rig.seen.frames[2].rssi == -80.0f);

    const auto ch = rig.rx.channels();
    expect(ch[0].heard && ch[0].frames == 2 && ch[0].fix.altitudeM == 12010.0f &&
           ch[0].meta.frequencyHz == kF0 && ch[0].consecutiveTimeouts == 0);
    expect(ch[4].lastResult == RxResult::Timeout && !ch[4].heard);  // second visit was silent
    expect(ch[2].lastResult == RxResult::Timeout && ch[2].heard &&
           ch[2].fix.id.view() == "D7");  // what was heard stays after a silent visit
    // Heard table: one row per serial.
    const auto heard = rig.rx.heard();
    expect(heard.size() == 2);
    expect(heard[0].key.view() == "A1" && heard[0].frames == 2 && heard[0].channel == 0 &&
           heard[0].frequencyHz == kF0 && heard[0].fix.altitudeM == 12010.0f);
    expect(heard[1].key.view() == "D7" && heard[1].lastResult == RxResult::NoPosition);
    // High or climbing sondes never lock.
    expect(rig.rx.state().mode == RxMode::Scan);
}

// One window on channel 0 with the given frame; says whether the receiver locked.
bool locksOn(RxResult result, const SondeFix &fix, float threshold = 1500.0f) {
    ReceiverSettings s;
    s.lockAltitudeM = threshold;
    Rig rig(s);
    rig.air(kF0, rig.decoders.rs41, result, fix);
    rig.stepFrame();
    const bool locked = rig.rx.state().tuning == Tuning::AutoLock;
    expect(locked == (rig.rx.state().mode == RxMode::Receive));
    expect(rig.seen.frames.size() == (result == RxResult::Error ? 0u : 1u));
    return locked;
}

void lockRule() {
    expect(locksOn(RxResult::Ok, fixOf("L1", 1500.0f, -5.0f)));    // at the threshold
    expect(locksOn(RxResult::Ok, fixOf("L1", 300.0f, -0.6f)));
    expect(!locksOn(RxResult::Ok, fixOf("L1", 1501.0f, -5.0f)));   // above
    expect(!locksOn(RxResult::Ok, fixOf("L1", 800.0f, 5.0f)));     // ascending
    expect(!locksOn(RxResult::Ok, fixOf("L1", 800.0f, -0.5f)));    // not really descending
    expect(!locksOn(RxResult::Ok, fixOf("L1", std::nullopt, -5.0f)));  // altitude unknown
    expect(!locksOn(RxResult::Ok, fixOf("L1", 800.0f, std::nullopt)));  // climb unknown
    expect(!locksOn(RxResult::Ok, fixOf("", 800.0f, -5.0f)));      // no id
    // Stale: the frame carries no valid position, the low descending one is an old value.
    expect(!locksOn(RxResult::NoPosition, fixOf("L1", 800.0f, -5.0f)));
    expect(!locksOn(RxResult::Error, fixOf("L1", 800.0f, -5.0f)));
    SondeFix noPosition = fixOf("L1", 800.0f, -5.0f);
    noPosition.latitudeDeg.reset();
    expect(!locksOn(RxResult::Ok, noPosition));
    // Threshold is a setting; 0 turns the automatic lock off.
    expect(locksOn(RxResult::Ok, fixOf("L1", 2900.0f, -5.0f), 3000.0f));
    expect(!locksOn(RxResult::Ok, fixOf("L1", 800.0f, -5.0f), 0.0f));
}

void lockAndLoss() {
    Rig rig;
    rig.air(kF2, rig.decoders.dfm, RxResult::Ok, fixOf("D7", 1200.0f, -6.0f));
    rig.rx.step();  // channel 0: silent
    rig.stepFrame();  // channel 2: descending below 1500 m
    const ReceiverState &st = rig.rx.state();
    expect(st.mode == RxMode::Receive && st.tuning == Tuning::AutoLock && st.channel == 2 &&
           st.frequencyHz == kF2 && st.lockedId.view() == "D7" && tuningLabel(st.tuning) == "LOCK");
    expect(rig.seen.states.back().tuning == Tuning::AutoLock);
    expect(rig.seen.frames.back().tuning == Tuning::None);  // received while still scanning

    // Stays there, without retuning or resetting the decoder, while frames keep coming.
    const std::size_t tunes = rig.radio.tuned().size();
    const int resets = rig.decoders.dfm.resets;
    for (int i = 0; i < 40; ++i) {
        rig.air(kF2, rig.decoders.dfm, RxResult::Ok, fixOf("D7", 1100.0f - 5.0f * float(i), -6.0f));
        rig.stepFrame();
    }
    expect(st.tuning == Tuning::AutoLock && rig.radio.tuned().size() == tunes &&
           rig.decoders.dfm.resets == resets);
    expect(rig.seen.frames.back().tuning == Tuning::AutoLock);

    // Then silence: released 30 s after the last frame, and the round goes on behind it.
    const std::uint32_t lastFrame = rig.clock.nowMs() - 1000;
    int steps = 0;
    while (st.mode == RxMode::Receive && steps < 100) {
        rig.rx.step();
        ++steps;
    }
    const std::uint32_t held = rig.clock.nowMs() - lastFrame;
    expect(st.mode == RxMode::Scan && st.tuning == Tuning::None && st.lockedId.empty());
    expect(held >= 30000 && held < 30000 + 1400);
    expect(st.channel == 4);
    rig.rx.step();
    expect(rig.radio.tuned().back() == kF4);
    // A lost (not landed) sonde may lock again.
    rig.air(kF2, rig.decoders.dfm, RxResult::Ok, fixOf("D7", 600.0f, -6.0f));
    for (int i = 0; i < 3 && st.tuning != Tuning::AutoLock; ++i) {
        rig.stepFrame();
    }
    expect(st.tuning == Tuning::AutoLock && st.channel == 2);
}

void landedAndRelaunch() {
    Rig rig;
    const Channel one[] = {channel(kF0, SondeType::Rs41)};
    rig.rx.setChannels(one);
    const ReceiverState &st = rig.rx.state();
    auto hear = [&](float altitude, float vertical, float horizontal) {
        rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("S9", altitude, vertical, horizontal));
        rig.stepFrame();
    };
    hear(400.0f, -7.0f, 4.0f);
    expect(st.tuning == Tuning::AutoLock);
    // On the ground: still for 30 s.
    const std::uint32_t t0 = rig.clock.nowMs();
    int n = 0;
    while (st.tuning == Tuning::AutoLock && n < 100) {
        hear(92.0f, 0.1f, 0.3f);
        ++n;
    }
    expect(st.mode == RxMode::Scan);
    expect(rig.clock.nowMs() - t0 >= 30000 && rig.clock.nowMs() - t0 <= 32000);
    // The landed sonde is not locked again, however much its GPS noise looks like a descent.
    for (int i = 0; i < 5; ++i) {
        hear(90.0f, -2.0f, 0.5f);
    }
    expect(st.mode == RxMode::Scan && st.tuning == Tuning::None);
    // Same id seen above the threshold: a new flight. Its next descent locks.
    hear(1800.0f, 5.0f, 9.0f);
    expect(st.mode == RxMode::Scan);
    hear(1400.0f, -8.0f, 9.0f);
    expect(st.tuning == Tuning::AutoLock);
    // Moving sonde with unknown ground speed is never "landed"; only loss releases it.
    SondeFix f = fixOf("S9", 1300.0f, 0.0f, std::nullopt);
    for (int i = 0; i < 40; ++i) {
        rig.air(kF0, rig.decoders.rs41, RxResult::Ok, f);
        rig.stepFrame();
    }
    expect(st.tuning == Tuning::AutoLock);
    expect(rig.decoders.rs41.resets == 1);  // one channel: never retuned, never reset
}

void manualPrecedence() {
    Rig rig;
    const ReceiverState &st = rig.rx.state();
    rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("A1", 900.0f, -6.0f));
    rig.stepFrame();
    expect(st.tuning == Tuning::AutoLock && st.channel == 0);

    // "receive" on a lock: the same channel, now held by hand. No release on silence.
    expect(rig.rx.apply(Command::Receive));
    expect(st.mode == RxMode::Receive && st.tuning == Tuning::Manual && st.channel == 0 &&
           st.lockedId.empty() && tuningLabel(st.tuning) == "MAN");
    const std::size_t tunes = rig.radio.tuned().size();
    for (int i = 0; i < 45; ++i) {
        rig.rx.step();
    }
    expect(st.tuning == Tuning::Manual && st.channel == 0 && rig.radio.tuned().size() == tunes);
    expect(rig.rx.channels()[0].consecutiveTimeouts == 45);
    // A descending sonde does not turn MAN into LOCK.
    rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("A1", 500.0f, -6.0f));
    rig.stepFrame();
    expect(st.tuning == Tuning::Manual && rig.seen.frames.back().tuning == Tuning::Manual);

    // "receive" again while manual: next channel of the round (rdz key 1 short).
    expect(rig.rx.apply(Command::Receive));
    expect(st.channel == 0);  // commands take effect with the next step
    rig.rx.step();
    expect(st.channel == 2 && st.tuning == Tuning::Manual && rig.radio.tuned().back() == kF2);
    expect(rig.rx.apply(ReceiverCommand::nextChannel()));
    rig.rx.step();
    expect(st.channel == 4);
    expect(rig.rx.apply(ReceiverCommand::nextChannel()));
    rig.rx.step();
    expect(st.channel == 0);
    expect(rig.rx.apply(ReceiverCommand::previousChannel()));
    rig.rx.step();
    expect(st.channel == 4 && rig.radio.tuned().back() == kF4);

    // A list entry by number, even an inactive one; not one without a decoder or out of range.
    expect(rig.rx.apply(ReceiverCommand::receiveChannel(1)));
    rig.rx.step();
    expect(st.channel == 1 && st.frequencyHz == kF1 && st.tuning == Tuning::Manual &&
           rig.radio.tuned().back() == kF1);
    expect(!rig.rx.apply(ReceiverCommand::receiveChannel(3)));
    expect(!rig.rx.apply(ReceiverCommand::receiveChannel(5)));
    expect(!rig.rx.apply(ReceiverCommand::receiveChannel(-1)));
    expect(!rig.rx.apply(Command::None));
    expect(st.channel == 1 && st.tuning == Tuning::Manual);  // refused commands change nothing

    // Any frequency with a type.
    expect(rig.rx.apply(ReceiverCommand::receiveFrequency(401500000, SondeType::Dfm)));
    rig.air(401500000, rig.decoders.dfm, RxResult::Ok, fixOf("F5", 700.0f, -4.0f), -77.0f);
    rig.stepFrame();
    expect(st.channel == kFreeChannel && st.frequencyHz == 401500000 && st.type == SondeType::Dfm &&
           st.tuning == Tuning::Manual && rig.radio.tuned().back() == 401500000);
    expect(rig.seen.frames.back().channel == kFreeChannel && rig.seen.frames.back().id == "F5" &&
           rig.seen.frames.back().hz == 401500000);
    expect(rig.rx.freeChannel().heard && rig.rx.freeChannel().fix.id.view() == "F5" &&
           rig.rx.freeChannel().rssiDbm == -77.0f);
    expect(!rig.rx.apply(ReceiverCommand::receiveFrequency(401500000, SondeType::Mp3h)));
    expect(!rig.rx.apply(ReceiverCommand::receiveFrequency(0, SondeType::Rs41)));
    // Next from the free slot starts at the top of the list.
    expect(rig.rx.apply(ReceiverCommand::nextChannel()));
    rig.rx.step();
    expect(st.channel == 0);

    // Back to scanning: round robin and auto-lock work again.
    expect(rig.rx.apply(Command::Scan));
    expect(st.mode == RxMode::Scan && st.tuning == Tuning::None);
    rig.rx.step();
    rig.rx.step();
    expect(st.channel == 4);
    rig.air(kF4, rig.decoders.rs41, RxResult::Ok, fixOf("B2", 1000.0f, -6.0f));
    rig.stepFrame();
    expect(st.tuning == Tuning::AutoLock && st.channel == 4);
    // "scan" cancels a lock too.
    expect(rig.rx.apply(Command::Scan));
    rig.rx.step();
    expect(st.mode == RxMode::Scan && st.channel == 0);
}

void thresholdZeroAndIdleReturn() {
    ReceiverSettings s;
    s.lockAltitudeM = 0.0f;
    Rig rig(s);
    const ReceiverState &st = rig.rx.state();
    for (int i = 0; i < 3; ++i) {
        rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("A1", 500.0f, -6.0f));
    }
    for (int i = 0; i < 9; ++i) {
        rig.stepFrame();
    }
    expect(st.mode == RxMode::Scan && rig.seen.frames.size() == 3);  // went round three times
    expect(rig.radio.tuned().size() == 9);

    // Turning the lock on later takes effect; turning it off releases a lock.
    s.lockAltitudeM = 1500.0f;
    expect(rig.rx.setSettings(s));
    rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("A1", 400.0f, -6.0f));
    rig.stepFrame();
    expect(st.tuning == Tuning::AutoLock);
    s.lockAltitudeM = 0.0f;
    rig.rx.setSettings(s);
    rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("A1", 390.0f, -6.0f));
    rig.stepFrame();
    expect(st.mode == RxMode::Scan && st.channel == 2);

    // A channel chosen by hand is let go after its time, although its sonde is still heard;
    // choosing again starts the time anew.
    s.lockAltitudeM = 1500.0f;
    s.manualLockMs = 20000;
    rig.rx.setSettings(s);
    rig.rx.apply(ReceiverCommand::receiveFrequency(kF0, SondeType::Rs41));
    std::uint32_t t0 = rig.clock.nowMs();
    expect(st.releaseMs && *st.releaseMs == t0 + 20000);
    while (rig.clock.nowMs() - t0 < 10000) rig.rx.step();
    expect(st.tuning == Tuning::Manual && st.channel == 0);  // the list entry, silent or not
    rig.rx.apply(ReceiverCommand::receiveChannel(0));
    t0 = rig.clock.nowMs();
    expect(*st.releaseMs == t0 + 20000);
    int n = 0;
    while (st.mode == RxMode::Receive && n < 100) {
        rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("A1", 9000.0f, 5.0f));
        rig.stepFrame();
        ++n;
    }
    expect(st.mode == RxMode::Scan && rig.clock.nowMs() - t0 >= 20000 && rig.clock.nowMs() - t0 < 21100);
    expect(!st.releaseMs);
    // 0: until commanded. The setting works on a lock that is already there.
    s.manualLockMs = 0;
    rig.rx.setSettings(s);
    rig.rx.apply(ReceiverCommand::receiveChannel(1));
    t0 = rig.clock.nowMs();
    while (rig.clock.nowMs() - t0 < 60000) rig.rx.step();
    expect(st.tuning == Tuning::Manual && st.channel == 1 && !st.releaseMs);
    s.manualLockMs = 70000;
    rig.rx.setSettings(s);
    expect(st.releaseMs && *st.releaseMs == t0 + 70000);
    // The entry leaves the list (a SondeHub frequency that expired): the choice stays.
    const std::uint32_t hz = st.frequencyHz;
    const Channel other[] = {channel(kF4, SondeType::Rs41)};
    rig.rx.setChannels(other);
    rig.rx.step();
    expect(st.tuning == Tuning::Manual && st.channel == kFreeChannel && st.frequencyHz == hz);
    s.spectrum.bins = 0;
    expect(!rig.rx.setSettings(s) && rig.rx.settings().spectrum.bins == 121);
}

void acquireTypes() {
    Rig rig;
    const Channel list[] = {channel(kF0, SondeType::Rs41), channel(kF2, SondeType::M10),
                            channel(kF4, SondeType::M10M20)};
    rig.rx.setChannels(list);
    const ReceiverState &st = rig.rx.state();
    // M10 channel uses the combined decoder; a silent one costs its acquire timeout, then on.
    rig.rx.step();
    const std::uint32_t t0 = rig.clock.nowMs();
    expect(rig.rx.step() == StepResult::Window);
    expect(rig.clock.nowMs() - t0 >= 1000 && rig.clock.nowMs() - t0 < 1010);
    expect(rig.rx.channels()[1].lastResult == RxResult::Timeout && st.channel == 2);
    rig.rx.step();
    expect(st.channel == 0 && rig.seen.skipped.empty());

    // Staying on such a channel: carrier found, a frame, then silence. After
    // kReacquireTimeouts silent windows the offset is measured again, decoder state kept.
    rig.radio.maxChunk = 1;
    rig.rx.apply(ReceiverCommand::receiveChannel(2));
    rig.radio.air[kF4].push_back(FakeRadio::Reception{.bytes = {}, .preamble = true, .afcHz = -2600});
    rig.air(kF4, rig.decoders.mxx, RxResult::Ok, fixOf("M1", 9000.0f, 4.0f), -88.0f);
    const int resets = rig.decoders.mxx.resets;
    auto acquires = [&] {
        std::size_t n = 0;
        for (const RadioProfile &p : rig.radio.profiles()) {
            n += p.bitRate == 4800 ? 1 : 0;
        }
        return n;
    };
    const std::size_t before = acquires();
    rig.stepFrame();
    expect(rig.seen.frames.size() == 1 && rig.seen.frames[0].id == "M1" && rig.seen.frames[0].channel == 2);
    expect(rig.radio.afcOffsetHz() == -2600 && acquires() == before + 1);
    for (int i = 0; i < Receiver::kReacquireTimeouts; ++i) {
        expect(acquires() == before + 1);
        rig.rx.step();
    }
    // A continuous stream is still running after a silent window: its level is read (the
    // fake radio keeps reporting the level of its current reception).
    expect(rig.rx.channels()[2].rssiDbm == -88.0f && rig.rx.channels()[2].meta.rssiDbm == -88.0f);
    expect(!rig.rx.channels()[0].rssiDbm.has_value());  // framed and silent: no level
    rig.rx.step();
    expect(acquires() == before + 2 && rig.decoders.mxx.resets == resets + 1);
    expect(rig.rx.channels()[2].fix.id.view() == "M1" && st.tuning == Tuning::Manual);
}

void radioFaultAndEmptyList() {
    Rig rig;
    const ReceiverState &st = rig.rx.state();
    rig.radio.frequencyResult = RadioStatus::HardwareError;
    std::uint32_t t0 = rig.clock.nowMs();
    expect(rig.rx.step() == StepResult::RadioError);
    expect(st.radioStatus == RadioStatus::HardwareError &&
           rig.rx.channels()[0].radioStatus == RadioStatus::HardwareError &&
           rig.rx.channels()[0].lastResult == RxResult::Error);
    expect(rig.clock.nowMs() - t0 == Receiver::kIdleSleepMs);  // no busy loop on a dead radio
    expect(st.channel == 2);                                   // and the round goes on
    rig.radio.frequencyResult = RadioStatus::Ok;
    expect(rig.rx.step() == StepResult::Window && st.radioStatus == RadioStatus::Ok);

    // Nothing to receive: idle, and commands that need a channel are refused.
    expect(rig.rx.setChannels({}) == 0);
    t0 = rig.clock.nowMs();
    expect(rig.rx.step() == StepResult::Idle && st.channel == kNoChannel && st.frequencyHz == 0);
    expect(rig.clock.nowMs() - t0 == Receiver::kIdleSleepMs);
    expect(!rig.rx.apply(Command::Receive) && !rig.rx.apply(ReceiverCommand::nextChannel()));
    expect(st.mode == RxMode::Scan);
    const Channel only[] = {channel(kF3, SondeType::Mp3h), channel(kF1, SondeType::Rs92)};
    const std::size_t skippedBefore = rig.seen.skipped.size();
    rig.rx.setChannels(only);
    expect(rig.rx.step() == StepResult::Idle && rig.seen.skipped.size() == skippedBefore + 2);
    expect(rig.rx.step() == StepResult::Idle && rig.seen.skipped.size() == skippedBefore + 2);
    // More entries than the list can hold are cut.
    std::vector<Channel> many(kMaxChannels + 5, channel(kF0, SondeType::Rs41));
    expect(rig.rx.setChannels(many) == kMaxChannels && rig.rx.channels().size() == kMaxChannels);
}

void channelListReplaced() {
    Rig rig;
    const ReceiverState &st = rig.rx.state();
    rig.air(kF2, rig.decoders.dfm, RxResult::Ok, fixOf("D7", 1200.0f, -6.0f));
    rig.rx.step();
    rig.stepFrame();
    expect(st.tuning == Tuning::AutoLock && st.channel == 2);
    const int resets = rig.decoders.dfm.resets;
    const std::size_t tunes = rig.radio.tuned().size();

    // The locked channel moves to another index: the lock and what was heard go with it.
    const Channel moved[] = {channel(kF2, SondeType::Dfm), channel(kF0, SondeType::Rs41)};
    rig.rx.setChannels(moved);
    rig.air(kF2, rig.decoders.dfm, RxResult::Ok, fixOf("D7", 1100.0f, -6.0f));
    rig.stepFrame();
    expect(st.tuning == Tuning::AutoLock && st.channel == 0 && st.frequencyHz == kF2);
    expect(rig.rx.channels()[0].frames == 2 && rig.rx.channels()[0].heard);
    expect(rig.decoders.dfm.resets == resets && rig.radio.tuned().size() == tunes);
    expect(rig.seen.frames.back().channel == 0);

    // The locked channel is removed: back to Scan on what is left.
    const Channel without[] = {channel(kF0, SondeType::Rs41), channel(kF4, SondeType::Rs41)};
    rig.rx.setChannels(without);
    expect(st.mode == RxMode::Scan && st.tuning == Tuning::None);
    rig.rx.step();
    expect(st.channel == 1 && rig.radio.tuned()[tunes] == kF0);
    // The heard table is independent of the list.
    expect(rig.rx.heard().size() == 1 && rig.rx.heard()[0].key.view() == "D7");
}

void heardTableBounded() {
    ReceiverSettings s;
    s.lockAltitudeM = 0.0f;
    Rig rig(s);
    const Channel one[] = {channel(kF0, SondeType::Rs41)};
    rig.rx.setChannels(one);
    for (int i = 0; i < int(kMaxHeard) + 4; ++i) {
        char id[8];
        std::snprintf(id, sizeof id, "S%02d", i);
        rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf(id, 5000.0f, 5.0f));
        rig.stepFrame();
    }
    const auto heard = rig.rx.heard();
    expect(heard.size() == kMaxHeard);
    bool oldestGone = true;
    bool newestThere = false;
    for (const HeardSonde &h : heard) {
        oldestGone = oldestGone && h.key.view() != "S00" && h.key.view() != "S03";
        newestThere = newestThere || h.key.view() == "S19";
    }
    expect(oldestGone && newestThere);
    // A sonde without serial is keyed by its id; one with neither is not listed.
    SondeFix f = fixOf("IDONLY", 5000.0f, 5.0f);
    f.serial.clear();
    rig.air(kF0, rig.decoders.rs41, RxResult::Ok, f);
    rig.air(kF0, rig.decoders.rs41, RxResult::NoPosition, SondeFix{});
    rig.stepFrame();
    rig.stepFrame();
    bool byId = false;
    for (const HeardSonde &h : rig.rx.heard()) {
        byId = byId || h.key.view() == "IDONLY";
        expect(!h.key.empty());
    }
    expect(byId && rig.rx.heard().size() == kMaxHeard && rig.seen.frames.size() == kMaxHeard + 6);
}

void spectrumSweep() {
    Rig rig;
    const ReceiverState &st = rig.rx.state();
    rig.rx.step();  // a decoding session is open before the sweep
    expect(rig.rx.spectrum().sequence == 0);

    // Noise floor -110 dBm; a 50 kHz wide signal at 403.000 MHz; a short burst at 405.5 MHz
    // that is on air during the second pass only.
    int scans = 0;
    rig.radio.spectrum = [&](std::uint32_t hz) {
        ++scans;
        const int pass = (scans - 1) / 1210;
        if (hz >= 403000000 && hz < 403050000) {
            return -70.0f;
        }
        if (hz == 405500000 && pass == 1) {
            return -60.0f;
        }
        return -110.0f;
    };
    expect(rig.rx.apply(Command::Spectrum));
    expect(st.mode == RxMode::Spectrum && st.tuning == Tuning::None && !rig.radio.receiving());
    rig.radio.calls.clear();
    const std::uint32_t t0 = rig.clock.nowMs();
    expect(rig.rx.step() == StepResult::Sweep);

    // The radio was driven as rdz's scanner did: 5 kHz filter and steps, 8 RSSI samples,
    // 121 bins x 10 steps from 400 MHz, three passes.
    const auto &calls = rig.radio.calls;
    expect(calls.front().op == FakeRadio::Op::ScanBegin && calls.front().hz == 5000 &&
           calls.front().samples == 8 && calls.back().op == FakeRadio::Op::ScanEnd);
    expect(rig.radio.count(FakeRadio::Op::ScanRssi) == 3 * 1210 && calls.size() == 3 * 1210 + 2);
    bool grid = true;
    for (std::size_t i = 0; i < 3 * 1210; ++i) {
        grid = grid && calls[1 + i].hz == 400000000 + (i % 1210) * 5000;
    }
    expect(grid);
    expect(rig.clock.nowMs() - t0 == 3 * 20);

    const Spectrum &sp = rig.rx.spectrum();
    expect(sp.sequence == 1 && sp.bins == 121 && sp.startHz == 400000000 && sp.binHz == 50000 &&
           sp.hopHz == 5000 && sp.durationMs == 60 && sp.timeMs == rig.clock.nowMs());
    expect(sp.binStartHz(60) == 403000000 && sp.binCentreHz(60) == 403022500 &&
           sp.binStartHz(120) == 406000000);
    bool values = true;
    for (std::size_t b = 0; b < sp.bins; ++b) {
        const float want = b == 60 ? -70.0f : b == 110 ? (9 * -110.0f + -60.0f) / 10 : -110.0f;
        values = values && sp.dbm[b] == want;
    }
    expect(values && sp.dbm[121] == 0.0f);
    // Strongest step is the burst kept from pass two; the peak list has both signals.
    expect(sp.peakHz == 405500000 && sp.peakDbm == -60.0f);
    expect(sp.peakCount == 1 && sp.peaks[0].frequencyHz == 403022500 && sp.peaks[0].dbm == -70.0f);
    expect(rig.seen.spectra == 1 && st.mode == RxMode::Spectrum);

    // Peak smoothing between sweeps (rdz): a nearby peak moves it part of the way, a far one
    // replaces it.
    rig.radio.spectrum = [](std::uint32_t hz) { return hz == 405510000 ? -65.0f : -110.0f; };
    rig.rx.step();
    expect(rig.rx.spectrum().peakHz == 405502500 && rig.rx.spectrum().sequence == 2);
    rig.radio.spectrum = [](std::uint32_t hz) { return hz == 401000000 ? -65.0f : -110.0f; };
    rig.rx.step();
    expect(rig.rx.spectrum().peakHz == 401000000 && rig.rx.spectrum().peakCount == 0);
    // Several signals are listed strongest first.
    rig.radio.spectrum = [](std::uint32_t hz) {
        return hz / 50000 == 402000000 / 50000   ? -80.0f
               : hz / 50000 == 404000000 / 50000 ? -75.0f
               : hz / 50000 == 405000000 / 50000 ? -90.0f
                                                 : -112.0f;
    };
    rig.rx.step();
    const Spectrum &multi = rig.rx.spectrum();
    expect(multi.peakCount == 3 && multi.peaks[0].frequencyHz == 404022500 &&
           multi.peaks[1].frequencyHz == 402022500 && multi.peaks[2].dbm == -90.0f);

    // After the dwell time the receiver scans again and sets the radio up from scratch.
    rig.clock.advance(10000);
    rig.radio.calls.clear();
    rig.rx.step();
    expect(st.mode == RxMode::Scan && rig.seen.spectra == 5);
    rig.rx.step();
    expect(rig.radio.count(FakeRadio::Op::Configure) == 1 && rig.radio.tuned().size() == 1);

    // Dwell 0: stays until told otherwise; a radio that cannot sweep is reported.
    ReceiverSettings s;
    s.spectrumDwellMs = 0;
    s.spectrum.bins = 4;
    s.spectrum.samplesPerBin = 1;
    s.spectrum.hopHz = 25000;
    s.spectrum.passes = 1;
    s.spectrum.averageSamples = 4;
    s.spectrum.startHz = 402000000;
    expect(rig.rx.setSettings(s) && rig.rx.apply(ReceiverCommand::spectrum()));
    rig.radio.spectrum = [](std::uint32_t hz) { return -100.0f - float((hz - 402000000) / 25000); };
    rig.clock.advance(60000);
    rig.rx.step();
    expect(st.mode == RxMode::Spectrum);
    const Spectrum &small = rig.rx.spectrum();
    expect(small.bins == 4 && small.binHz == 25000 && small.dbm[0] == -100.0f &&
           small.dbm[3] == -103.0f && small.dbm[4] == 0.0f && small.binCentreHz(1) == 402025000);
    expect(rig.rx.apply(Command::Receive));  // from the spectrum: hold the channel last used
    expect(st.mode == RxMode::Receive && st.tuning == Tuning::Manual);

    SpectrumSettings bad;
    expect(isValid(bad));
    bad.averageSamples = 12;
    expect(!isValid(bad));
    bad = SpectrumSettings{};
    bad.bins = 489;
    expect(!isValid(bad));
    bad = SpectrumSettings{};
    bad.samplesPerBin = 20;  // 121 * 20 steps: more than a sweep may have
    expect(!isValid(bad));
    SpectrumSweeper sweeper;
    Spectrum untouched;
    expect(sweeper.run(rig.radio, rig.clock, bad, untouched) == RadioStatus::InvalidArgument &&
           untouched.sequence == 0);
}

// ---- The sweep slot ("pedantic scan") ----

constexpr std::uint32_t kS0 = 400000000;  // sweep band of the tests: 400.0 MHz upwards
constexpr std::uint32_t kStep = 100000;

ReceiverSettings sweepSettings(std::uint32_t startHz, std::uint32_t endHz,
                               std::initializer_list<SondeType> types = {SondeType::Rs41},
                               std::uint32_t stepHz = kStep) {
    ReceiverSettings s;
    s.sweepScan.enabled = true;
    s.sweepScan.startHz = startHz;
    s.sweepScan.endHz = endHz;
    s.sweepScan.stepHz = stepHz;
    s.sweepScan.typeCount = types.size();
    std::size_t i = 0;
    for (SondeType t : types) {
        s.sweepScan.types[i++] = t;
    }
    return s;
}

std::vector<std::uint32_t> mhz(std::initializer_list<double> list) {
    std::vector<std::uint32_t> out;
    for (double f : list) {
        out.push_back(static_cast<std::uint32_t>(f * 1e6 + 0.5));
    }
    return out;
}

void sweepWalk() {
    Rig rig(sweepSettings(kS0, kS0 + 3 * kStep));
    rig.rx.setChannels({});
    const ReceiverState &st = rig.rx.state();
    for (int i = 0; i < 10; ++i) {
        expect(rig.rx.step() == StepResult::Window);  // never Idle: there is the sweep
        expect(st.mode == RxMode::Scan && st.tuning == Tuning::None &&
               st.channel == kSweepChannel && st.type == SondeType::Rs41);
    }
    // start..end inclusive, then round again.
    expect(rig.radio.tuned() ==
           mhz({400.0, 400.1, 400.2, 400.3, 400.0, 400.1, 400.2, 400.3, 400.0, 400.1}));
    expect(rig.clock.nowMs() >= 10000 && rig.clock.nowMs() < 10050);  // one RS41 window each
    expect(rig.decoders.rs41.resets == 10 && rig.seen.windows == 10 && rig.seen.frames.empty());
    // The state follows the slot: one report per step, frequency in it.
    expect(rig.seen.states.size() == 11 && rig.seen.states[0].channel == kSweepChannel &&
           rig.seen.states[0].frequencyHz == kS0 && rig.seen.states[3].frequencyHz == kS0 + 3 * kStep &&
           rig.seen.states[4].frequencyHz == kS0 && st.frequencyHz == kS0 + 2 * kStep);
    const ChannelState &sw = rig.rx.sweepChannel();
    expect(sw.config.frequencyHz == kS0 + 2 * kStep && sw.config.type == SondeType::Rs41 &&
           sw.config.active && !sw.visited && sw.lastResult == RxResult::Unknown && !sw.heard);
    rig.rx.step();
    expect(sw.config.frequencyHz == kS0 + 3 * kStep);
    expect(rig.rx.channels().empty() && !rig.rx.freeChannel().visited);

    // An end that is not on the grid is not reached; a one-frequency sweep stays tuned.
    Rig odd(sweepSettings(kS0, kS0 + 250000));
    odd.rx.setChannels({});
    for (int i = 0; i < 4; ++i) {
        odd.rx.step();
    }
    expect(odd.radio.tuned() == mhz({400.0, 400.1, 400.2, 400.0}));
    Rig single(sweepSettings(kS0, kS0 + 1));
    single.rx.setChannels({});
    for (int i = 0; i < 4; ++i) {
        expect(single.rx.step() == StepResult::Window);
    }
    expect(single.radio.tuned() == mhz({400.0}) && single.decoders.rs41.resets == 1 &&
           single.rx.sweepChannel().consecutiveTimeouts == 4 && single.rx.sweepChannel().visited);
}

void sweepTypes() {
    // Three types with a decoder and one without: three windows per frequency.
    Rig rig(sweepSettings(kS0, kS0 + kStep,
                          {SondeType::Rs41, SondeType::Mp3h, SondeType::Dfm, SondeType::M10}));
    rig.rx.setChannels({});
    std::vector<std::pair<std::uint32_t, SondeType>> visits;
    for (int i = 0; i < 7; ++i) {
        visits.emplace_back(rig.rx.state().frequencyHz, rig.rx.state().type);
        if (i == 0) {
            visits.clear();  // before the first step there is no channel yet
        }
        expect(rig.rx.step() == StepResult::Window);
    }
    const std::vector<std::pair<std::uint32_t, SondeType>> want = {
        {kS0, SondeType::Dfm},         {kS0, SondeType::M10},         {kS0 + kStep, SondeType::Rs41},
        {kS0 + kStep, SondeType::Dfm}, {kS0 + kStep, SondeType::M10}, {kS0, SondeType::Rs41}};
    expect(visits == want);
    expect(rig.seen.states[0].frequencyHz == kS0 && rig.seen.states[0].type == SondeType::Rs41);
    expect(rig.decoders.rs41.resets == 3 && rig.decoders.dfm.resets == 2 &&
           rig.decoders.mxx.resets == 2);
    expect(rig.seen.skipped.empty());  // a sweep type without a decoder is not reported
    // RS41 1000 + DFM 1300 + M10 acquire 1000, twice, + RS41 1000.
    expect(rig.clock.nowMs() >= 7600 && rig.clock.nowMs() < 7650);

    // M10 and M20 share a decoder: one window per frequency, not two.
    Rig both(sweepSettings(kS0, kS0 + 2 * kStep, {SondeType::M10, SondeType::M20}));
    both.rx.setChannels({});
    for (int i = 0; i < 4; ++i) {
        both.rx.step();
    }
    expect(both.radio.tuned() == mhz({400.0, 400.1, 400.2, 400.0}));

    // No type can be decoded: nothing to sweep, and the list is not used instead.
    Rig none(sweepSettings(kS0, kS0 + kStep, {SondeType::Mp3h, SondeType::Rs92}));
    expect(none.rx.step() == StepResult::Idle && none.rx.state().channel == kNoChannel);
    expect(none.radio.tuned().empty());
    none.rx.setChannels({});
    expect(none.rx.step() == StepResult::Idle);
    expect(!none.rx.apply(Command::Receive));
}

// The sweep and the list are never mixed: with the sweep on, list channels get no window, not
// even one on a frequency the sweep passes; they can still be chosen by hand.
void sweepOnly() {
    Rig rig(sweepSettings(kS0, kS0 + 2 * kStep));
    const Channel list[] = {channel(kS0 + kStep, SondeType::Rs41), channel(kF0, SondeType::Rs41)};
    rig.rx.setChannels(list);
    const ReceiverState &st = rig.rx.state();
    for (int i = 0; i < 7; ++i) {
        expect(rig.rx.step() == StepResult::Window && st.channel == kSweepChannel);
    }
    expect(rig.radio.tuned() == mhz({400.0, 400.1, 400.2, 400.0, 400.1, 400.2, 400.0}));
    expect(!rig.rx.channels()[0].visited && !rig.rx.channels()[1].visited);
    expect(rig.rx.apply(ReceiverCommand::receiveChannel(1)));
    rig.rx.step();
    expect(st.tuning == Tuning::Manual && st.channel == 1 && rig.radio.tuned().back() == kF0);
    expect(rig.rx.apply(Command::Scan));  // back to the sweep, past the step it was tuned to
    rig.rx.step();
    expect(st.channel == kSweepChannel && rig.radio.tuned().back() == kS0 + 2 * kStep);

    // Switched while scanning: the other way takes over with the next step.
    ReceiverSettings s = rig.rx.settings();
    s.sweepScan.enabled = false;
    expect(rig.rx.setSettings(s));
    for (int i = 0; i < 4; ++i) {
        rig.rx.step();
        expect(st.channel >= 0);
    }
    s.sweepScan.enabled = true;
    expect(rig.rx.setSettings(s));
    for (int i = 0; i < 4; ++i) {
        rig.rx.step();
        expect(st.channel == kSweepChannel);
    }

    // A sonde followed on a list channel is not dropped by the change; the sweep comes after.
    s.sweepScan.enabled = false;
    Rig locked(s);
    locked.air(kF0, locked.decoders.rs41, RxResult::Ok, fixOf("L1", 1200.0f, -6.0f));
    locked.stepFrame();
    const ReceiverState &ls = locked.rx.state();
    expect(ls.tuning == Tuning::AutoLock && ls.channel == 0);
    s.sweepScan.enabled = true;
    expect(locked.rx.setSettings(s));
    locked.rx.step();
    expect(ls.tuning == Tuning::AutoLock && ls.channel == 0);
    for (int i = 0; i < 40 && ls.tuning == Tuning::AutoLock; ++i) {
        locked.rx.step();
    }
    expect(ls.mode == RxMode::Scan && ls.channel == kSweepChannel);
}

void sweepFrame() {
    Rig rig(sweepSettings(kS0, kS0 + 3 * kStep, {SondeType::Dfm, SondeType::Rs41}));
    rig.rx.setChannels({});
    const std::uint32_t f = kS0 + 2 * kStep;
    rig.air(f, rig.decoders.dfm, RxResult::Ok, fixOf("D7", 9000.0f, 5.0f), -84.0f);
    for (int i = 0; i < 5; ++i) {
        rig.rx.step();  // 400.0 DFM, RS41; 400.1 DFM, RS41; 400.2 DFM (the frame)
    }
    expect(rig.seen.frames.size() == 1 && rig.seen.windows == 5);
    const Recorder::Seen &got = rig.seen.frames[0];
    expect(got.channel == kSweepChannel && got.id == "D7" && got.result == RxResult::Ok &&
           got.hz == f && got.configHz == f && got.configType == SondeType::Dfm &&
           got.rssi == -84.0f && got.tuning == Tuning::None);
    // A high, climbing sonde does not lock: the sweep went on.
    const ReceiverState &st = rig.rx.state();
    expect(st.mode == RxMode::Scan && st.channel == kSweepChannel && st.frequencyHz == f &&
           st.type == SondeType::Rs41);
    // Heard table and the slot keep it; the slot's window data is that of the new visit.
    expect(rig.rx.heard().size() == 1 && rig.rx.heard()[0].key.view() == "D7" &&
           rig.rx.heard()[0].channel == kSweepChannel && rig.rx.heard()[0].frequencyHz == f);
    const ChannelState &sw = rig.rx.sweepChannel();
    expect(sw.heard && sw.frames == 1 && sw.fix.id.view() == "D7" && sw.meta.frequencyHz == f &&
           sw.config.frequencyHz == f && sw.config.type == SondeType::Rs41 &&
           !sw.visited && !sw.rssiDbm.has_value() && sw.consecutiveTimeouts == 0);
    rig.rx.step();
    rig.rx.step();
    expect(sw.heard && sw.frames == 1 && sw.meta.frequencyHz == f &&
           sw.config.frequencyHz == kS0 + 3 * kStep && rig.seen.frames.size() == 1);
}

void sweepLockAndRelease() {
    Rig rig(sweepSettings(kS0, kS0 + 5 * kStep));
    const Channel one[] = {channel(kF0, SondeType::Rs41)};
    rig.rx.setChannels(one);
    const ReceiverState &st = rig.rx.state();
    const std::uint32_t f = kS0 + 2 * kStep;
    rig.air(f, rig.decoders.rs41, RxResult::Ok, fixOf("L1", 1200.0f, -6.0f));
    for (int i = 0; i < 2; ++i) {
        rig.rx.step();  // 400.0, 400.1
    }
    rig.stepFrame();  // 400.2: descending below 1500 m
    expect(st.mode == RxMode::Receive && st.tuning == Tuning::AutoLock &&
           st.channel == kSweepChannel && st.frequencyHz == f && st.type == SondeType::Rs41 &&
           st.lockedId.view() == "L1");
    expect(rig.seen.frames.back().channel == kSweepChannel && rig.seen.frames.back().configHz == f &&
           rig.seen.frames.back().tuning == Tuning::None);
    expect(rig.rx.sweepChannel().config.frequencyHz == f);

    // Stays without retuning while frames come.
    const std::size_t tunes = rig.radio.tuned().size();
    const int resets = rig.decoders.rs41.resets;
    for (int i = 0; i < 35; ++i) {
        rig.air(f, rig.decoders.rs41, RxResult::Ok, fixOf("L1", 1100.0f - 5.0f * float(i), -6.0f));
        rig.stepFrame();
    }
    expect(st.tuning == Tuning::AutoLock && rig.radio.tuned().size() == tunes &&
           rig.decoders.rs41.resets == resets && rig.seen.frames.back().tuning == Tuning::AutoLock &&
           rig.seen.frames.back().channel == kSweepChannel && rig.rx.sweepChannel().frames == 36);

    // Lost: released after 30 s, and the sweep goes on with the next frequency.
    const std::uint32_t lastFrame = rig.clock.nowMs() - 1000;
    int steps = 0;
    while (st.mode == RxMode::Receive && steps < 100) {
        rig.rx.step();
        ++steps;
    }
    const std::uint32_t held = rig.clock.nowMs() - lastFrame;
    expect(st.mode == RxMode::Scan && st.tuning == Tuning::None && st.lockedId.empty());
    expect(held >= 30000 && held < 30000 + 1100);
    expect(st.channel == kSweepChannel && st.frequencyHz == kS0 + 3 * kStep);
    rig.rx.step();
    expect(rig.radio.tuned().back() == kS0 + 3 * kStep && st.channel == kSweepChannel &&
           st.frequencyHz == kS0 + 4 * kStep);

    // Landed: released after 30 s standing still, and not locked again on the next pass.
    Rig land(sweepSettings(kS0, kS0 + kStep));
    land.rx.setChannels({});
    const ReceiverState &ls = land.rx.state();
    land.air(kS0, land.decoders.rs41, RxResult::Ok, fixOf("G1", 300.0f, -5.0f));
    land.stepFrame();
    expect(ls.tuning == Tuning::AutoLock && ls.channel == kSweepChannel && ls.frequencyHz == kS0);
    const std::uint32_t t0 = land.clock.nowMs();
    int n = 0;
    while (ls.tuning == Tuning::AutoLock && n < 100) {
        land.air(kS0, land.decoders.rs41, RxResult::Ok, fixOf("G1", 90.0f, 0.1f, 0.2f));
        land.stepFrame();
        ++n;
    }
    expect(ls.mode == RxMode::Scan && land.clock.nowMs() - t0 >= 30000 &&
           land.clock.nowMs() - t0 <= 32000 && ls.frequencyHz == kS0 + kStep);
    land.air(kS0, land.decoders.rs41, RxResult::Ok, fixOf("G1", 90.0f, -2.0f, 0.2f));
    land.rx.step();
    land.stepFrame();
    expect(ls.mode == RxMode::Scan && land.seen.frames.back().id == "G1");

    // Auto-lock off: the sweep reports and goes on.
    ReceiverSettings off = sweepSettings(kS0, kS0 + kStep);
    off.lockAltitudeM = 0.0f;
    Rig noLock(off);
    noLock.rx.setChannels({});
    noLock.air(kS0, noLock.decoders.rs41, RxResult::Ok, fixOf("L1", 300.0f, -5.0f));
    noLock.stepFrame();
    expect(noLock.rx.state().mode == RxMode::Scan && noLock.seen.frames.size() == 1 &&
           noLock.rx.state().frequencyHz == kS0 + kStep);
}

void sweepHold() {
    Rig rig(sweepSettings(kS0, kS0 + 5 * kStep));
    const Channel one[] = {channel(kF0, SondeType::Rs41)};
    rig.rx.setChannels(one);
    const ReceiverState &st = rig.rx.state();
    for (int i = 0; i < 2; ++i) {
        rig.rx.step();  // 400.0, 400.1; 400.2 is next
    }
    const std::uint32_t f = kS0 + 2 * kStep;
    expect(st.channel == kSweepChannel && st.frequencyHz == f);
    // "receive" (hold): the sweep slot stays the channel, as MAN, on that frequency and type.
    expect(rig.rx.apply(Command::Receive));
    expect(st.mode == RxMode::Receive && st.tuning == Tuning::Manual);
    for (int i = 0; i < 40; ++i) {
        rig.rx.step();
    }
    expect(st.tuning == Tuning::Manual && st.channel == kSweepChannel && st.frequencyHz == f &&
           st.type == SondeType::Rs41 && rig.radio.tuned().size() == 3 &&
           rig.radio.tuned().back() == f && rig.rx.sweepChannel().consecutiveTimeouts == 40);
    expect(!rig.rx.freeChannel().visited && rig.rx.freeChannel().config.frequencyHz == 0);
    // Frames there are manual ones; a descending sonde does not turn MAN into LOCK.
    rig.air(f, rig.decoders.rs41, RxResult::Ok, fixOf("H1", 500.0f, -6.0f));
    rig.stepFrame();
    expect(st.tuning == Tuning::Manual && rig.seen.frames.back().channel == kSweepChannel &&
           rig.seen.frames.back().configHz == f && rig.seen.frames.back().tuning == Tuning::Manual);

    // "scan": the sweep goes on from there (the held frequency once more, then the next).
    expect(rig.rx.apply(Command::Scan));
    rig.rx.step();
    expect(st.mode == RxMode::Scan && st.channel == kSweepChannel && st.frequencyHz == kS0 + 3 * kStep &&
           rig.radio.tuned().size() == 3);
    rig.rx.step();
    expect(rig.radio.tuned().back() == kS0 + 3 * kStep);

    // "receive" twice: the second one moves on to the list, like "next channel".
    expect(rig.rx.apply(Command::Receive) && rig.rx.apply(Command::Receive));
    rig.rx.step();
    expect(st.tuning == Tuning::Manual && st.channel == 0 && rig.radio.tuned().back() == kF0);
    expect(rig.rx.apply(Command::Scan));
    rig.rx.step();  // the sweep where it was
    expect(st.mode == RxMode::Scan && st.channel == kSweepChannel);
    rig.rx.step();
    expect(rig.radio.tuned().back() >= kS0 && rig.radio.tuned().back() <= kS0 + 5 * kStep);

    // A lock in the sweep, held by hand, then the sweep switched off: the hold stays; "scan"
    // then leaves the slot.
    rig.rx.apply(Command::Scan);
    while (st.channel != kSweepChannel) {
        rig.rx.step();
    }
    const std::uint32_t g = st.frequencyHz;
    rig.air(g, rig.decoders.rs41, RxResult::Ok, fixOf("L2", 800.0f, -6.0f));
    rig.stepFrame();
    expect(st.tuning == Tuning::AutoLock && st.frequencyHz == g);
    expect(rig.rx.apply(Command::Receive));
    expect(st.tuning == Tuning::Manual && st.channel == kSweepChannel && st.lockedId.empty());
    ReceiverSettings off = rig.rx.settings();
    off.sweepScan.enabled = false;
    expect(rig.rx.setSettings(off));
    rig.rx.step();
    expect(st.tuning == Tuning::Manual && st.channel == kSweepChannel && st.frequencyHz == g &&
           rig.rx.sweepChannel().fix.id.view() == "L2");
    expect(rig.rx.apply(Command::Scan));
    for (int i = 0; i < 4; ++i) {
        rig.rx.step();
        expect(st.channel == 0 && rig.radio.tuned().back() == kF0);
    }

    // No list: a second "receive" has nowhere to go and changes nothing.
    Rig alone(sweepSettings(kS0, kS0 + 5 * kStep));
    alone.rx.setChannels({});
    alone.rx.step();
    expect(alone.rx.apply(Command::Receive) && !alone.rx.apply(Command::Receive) &&
           !alone.rx.apply(ReceiverCommand::nextChannel()));
    alone.rx.step();
    expect(alone.rx.state().tuning == Tuning::Manual && alone.rx.state().channel == kSweepChannel &&
           alone.rx.state().frequencyHz == kS0 + kStep);
    // Before the first step there is nothing to hold.
    Rig fresh(sweepSettings(kS0, kS0 + 5 * kStep));
    fresh.rx.setChannels({});
    expect(!fresh.rx.apply(Command::Receive));
}

void sweepSettingsChange() {
    ReceiverSettings s = sweepSettings(kS0, kS0 + 5 * kStep);
    Rig rig(s);
    rig.rx.setChannels({});
    rig.air(kS0, rig.decoders.rs41, RxResult::Ok, fixOf("A1", 9000.0f, 5.0f));
    for (int i = 0; i < 3; ++i) {
        rig.rx.step();
    }
    expect(rig.rx.sweepChannel().heard);
    // Something else changes: the walk goes on.
    s.manualLockMs = 20000;
    expect(rig.rx.setSettings(s));
    rig.rx.step();
    expect(rig.radio.tuned().back() == kS0 + 3 * kStep && rig.rx.sweepChannel().heard);
    // The sweep changes: from the (new) start again, what the slot had heard is forgotten.
    s.sweepScan.startHz = kS0 + 2 * kStep;
    s.sweepScan.stepHz = 2 * kStep;
    expect(rig.rx.setSettings(s));
    expect(!rig.rx.sweepChannel().heard && rig.rx.sweepChannel().frames == 0);
    for (int i = 0; i < 3; ++i) {
        expect(rig.rx.step() == StepResult::Window);
    }
    {
        const auto t = rig.radio.tuned();
        expect(t.size() == 7 && t[4] == kS0 + 2 * kStep && t[5] == kS0 + 4 * kStep &&
               t[6] == kS0 + 2 * kStep);
    }
    expect(rig.rx.heard().size() == 1);  // the heard table is not the slot's
    // Another type list is a change too.
    s.sweepScan.types[0] = SondeType::Dfm;
    expect(rig.rx.setSettings(s));
    rig.rx.step();
    expect(rig.radio.tuned().back() == kS0 + 2 * kStep && rig.seen.states.back().type == SondeType::Dfm);
    // Switched off: nothing left to do. Switched on: from the start.
    s.sweepScan.enabled = false;
    expect(rig.rx.setSettings(s));
    expect(rig.rx.step() == StepResult::Idle && rig.rx.state().channel == kNoChannel);
    s.sweepScan.enabled = true;
    expect(rig.rx.setSettings(s));
    expect(rig.rx.step() == StepResult::Window && rig.radio.tuned().back() == kS0 + 2 * kStep);

    // Not valid: refused, the old sweep goes on.
    ReceiverSettings bad = s;
    bad.sweepScan.endHz = bad.sweepScan.startHz;
    expect(!isValid(bad.sweepScan) && !rig.rx.setSettings(bad));
    bad = s;
    bad.sweepScan.stepHz = 0;
    expect(!isValid(bad.sweepScan) && !rig.rx.setSettings(bad));
    bad = s;
    bad.sweepScan.typeCount = 0;
    expect(!isValid(bad.sweepScan));
    bad.sweepScan.typeCount = kMaxSweepTypes + 1;
    expect(!isValid(bad.sweepScan) && !rig.rx.setSettings(bad));
    bad = s;
    bad.sweepScan.startHz = 400000000;
    bad.sweepScan.endHz = 406000000;
    bad.sweepScan.stepHz = 6000;  // exactly 1000 steps
    expect(isValid(bad.sweepScan));
    bad.sweepScan.stepHz = 5990;  // 1001
    expect(!isValid(bad.sweepScan));
    rig.rx.step();
    expect(rig.radio.tuned().back() == kS0 + 4 * kStep && rig.rx.settings().sweepScan == s.sweepScan);
    // The defaults: off, 400..406 MHz in 100 kHz steps, RS41.
    const SweepScan d;
    expect(isValid(d) && !d.enabled && d.startHz == 400000000 && d.endHz == 406000000 &&
           d.stepHz == 100000 && d.typeCount == 1 && d.types[0] == SondeType::Rs41);
    expect(isValid(ReceiverSettings{}) && kSweepChannel == -3 && kMaxSweepTypes == 4);
}

void sweepDisabled() {
    // Configured but not enabled: exactly the plain round, the slot is never used.
    ReceiverSettings s = sweepSettings(kS0, kS0 + 5 * kStep, {SondeType::Rs41, SondeType::Dfm});
    s.sweepScan.enabled = false;
    Rig rig(s);
    rig.air(kF2, rig.decoders.dfm, RxResult::Ok, fixOf("D7", 9000.0f, 5.0f));
    for (int i = 0; i < 7; ++i) {
        expect(rig.rx.step() == StepResult::Window);
    }
    expect(rig.seen.frames.size() == 1 && rig.seen.frames[0].channel == 2);
    expect((rig.radio.tuned() == std::vector<std::uint32_t>{kF0, kF2, kF4, kF0, kF2, kF4, kF0}));
    expect(rig.seen.states.size() == 8 && rig.seen.windows == 7);
    for (const ReceiverState &st : rig.seen.states) {
        expect(st.channel >= 0);
    }
    const ChannelState &sw = rig.rx.sweepChannel();
    expect(!sw.visited && !sw.heard && sw.config.frequencyHz == 0);
    rig.rx.setChannels({});
    expect(rig.rx.step() == StepResult::Idle);
}

}  // namespace

// The first sonde heard is kept, at any altitude, in the list round and in the sweep.
void lockAnySonde() {
    ReceiverSettings s;
    s.lockAnySonde = true;
    {
        Rig rig(s);
        const ReceiverState &st = rig.rx.state();
        rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("H1", 18000.0f, 5.0f));  // high and rising
        rig.stepFrame();
        expect(st.mode == RxMode::Receive && st.tuning == Tuning::AutoLock && st.channel == 0 &&
               st.lockedId.view() == "H1");
        // On the ground it is kept for as long as it transmits.
        for (int i = 0; i < 60; ++i) {
            rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("H1", 90.0f, 0.0f, 0.0f));
            rig.stepFrame();
        }
        expect(st.tuning == Tuning::AutoLock);
        int steps = 0;
        while (st.tuning == Tuning::AutoLock && steps < 60) {
            rig.rx.step();
            ++steps;
        }
        expect(st.mode == RxMode::Scan && steps > 5 && steps < 60);  // silent: released
        // A frame without a position is a sonde too.
        while (st.channel != 0) {
            rig.rx.step();
        }
        rig.air(kF0, rig.decoders.rs41, RxResult::NoPosition, fixOf("H1", std::nullopt, std::nullopt));
        rig.stepFrame();
        expect(st.tuning == Tuning::AutoLock);
    }
    {
        // Back to the altitude rule while following a high sonde: it is let go at once.
        Rig rig(s);
        const ReceiverState &st = rig.rx.state();
        rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("H1", 18000.0f, 5.0f));
        rig.stepFrame();
        ReceiverSettings rule = s;
        rule.lockAnySonde = false;
        expect(rig.rx.setSettings(rule) && st.mode == RxMode::Scan && st.lockedId.empty());
        rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("H1", 18000.0f, 5.0f));
        rig.stepFrame();
        expect(st.mode == RxMode::Scan && st.channel == 2);
        // One that fits the new rule is locked again by its next frame, without retuning.
        Rig low(s);
        low.air(kF0, low.decoders.rs41, RxResult::Ok, fixOf("L1", 900.0f, -6.0f));
        low.stepFrame();
        const std::size_t tunes = low.radio.tuned().size();
        expect(low.rx.setSettings(rule));
        low.air(kF0, low.decoders.rs41, RxResult::Ok, fixOf("L1", 890.0f, -6.0f));
        low.stepFrame();
        expect(low.rx.state().tuning == Tuning::AutoLock && low.radio.tuned().size() == tunes);
        // A manual choice is not touched by the rule.
        expect(low.rx.apply(Command::Receive) && low.rx.setSettings(s) &&
               low.rx.state().tuning == Tuning::Manual);
    }
    {
        s.lockAltitudeM = 0.0f;  // belongs to the altitude rule only
        Rig rig(s);
        rig.air(kF0, rig.decoders.rs41, RxResult::Ok, fixOf("H2", 9000.0f, -3.0f));
        rig.stepFrame();
        expect(rig.rx.state().tuning == Tuning::AutoLock);
    }
    {
        ReceiverSettings sw = sweepSettings(kS0, kS0 + 5 * kStep);
        sw.lockAnySonde = true;
        Rig rig(sw);
        const ReceiverState &st = rig.rx.state();
        rig.air(kS0, rig.decoders.rs41, RxResult::Ok, fixOf("H3", 18000.0f, 5.0f));
        rig.stepFrame();
        expect(st.tuning == Tuning::AutoLock && st.channel == kSweepChannel && st.lockedId.view() == "H3");
    }
}

int main() {
    roundRobin();
    framesReportedOnce();
    lockRule();
    lockAndLoss();
    landedAndRelaunch();
    manualPrecedence();
    thresholdZeroAndIdleReturn();
    acquireTypes();
    radioFaultAndEmptyList();
    channelListReplaced();
    heardTableBounded();
    spectrumSweep();
    sweepWalk();
    sweepTypes();
    sweepOnly();
    sweepFrame();
    sweepLockAndRelease();
    sweepHold();
    sweepSettingsChange();
    sweepDisabled();
    lockAnySonde();
    std::printf("CUFSonde receiver controller and spectrum: all %d checks passed\n", checks);
    return 0;
}
