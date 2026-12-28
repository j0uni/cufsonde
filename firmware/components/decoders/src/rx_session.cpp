// SPDX-License-Identifier: GPL-3.0-or-later
// The receive loop follows the structure of the receive() functions of rdz_ttgo_sonde's
// decoders (poll the FIFO, restart the timeout on a header, stop on a complete frame) and the
// two-step M10/M20 set-up of M10M20::setup(); the code is new.
#include "cuf/rx_session.hpp"

#include <array>

namespace cuf {

RxSession::RxSession(Radio &radio, Decoder &decoder, Clock &clock)
    : radio_(radio), decoder_(decoder), clock_(clock) {}

bool RxSession::check(RadioStatus status) {
    radioStatus_ = status;
    return status == RadioStatus::Ok;
}

void RxSession::sample() {
    meta_.rssiDbm = radio_.rssiDbm();
    meta_.afcHz = radio_.afcHz();
}

RxResult RxSession::open(std::uint32_t frequencyHz) {
    close();
    plan_ = decoder_.plan();
    meta_ = RxMeta{};
    meta_.frequencyHz = frequencyHz;
    overruns_ = 0;

    if (!check(radio_.setFrequency(frequencyHz))) {
        return RxResult::Error;
    }

    // A held correction from another channel means nothing here.
    std::int32_t offsetHz = 0;
    const RadioCaps caps = radio_.capabilities();
    if (plan_.acquire && caps.automaticAfc && caps.afcReadout && caps.preambleDetector) {
        const AcquireStep &step = *plan_.acquire;
        if (!check(radio_.configure(step.profile)) || !check(radio_.startReceive())) {
            radio_.standby();
            return RxResult::Error;
        }
        const std::uint32_t start = clock_.nowMs();
        bool found = false;
        while (std::uint32_t(clock_.nowMs() - start) < step.timeoutMs) {
            if (radio_.status().preambleDetected) {
                found = true;
                break;
            }
            clock_.sleepMs(1);
        }
        if (found) {
            sample();
            offsetHz = meta_.afcHz.value_or(0);
        }
        radio_.standby();
        if (!found) {
            return RxResult::Timeout;
        }
    }

    if (!check(radio_.configure(plan_.profile))) {
        return RxResult::Error;
    }
    if (plan_.profile.afc == AfcMode::Hold && !check(radio_.setAfcOffset(offsetHz))) {
        return RxResult::Error;
    }
    if (plan_.profile.frameLength == 0 && !check(radio_.startReceive())) {
        return RxResult::Error;
    }
    open_ = true;
    return RxResult::Ok;
}

RxResult RxSession::receive() {
    if (!open_) {
        return RxResult::Error;
    }
    const bool framed = plan_.profile.frameLength != 0;
    if (framed && !check(radio_.startReceive())) {
        return RxResult::Error;
    }
    decoder_.begin();

    std::array<std::uint8_t, 64> chunk;
    std::uint32_t start = clock_.nowMs();
    WindowEnd reason = WindowEnd::Timeout;
    while (std::uint32_t(clock_.nowMs() - start) < plan_.windowMs) {
        const std::size_t n = radio_.read(chunk);
        if (radio_.status().overrun) {
            ++overruns_;
        }
        if (n == 0) {
            clock_.sleepMs(kIdleSleepMs);
            continue;
        }
        sample();
        const FeedStatus status =
            decoder_.feed(std::span<const std::uint8_t>(chunk.data(), n), meta_);
        if (status == FeedStatus::FrameReady) {
            reason = WindowEnd::FrameReady;
            break;
        }
        if (status == FeedStatus::Header) {
            start = clock_.nowMs();
        }
    }
    if (framed) {
        radio_.standby();
    }
    return decoder_.end(reason);
}

void RxSession::close() {
    if (open_) {
        radio_.standby();
        open_ = false;
    }
}

}  // namespace cuf
