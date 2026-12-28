// SPDX-License-Identifier: GPL-3.0-or-later
// RxSession: carries out a decoder's ReceivePlan on a Radio. This is the only place where
// decoder and radio meet; see decoder.hpp for the contract it implements.
#pragma once

#include <cstdint>

#include "cuf/clock.hpp"
#include "cuf/decoder.hpp"
#include "cuf/radio.hpp"
#include "cuf/sonde.hpp"

namespace cuf {

class RxSession {
public:
    // How long to sleep when the radio has no bytes waiting (rdz used 2 ms).
    static constexpr std::uint32_t kIdleSleepMs = 2;

    RxSession(Radio &radio, Decoder &decoder, Clock &clock);

    // Tunes to the channel and prepares reception: runs the plan's acquire step if any,
    // applies the main profile and, for continuous profiles, starts the stream. Does not
    // call decoder.reset(); the caller does that when the channel or sonde changes.
    //   Ok       ready, call receive()
    //   Timeout  acquire step saw no preamble: nothing on this channel right now
    //   Error    the radio refused the profile or frequency (see lastRadioStatus())
    RxResult open(std::uint32_t frequencyHz);

    // Runs one receive window and returns the decoder's verdict. Requires a successful
    // open(). Returns Error without touching the decoder if the session is not open.
    RxResult receive();

    // Puts the radio in standby. open() may be called again.
    void close();

    bool isOpen() const { return open_; }
    RadioStatus lastRadioStatus() const { return radioStatus_; }

    // Metadata sampled most recently (acquire step or latest chunk read).
    const RxMeta &meta() const { return meta_; }

    // Number of times the radio reported lost bytes since open().
    std::uint32_t overruns() const { return overruns_; }

private:
    bool check(RadioStatus status);
    void sample();

    Radio &radio_;
    Decoder &decoder_;
    Clock &clock_;
    ReceivePlan plan_{};
    RxMeta meta_{};
    RadioStatus radioStatus_ = RadioStatus::Ok;
    std::uint32_t overruns_ = 0;
    bool open_ = false;
};

}  // namespace cuf
