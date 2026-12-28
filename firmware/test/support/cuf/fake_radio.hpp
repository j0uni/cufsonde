// SPDX-License-Identifier: GPL-3.0-or-later
// Host-only Radio for decoder, session and scanner tests. Not part of the firmware build.
//
// - Records every call in `calls` (with the profile, frequency or offset it carried).
// - Replays scripted receptions: each startReceive() takes the next one queued with
//   queueReception(); with none queued the channel is silent. A reception is the byte stream
//   that follows the sync word, plus what the radio would report meanwhile. read() hands the
//   bytes out in pieces of `maxChunk`; with frameLength > 0 only that many bytes of the
//   reception are delivered and RxStatus::frameComplete is set when they have been received.
// - scanRssi() returns `spectrum(hz)` if set, else `noiseFloorDbm`.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "cuf/radio.hpp"

namespace cuf {

class FakeRadio : public Radio {
public:
    enum class Op {
        Configure,
        SetFrequency,
        StartReceive,
        Standby,
        SetAfcOffset,
        ScanBegin,
        ScanRssi,
        ScanEnd,
    };

    struct Call {
        Op op;
        RadioProfile profile{};       // Configure
        std::uint32_t hz = 0;         // SetFrequency, ScanRssi; ScanBegin: bandwidth
        std::int32_t offsetHz = 0;    // SetAfcOffset
        std::uint16_t samples = 0;    // ScanBegin
    };

    struct Reception {
        std::vector<std::uint8_t> bytes;     // delivered after the sync word
        bool preamble = true;                // RxStatus::preambleDetected while it is current
        float rssiDbm = -90.0f;
        std::optional<std::int32_t> afcHz = 0;
        std::optional<std::int32_t> feiHz = 0;
    };

    // --- test set-up -------------------------------------------------------------------
    RadioCaps caps{.continuousStream = true,
                   .maxFrameLength = 2047,
                   .preambleDetector = true,
                   .automaticAfc = true,
                   .afcReadout = true};
    std::size_t maxChunk = 16;                   // most bytes one read() returns
    float noiseFloorDbm = -120.0f;               // RSSI when nothing is being received
    std::function<float(std::uint32_t)> spectrum;
    RadioStatus configureResult = RadioStatus::Ok;  // returned by configure()
    RadioStatus frequencyResult = RadioStatus::Ok;  // returned by setFrequency()

    void queueReception(Reception r) { queue_.push_back(std::move(r)); }
    void queueBytes(std::vector<std::uint8_t> bytes) {
        queueReception(Reception{.bytes = std::move(bytes)});
    }
    // The next status() reports an overrun once.
    void injectOverrun() { overrun_ = true; }

    // --- what happened ------------------------------------------------------------------
    std::vector<Call> calls;

    std::size_t count(Op op) const {
        return static_cast<std::size_t>(
            std::count_if(calls.begin(), calls.end(), [op](const Call &c) { return c.op == op; }));
    }
    // Profiles in the order they were configured.
    std::vector<RadioProfile> profiles() const {
        std::vector<RadioProfile> out;
        for (const Call &c : calls) {
            if (c.op == Op::Configure) {
                out.push_back(c.profile);
            }
        }
        return out;
    }
    const RadioProfile &profile() const { return profile_; }
    std::uint32_t frequencyHz() const { return frequencyHz_; }
    std::int32_t afcOffsetHz() const { return afcOffsetHz_; }
    bool receiving() const { return receiving_; }
    std::size_t pendingReceptions() const { return queue_.size(); }

    // --- Radio --------------------------------------------------------------------------
    RadioCaps capabilities() const override { return caps; }

    RadioStatus configure(const RadioProfile &profile) override {
        calls.push_back(Call{.op = Op::Configure, .profile = profile});
        if (configureResult != RadioStatus::Ok) {
            return configureResult;
        }
        if (!isValid(profile)) {
            return RadioStatus::InvalidArgument;
        }
        if ((profile.frameLength == 0 && !caps.continuousStream) ||
            profile.frameLength > caps.maxFrameLength ||
            (profile.afc == AfcMode::Auto && !caps.automaticAfc)) {
            return RadioStatus::Unsupported;
        }
        profile_ = profile;
        receiving_ = false;
        current_.reset();
        return RadioStatus::Ok;
    }

    RadioStatus setFrequency(std::uint32_t hz) override {
        calls.push_back(Call{.op = Op::SetFrequency, .hz = hz});
        if (frequencyResult != RadioStatus::Ok) {
            return frequencyResult;
        }
        frequencyHz_ = hz;
        return RadioStatus::Ok;
    }

    RadioStatus startReceive() override {
        calls.push_back(Call{.op = Op::StartReceive});
        receiving_ = true;
        delivered_ = 0;
        current_.reset();
        if (!queue_.empty()) {
            current_ = std::make_unique<Reception>(std::move(queue_.front()));
            queue_.pop_front();
            if (profile_.frameLength != 0 && current_->bytes.size() > profile_.frameLength) {
                current_->bytes.resize(profile_.frameLength);
            }
        }
        return RadioStatus::Ok;
    }

    void standby() override {
        calls.push_back(Call{.op = Op::Standby});
        receiving_ = false;
        current_.reset();
    }

    std::size_t read(std::span<std::uint8_t> out) override {
        if (!receiving_ || !current_) {
            return 0;
        }
        const std::size_t left = current_->bytes.size() - delivered_;
        const std::size_t n = std::min({left, out.size(), maxChunk});
        std::copy_n(current_->bytes.begin() + static_cast<std::ptrdiff_t>(delivered_), n,
                    out.begin());
        delivered_ += n;
        return n;
    }

    RxStatus status() override {
        RxStatus s;
        s.preambleDetected = receiving_ && current_ && current_->preamble;
        s.frameComplete = receiving_ && current_ && profile_.frameLength != 0 &&
                          current_->bytes.size() == profile_.frameLength;
        s.overrun = overrun_;
        overrun_ = false;
        return s;
    }

    float rssiDbm() override { return current_ ? current_->rssiDbm : noiseFloorDbm; }

    std::optional<std::int32_t> afcHz() override {
        if (!caps.afcReadout) {
            return std::nullopt;
        }
        return current_ ? current_->afcHz : std::optional<std::int32_t>(afcOffsetHz_);
    }

    std::optional<std::int32_t> feiHz() override {
        if (!caps.afcReadout) {
            return std::nullopt;
        }
        return current_ ? current_->feiHz : std::optional<std::int32_t>(0);
    }

    RadioStatus setAfcOffset(std::int32_t hz) override {
        calls.push_back(Call{.op = Op::SetAfcOffset, .offsetHz = hz});
        afcOffsetHz_ = hz;
        return RadioStatus::Ok;
    }

    RadioStatus scanBegin(std::uint32_t rxBandwidthHz, std::uint16_t averageSamples) override {
        calls.push_back(Call{.op = Op::ScanBegin, .hz = rxBandwidthHz, .samples = averageSamples});
        receiving_ = false;
        current_.reset();
        scanning_ = true;
        return RadioStatus::Ok;
    }

    float scanRssi(std::uint32_t hz) override {
        calls.push_back(Call{.op = Op::ScanRssi, .hz = hz});
        if (!scanning_) {
            return noiseFloorDbm;
        }
        return spectrum ? spectrum(hz) : noiseFloorDbm;
    }

    void scanEnd() override {
        calls.push_back(Call{.op = Op::ScanEnd});
        scanning_ = false;
    }

private:
    std::deque<Reception> queue_;
    std::unique_ptr<Reception> current_;  // GCC warns about an optional here without cause
    std::size_t delivered_ = 0;
    RadioProfile profile_{};
    std::uint32_t frequencyHz_ = 0;
    std::int32_t afcOffsetHz_ = 0;
    bool receiving_ = false;
    bool scanning_ = false;
    bool overrun_ = false;
};

}  // namespace cuf
