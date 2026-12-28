// SPDX-License-Identifier: GPL-3.0-or-later
// FakeRadio behaviour, and RxSession carrying out receive plans on it with a toy decoder:
// framed reception (RS41 style), continuous stream with software header (DFM/RS92 style) and
// the two-step acquire-then-hold plan (M10/M20 style).
#include "cuf/fake_clock.hpp"
#include "cuf/fake_radio.hpp"
#include "cuf/rx_session.hpp"

#include <cassert>
#include <cstdio>
#include <vector>

using namespace cuf;

namespace {

int checks = 0;

void expect(bool ok) {
    ++checks;
    assert(ok);
}

// Toy protocol: header byte 0x7E, then `payload` bytes whose sum must be even.
class ToyDecoder : public Decoder {
public:
    explicit ToyDecoder(ReceivePlan plan, std::size_t payload = 4)
        : plan_(plan), payload_(payload) {}

    int resets = 0;
    int begins = 0;
    std::size_t fed = 0;

    SondeType type() const override { return SondeType::M10M20; }
    ReceivePlan plan() const override { return plan_; }

    void reset() override {
        ++resets;
        fix_ = SondeFix{};
        inFrame_ = false;
    }

    void begin() override {
        ++begins;
        headerSeen_ = false;
        if (plan_.profile.frameLength != 0) {
            inFrame_ = true;  // the radio's sync word was the header
            got_.clear();
        }
    }

    FeedStatus feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) override {
        FeedStatus result = FeedStatus::More;
        for (const std::uint8_t b : bytes) {
            ++fed;
            if (!inFrame_) {
                if (b == 0x7E) {
                    inFrame_ = true;
                    headerSeen_ = true;
                    got_.clear();
                    meta_ = meta;
                    if (result == FeedStatus::More) {
                        result = FeedStatus::Header;
                    }
                }
                continue;
            }
            if (got_.empty() && plan_.profile.frameLength != 0) {
                headerSeen_ = true;
                meta_ = meta;
                if (result == FeedStatus::More) {
                    result = FeedStatus::Header;
                }
            }
            got_.push_back(b);
            if (got_.size() == payload_) {
                inFrame_ = false;
                done_ = got_;  // the rest of the chunk may already start the next frame
                result = FeedStatus::FrameReady;
            }
        }
        return result;
    }

    RxResult end(WindowEnd reason) override {
        if (reason == WindowEnd::Timeout) {
            return headerSeen_ ? RxResult::Error : RxResult::Timeout;
        }
        unsigned sum = 0;
        for (const std::uint8_t b : done_) {
            sum += b;
        }
        if (sum % 2 != 0) {
            return RxResult::Error;
        }
        fix_.type = SondeType::M10;
        fix_.frame = fix_.frame.value_or(0) + 1;
        fix_.altitudeM = static_cast<float>(done_[0]);
        return RxResult::NoPosition;
    }

    const SondeFix &fix() const override { return fix_; }
    const RxMeta &frameMeta() const override { return meta_; }

private:
    ReceivePlan plan_;
    std::size_t payload_;
    SondeFix fix_;
    RxMeta meta_;
    std::vector<std::uint8_t> got_;   // frame being collected
    std::vector<std::uint8_t> done_;  // last complete frame, decoded in end()
    bool inFrame_ = false;
    bool headerSeen_ = false;
};

RadioProfile continuousProfile() {
    RadioProfile p;
    p.bitRate = 9600;
    p.rxBandwidthHz = 12500;
    p.afcBandwidthHz = 20800;
    p.sync = SyncWord{0x66};
    p.preamblePattern = PreamblePattern::ZeroOne;
    p.afc = AfcMode::Hold;
    p.frameLength = 0;
    p.rssiAverageSamples = 8;
    return p;
}

RadioProfile framedProfile() {
    RadioProfile p;
    p.bitRate = 4800;
    p.rxBandwidthHz = 6300;
    p.afcBandwidthHz = 12500;
    p.sync = SyncWord{0x08, 0x6D, 0x53, 0x88, 0x44, 0x69, 0x48, 0x1F};
    p.preamble = PreambleDetector{.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 8};
    p.afc = AfcMode::Auto;
    p.autoGain = true;
    p.frameLength = 4;
    return p;
}

void profileValidation() {
    expect(isValid(continuousProfile()));
    expect(isValid(framedProfile()));
    RadioProfile p = continuousProfile();
    p.sync = SyncWord{};
    expect(!isValid(p));  // no sync word
    p = continuousProfile();
    p.afc = AfcMode::Auto;
    expect(!isValid(p));  // automatic AFC needs the preamble detector
    p = continuousProfile();
    p.rssiAverageSamples = 12;
    expect(!isValid(p));
    expect(SyncWord({0x66, 0x65}).length == 2 && SyncWord({0x66, 0x65}).bytes[1] == 0x65);
    expect(continuousProfile() == continuousProfile() && !(continuousProfile() == framedProfile()));
}

void fakeRadioAlone() {
    FakeRadio radio;
    radio.maxChunk = 3;
    std::uint8_t buf[8];

    expect(radio.configure(framedProfile()) == RadioStatus::Ok);
    expect(radio.setFrequency(403000000) == RadioStatus::Ok && radio.frequencyHz() == 403000000);
    expect(radio.read(buf) == 0);  // not receiving
    radio.queueReception({.bytes = {1, 2, 3, 4, 5, 6}, .rssiDbm = -75.5f, .afcHz = -900});
    expect(radio.rssiDbm() == -120.0f);
    expect(radio.startReceive() == RadioStatus::Ok && radio.receiving());
    expect(radio.rssiDbm() == -75.5f && radio.afcHz() == -900);
    expect(radio.status().preambleDetected && radio.status().frameComplete);
    expect(radio.read(buf) == 3 && buf[0] == 1 && buf[2] == 3);
    expect(radio.read(buf) == 1 && buf[0] == 4);  // cut at frameLength 4
    expect(radio.read(buf) == 0);
    radio.injectOverrun();
    expect(radio.status().overrun && !radio.status().overrun);
    expect(radio.startReceive() == RadioStatus::Ok);  // nothing queued: silence
    expect(radio.read(buf) == 0 && !radio.status().preambleDetected);
    radio.standby();
    expect(!radio.receiving());

    expect(radio.count(FakeRadio::Op::StartReceive) == 2 && radio.calls.back().op == FakeRadio::Op::Standby);
    expect(radio.calls[0].op == FakeRadio::Op::Configure && radio.calls[0].profile == framedProfile());

    // Capabilities are enforced.
    radio.caps.continuousStream = false;
    expect(radio.configure(continuousProfile()) == RadioStatus::Unsupported);
    radio.caps.maxFrameLength = 255;
    RadioProfile big = framedProfile();
    big.frameLength = 312;
    expect(radio.configure(big) == RadioStatus::Unsupported);
    radio.caps.afcReadout = false;
    expect(!radio.afcHz().has_value() && !radio.feiHz().has_value());

    // Stepped scan.
    radio.spectrum = [](std::uint32_t hz) { return hz == 403000000 ? -70.0f : -115.0f; };
    expect(radio.scanBegin(10000, 16) == RadioStatus::Ok);
    float peak = -200.0f;
    std::uint32_t peakHz = 0;
    for (std::uint32_t hz = 402950000; hz <= 403050000; hz += 10000) {
        const float level = radio.scanRssi(hz);
        if (level > peak) {
            peak = level;
            peakHz = hz;
        }
    }
    radio.scanEnd();
    expect(peakHz == 403000000 && peak == -70.0f);
    expect(radio.count(FakeRadio::Op::ScanRssi) == 11);
}

void framedSession() {
    FakeRadio radio;
    FakeClock clock;
    ToyDecoder decoder({.profile = framedProfile(), .acquire = std::nullopt, .windowMs = 1000});
    RxSession session(radio, decoder, clock);

    expect(session.receive() == RxResult::Error && decoder.begins == 0);  // not open
    expect(session.open(403000000) == RxResult::Ok);
    expect(radio.frequencyHz() == 403000000 && radio.profile() == framedProfile());
    expect(radio.count(FakeRadio::Op::StartReceive) == 0);  // framed: armed per window
    expect(radio.count(FakeRadio::Op::SetAfcOffset) == 0);  // automatic AFC: nothing held

    radio.queueReception({.bytes = {10, 2, 4, 6, 99}, .rssiDbm = -80.0f, .afcHz = 2500});
    expect(session.receive() == RxResult::NoPosition);
    expect(decoder.fix().altitudeM == 10.0f && decoder.fix().frame == 1u);
    expect(decoder.fed == 4);  // byte 5 is beyond frameLength
    expect(decoder.frameMeta().frequencyHz == 403000000 && decoder.frameMeta().rssiDbm == -80.0f &&
           decoder.frameMeta().afcHz == 2500);

    radio.queueBytes({1, 2, 4, 6});  // odd sum: bad frame
    expect(session.receive() == RxResult::Error);

    const std::uint32_t before = clock.nowMs();
    expect(session.receive() == RxResult::Timeout);  // silence
    expect(clock.nowMs() - before >= 1000 && clock.nowMs() - before < 1010);
    expect(!radio.receiving());  // standby after each framed window
    expect(decoder.resets == 0 && decoder.begins == 3);

    // A frame that starts but never completes is an error, and its header extends the window.
    radio.queueBytes({8, 8});
    const std::uint32_t t0 = clock.nowMs();
    expect(session.receive() == RxResult::Error);
    expect(clock.nowMs() - t0 >= 1000);

    session.close();
    expect(!session.isOpen());

    // The radio refusing a profile is reported, not hidden.
    radio.configureResult = RadioStatus::HardwareError;
    expect(session.open(403000000) == RxResult::Error &&
           session.lastRadioStatus() == RadioStatus::HardwareError && !session.isOpen());
}

void continuousSession() {
    FakeRadio radio;
    FakeClock clock;
    radio.maxChunk = 5;
    ToyDecoder decoder({.profile = continuousProfile(), .acquire = std::nullopt, .windowMs = 1100});
    RxSession session(radio, decoder, clock);

    radio.setAfcOffset(777);  // left over from another channel
    // One endless stream: noise, frame A, noise, frame B split across windows, half a frame.
    radio.queueBytes({0, 1, 0x7E, 20, 2, 2, 2, 3, 3, 0x7E, 30, 4, 4, 4, 9, 0x7E, 5});
    expect(session.open(402500000) == RxResult::Ok);
    expect(radio.afcOffsetHz() == 0);                        // stale offset cleared
    expect(radio.count(FakeRadio::Op::StartReceive) == 1);  // stream started in open()

    expect(session.receive() == RxResult::NoPosition && decoder.fix().altitudeM == 20.0f);
    expect(session.receive() == RxResult::NoPosition && decoder.fix().altitudeM == 30.0f);
    expect(decoder.fix().frame == 2u);
    radio.injectOverrun();
    expect(session.receive() == RxResult::Error);  // header seen, frame never finished
    expect(session.overruns() == 1);
    expect(session.receive() == RxResult::Timeout);
    expect(radio.count(FakeRadio::Op::StartReceive) == 1);  // never restarted
    expect(radio.receiving());                               // stream stays on between windows
    session.close();
    expect(!radio.receiving());

    // A radio without continuous streams refuses the plan.
    radio.caps.continuousStream = false;
    expect(session.open(402500000) == RxResult::Error &&
           session.lastRadioStatus() == RadioStatus::Unsupported);
}

void acquireThenHold() {
    RadioProfile acquire = continuousProfile();
    acquire.bitRate = 4800;
    acquire.preamble = PreambleDetector{.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 10};
    acquire.afc = AfcMode::Auto;
    acquire.autoGain = true;
    const ReceivePlan plan{.profile = continuousProfile(),
                           .acquire = AcquireStep{.profile = acquire, .timeoutMs = 1000},
                           .windowMs = 1100};

    {
        FakeRadio radio;
        FakeClock clock;
        ToyDecoder decoder(plan);
        RxSession session(radio, decoder, clock);
        // 1st startReceive: preamble only, AFC measured. 2nd: the data stream.
        radio.queueReception({.bytes = {}, .preamble = true, .rssiDbm = -95.0f, .afcHz = -3400});
        radio.queueBytes({0x7E, 40, 2, 2, 2});
        expect(session.open(405900000) == RxResult::Ok);
        const auto profiles = radio.profiles();
        expect(profiles.size() == 2 && profiles[0].bitRate == 4800 &&
               profiles[0].afc == AfcMode::Auto && profiles[1].bitRate == 9600 &&
               profiles[1].afc == AfcMode::Hold);
        expect(radio.afcOffsetHz() == -3400);  // measured value handed over
        expect(session.meta().afcHz == -3400 && session.meta().rssiDbm == -95.0f);
        // Order: acquire configured before the main profile, offset set before the stream starts.
        std::size_t offsetAt = 0;
        std::size_t lastStartAt = 0;
        for (std::size_t i = 0; i < radio.calls.size(); ++i) {
            if (radio.calls[i].op == FakeRadio::Op::SetAfcOffset) {
                offsetAt = i;
            }
            if (radio.calls[i].op == FakeRadio::Op::StartReceive) {
                lastStartAt = i;
            }
        }
        expect(offsetAt != 0 && offsetAt < lastStartAt);
        expect(session.receive() == RxResult::NoPosition && decoder.fix().altitudeM == 40.0f);
    }
    {
        // No preamble within the timeout: fail fast, main reception is not started.
        FakeRadio radio;
        FakeClock clock;
        ToyDecoder decoder(plan);
        RxSession session(radio, decoder, clock);
        radio.queueReception({.bytes = {}, .preamble = false});
        expect(session.open(405900000) == RxResult::Timeout && !session.isOpen());
        expect(clock.nowMs() >= 1000 && clock.nowMs() < 1010);
        expect(radio.profiles().size() == 1 && !radio.receiving());
    }
    {
        // Radio without AFC (SX126x class): the step is skipped, offset 0 is held.
        FakeRadio radio;
        FakeClock clock;
        radio.caps.automaticAfc = false;
        radio.caps.afcReadout = false;
        ToyDecoder decoder(plan);
        RxSession session(radio, decoder, clock);
        radio.queueBytes({0x7E, 50, 2, 2, 2});
        expect(session.open(405900000) == RxResult::Ok);
        expect(radio.profiles().size() == 1 && radio.profiles()[0].bitRate == 9600);
        expect(radio.afcOffsetHz() == 0 && clock.nowMs() == 0);
        expect(session.receive() == RxResult::NoPosition && decoder.fix().altitudeM == 50.0f);
        expect(!decoder.frameMeta().afcHz.has_value());
    }
}

}  // namespace

int main() {
    profileValidation();
    fakeRadioAlone();
    framedSession();
    continuousSession();
    acquireThenHold();
    std::printf("CUFSonde radio interface and RxSession: all %d checks passed\n", checks);
    return 0;
}
