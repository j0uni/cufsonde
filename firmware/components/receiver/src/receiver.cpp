// SPDX-License-Identifier: GPL-3.0-or-later
// Receiver controller. New code; the behaviour is that of the CUFSonde fork of
// rdz_ttgo_sonde (RX_FSK/src/Sonde.cpp `Sonde::receive()`, `nextRxSonde()`, the RX task and
// `loopSpectrum()` in RX_FSK.ino; Hansi Reiser DL9RDZ and contributors, plus the fork's
// scan-lock integration), with these differences on purpose:
//
// - Screens do not define the behaviour any more. In rdz the "Scanner" screen jumped to the
//   receive screen on any signal when auto-lock was off; here Scan with auto-lock off simply
//   keeps going round and every decoded frame is reported.
// - A decoded frame is handed to the observer inside step(), before the radio is retuned;
//   the fork needed a 3 s hand-off flag between two tasks for that.
// - "Previous channel" works (rdz: "previous not supported, advancing to next").
// - The explicit-frequency slot is separate from the list (rdz used the last list entry).
// - Command "receive" while locked keeps the locked channel as a manual one (rdz: key 1
//   short on the receive screen always went to the next channel; that is still what it does
//   when the receiver is already in manual Receive).
// - A decoder holds the state of one sonde and is shared by all channels of its type, so it
//   is reset when the scan moves to another channel. What was decoded on a channel is kept
//   in its ChannelState, but multi-frame knowledge (RS41 calibration rows, DFM cycles) starts
//   again at every visit. rdz kept one SondeInfo per channel inside the decoders' reach.
// - The sweep slot (kSweepChannel) is new: rdz had nothing that listened off the list.
//   "receive" (hold) on it keeps kSweepChannel as a manual channel at that frequency and type;
//   the free slot is left alone.
#include "cuf/receiver.hpp"

#include <cmath>
#include <limits>

namespace cuf {

namespace {

bool sameChannel(const Channel &a, const Channel &b) {
    return a.frequencyHz == b.frequencyHz && a.type == b.type;
}

bool decoded(RxResult r) {
    return r == RxResult::Ok || r == RxResult::NoPosition;
}

// Id the scan policy follows: the APRS-style id as in the fork, the serial if a decoder
// gives no id.
const char *policyId(const SondeFix &fix) {
    return fix.id.empty() ? fix.serial.c_str() : fix.id.c_str();
}

}  // namespace

Receiver::Receiver(Radio &radio, Clock &clock, DecoderProvider &decoders,
                   const ReceiverSettings &settings)
    : radio_(radio), clock_(clock), decoders_(decoders),
      settings_(isValid(settings) ? settings : ReceiverSettings{}) {
    modeSinceMs_ = clock_.nowMs();
    state_.sinceMs = modeSinceMs_;
}

Decoder *Receiver::decoderOf(SondeType type) {
    Decoder *d = decoders_.decoderFor(type);
    if (!d && (type == SondeType::M10 || type == SondeType::M20)) {
        d = decoders_.decoderFor(SondeType::M10M20);
    }
    return d;
}

ChannelState &Receiver::slot(int channel) {
    return channel == kFreeChannel    ? free_
           : channel == kSweepChannel ? sweep_
                                      : channels_[static_cast<std::size_t>(channel)];
}

// Part of the round: active and decodable. Reports an active channel without a decoder once.
bool Receiver::usable(int channel) {
    if (channel < 0 || static_cast<std::size_t>(channel) >= channels_.size()) {
        return false;
    }
    ChannelState &cs = channels_[static_cast<std::size_t>(channel)];
    if (!cs.config.active) {
        return false;
    }
    if (decoderOf(cs.config.type)) {
        return true;
    }
    if (!cs.noDecoder) {
        cs.noDecoder = true;
        if (observer_) {
            observer_->onChannelSkipped(channel, cs.config);
        }
    }
    return false;
}

// The next usable channel after `from` in the given direction, wrapping round and ending at
// `from` itself. kNoChannel if there is none.
int Receiver::nextUsable(int from, int direction) {
    const int n = static_cast<int>(channels_.size());
    if (n == 0) {
        return kNoChannel;
    }
    const int base = (from >= 0 && from < n) ? from : (direction > 0 ? -1 : n);
    for (int i = 1; i <= n; ++i) {
        const int index = (((base + direction * i) % n) + n) % n;
        if (usable(index)) {
            return index;
        }
    }
    return kNoChannel;
}

void Receiver::closeSession() {
    if (session_) {
        session_->close();
        session_.reset();
    }
}

void Receiver::standby() {
    closeSession();
}

void Receiver::tune(int channel) {
    if (channel == current_) {
        return;
    }
    closeSession();
    current_ = channel;
    needReset_ = true;
}

// Moves the sweep slot to the next frequency and type worth a window and makes it the current
// channel. False (nothing changed): none of its types can be decoded.
bool Receiver::tuneSweep() {
    const SweepScan &s = settings_.sweepScan;
    const std::uint32_t types = static_cast<std::uint32_t>(s.typeCount);
    const std::uint32_t total = ((s.endHz - s.startHz) / s.stepHz + 1) * types;
    for (std::uint32_t i = 0; i < total; ++i) {
        const std::uint32_t at = (sweepCursor_ + i) % total;
        const std::uint32_t typeIndex = at % types;
        const SondeType type = s.types[typeIndex];
        const Decoder *decoder = decoderOf(type);
        if (!decoder) {
            continue;
        }
        bool twice = false;  // e.g. M10 and M20 listed: one decoder, one window
        for (std::uint32_t k = 0; k < typeIndex; ++k) {
            twice = twice || decoderOf(s.types[k]) == decoder;
        }
        const std::uint32_t hz = s.startHz + (at / types) * s.stepHz;
        if (twice) {
            continue;
        }
        sweepCursor_ = (at + 1) % total;
        const bool moved = sweep_.config.frequencyHz != hz || sweep_.config.type != type;
        if (moved || current_ != kSweepChannel) {
            closeSession();
            needReset_ = true;
        }
        if (moved) {
            Channel next;
            next.frequencyHz = hz;
            next.type = type;
            next.active = true;
            sweep_.config = next;
            sweep_.lastResult = RxResult::Unknown;
            sweep_.rssiDbm.reset();
            sweep_.visited = false;
            sweep_.consecutiveTimeouts = 0;
            sweep_.radioStatus = RadioStatus::Ok;
        }
        current_ = kSweepChannel;
        return true;
    }
    return false;
}

// Scan: chooses the slot after a window on `from`: the next step of the sweep or the next
// channel of the list, never both.
void Receiver::scanOn(int from) {
    if (!settings_.sweepScan.enabled) {
        tune(nextUsable(from, +1));
    } else if (!tuneSweep()) {
        tune(kNoChannel);
    }
}

void Receiver::enter(RxMode mode, Tuning tuning) {
    if (state_.mode != mode || state_.tuning != tuning) {
        modeSinceMs_ = clock_.nowMs();
        state_.sinceMs = modeSinceMs_;
    }
    state_.mode = mode;
    state_.tuning = tuning;
    if (tuning != Tuning::AutoLock) {
        state_.lockedId.clear();
    }
    timeManual();
}

void Receiver::timeManual() {
    if (state_.tuning == Tuning::Manual && settings_.manualLockMs > 0) {
        state_.releaseMs = manualSinceMs_ + settings_.manualLockMs;
    } else {
        state_.releaseMs.reset();
    }
}

void Receiver::publishState() {
    state_.channel = current_;
    if (current_ == kNoChannel) {
        state_.frequencyHz = 0;
    } else {
        const Channel &c = slot(current_).config;
        state_.frequencyHz = c.frequencyHz;
        state_.type = c.type;
    }
    const bool same = everPublished_ && state_.mode == published_.mode &&
                      state_.tuning == published_.tuning &&
                      state_.channel == published_.channel &&
                      state_.frequencyHz == published_.frequencyHz &&
                      state_.type == published_.type &&
                      state_.radioStatus == published_.radioStatus &&
                      state_.releaseMs == published_.releaseMs &&
                      state_.lockedId.view() == published_.lockedId.view();
    if (same) {
        return;
    }
    ++state_.sequence;
    published_ = state_;
    everPublished_ = true;
    if (observer_) {
        observer_->onState(state_);
    }
}

std::size_t Receiver::setChannels(std::span<const Channel> list) {
    const std::size_t n = list.size() < kMaxChannels ? list.size() : kMaxChannels;
    std::vector<ChannelState> next(n);
    int mapped = kNoChannel;
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t k = 0; k < channels_.size(); ++k) {
            if (sameChannel(channels_[k].config, list[i])) {
                next[i] = channels_[k];
                if (mapped == kNoChannel && current_ == static_cast<int>(k)) {
                    mapped = static_cast<int>(i);
                }
                break;
            }
        }
        next[i].config = list[i];
        next[i].noDecoder = false;
    }
    const bool onList = current_ >= 0;
    if (onList && mapped == kNoChannel && state_.tuning == Tuning::Manual) {
        // Chosen by hand and no longer listed (a SondeHub frequency that expired): the choice
        // stays for its time, on the free slot. The open session is on that frequency already.
        free_ = channels_[static_cast<std::size_t>(current_)];
        current_ = kFreeChannel;
    }
    channels_ = std::move(next);
    if (onList && current_ != kFreeChannel) {
        if (mapped != kNoChannel) {
            current_ = mapped;  // same frequency and type: the open session stays valid
        } else {
            closeSession();
            current_ = kNoChannel;
            needReset_ = true;
            if (state_.mode == RxMode::Receive) {
                policy_.clear();
                enter(RxMode::Scan, Tuning::None);
            }
        }
    }
    return n;
}

bool Receiver::setSettings(const ReceiverSettings &settings) {
    if (!isValid(settings)) {
        return false;
    }
    const bool sweepChanged = !(settings.sweepScan == settings_.sweepScan);
    const bool ruleChanged = settings.lockAnySonde != settings_.lockAnySonde;
    settings_ = settings;
    timeManual();
    if (ruleChanged && state_.tuning == Tuning::AutoLock) {
        policy_.clear();
        enter(RxMode::Scan, Tuning::None);  // the channel stays; its next frame is judged anew
    }
    if (sweepChanged) {
        sweepCursor_ = 0;
        if (!(current_ == kSweepChannel && state_.mode == RxMode::Receive)) {
            if (current_ == kSweepChannel) {
                closeSession();
                current_ = kNoChannel;
                needReset_ = true;
            }
            sweep_ = ChannelState{};
        }
    }
    return true;
}

bool Receiver::apply(const ReceiverCommand &command) {
    using Kind = ReceiverCommand::Kind;
    int target = current_;
    switch (command.kind) {
    case Kind::None:
        return false;
    case Kind::Scan:
        policy_.clear();
        enter(RxMode::Scan, Tuning::None);
        return true;
    case Kind::Spectrum:
        policy_.clear();
        closeSession();
        enter(RxMode::Spectrum, Tuning::None);
        return true;
    case Kind::Receive:
        if (state_.mode == RxMode::Receive && state_.tuning == Tuning::Manual) {
            target = nextUsable(current_, +1);
        } else if (current_ == kNoChannel ||
                   (current_ < 0 && !decoderOf(slot(current_).config.type))) {
            target = nextUsable(kNoChannel, +1);
        }
        break;
    case Kind::NextChannel:
        target = nextUsable(current_, +1);
        break;
    case Kind::PreviousChannel:
        target = nextUsable(current_, -1);
        break;
    case Kind::ReceiveChannel:
        if (command.channel < 0 ||
            static_cast<std::size_t>(command.channel) >= channels_.size() ||
            !decoderOf(channels_[static_cast<std::size_t>(command.channel)].config.type)) {
            return false;
        }
        target = command.channel;
        break;
    case Kind::ReceiveFrequency: {
        if (command.frequencyHz == 0 || !decoderOf(command.type)) {
            return false;
        }
        Channel wanted;
        wanted.frequencyHz = command.frequencyHz;
        wanted.type = command.type;
        wanted.active = true;
        target = kFreeChannel;
        for (std::size_t i = 0; i < channels_.size() && target == kFreeChannel; ++i) {
            if (sameChannel(channels_[i].config, wanted)) target = static_cast<int>(i);
        }
        if (target != kFreeChannel) break;  // keeps its number and launch site
        if (!sameChannel(free_.config, wanted)) {
            free_ = ChannelState{};
            free_.config = wanted;
            if (current_ == kFreeChannel) {
                closeSession();
                needReset_ = true;
            }
        }
        break;
    }
    }
    if (target == kNoChannel) {
        return false;
    }
    policy_.clear();
    tune(target);
    manualSinceMs_ = clock_.nowMs();
    enter(RxMode::Receive, Tuning::Manual);
    return true;
}

StepResult Receiver::step() {
    if (state_.mode == RxMode::Spectrum) {
        return sweep();
    }
    if (state_.mode == RxMode::Scan) {
        if (settings_.sweepScan.enabled) {
            if ((current_ != kSweepChannel || !decoderOf(sweep_.config.type)) && !tuneSweep()) {
                tune(kNoChannel);
            }
        } else if (!usable(current_)) {
            tune(nextUsable(current_, +1));
        }
    } else if (current_ == kNoChannel || !decoderOf(slot(current_).config.type)) {
        // Cannot happen through apply(); a provider that lost a decoder ends up here.
        policy_.clear();
        enter(RxMode::Scan, Tuning::None);
        tune(nextUsable(current_, +1));
    }
    if (current_ == kNoChannel) {
        publishState();
        clock_.sleepMs(kIdleSleepMs);
        return StepResult::Idle;
    }
    publishState();
    return window();
}

StepResult Receiver::window() {
    const int channel = current_;
    ChannelState &cs = slot(channel);
    Decoder &decoder = *decoderOf(cs.config.type);

    // One receive window; opening the session first if the channel is new.
    RxResult result;
    bool fault = false;
    if (!session_) {
        session_.emplace(radio_, decoder, clock_);
        if (needReset_) {
            decoder.reset();
            needReset_ = false;
        }
        planHasAcquire_ = decoder.plan().acquire.has_value();
        result = session_->open(cs.config.frequencyHz);
        if (result == RxResult::Ok) {
            result = session_->receive();
        } else if (result == RxResult::Error) {
            fault = true;
        }
    } else {
        result = session_->receive();
    }
    const RadioStatus radioStatus = session_->lastRadioStatus();
    if (radioStatus != RadioStatus::Ok) {
        fault = true;
        result = RxResult::Error;
    }
    // Level of a window without a decoded frame. RxSession samples the radio only when bytes
    // arrive and keeps the value between windows, so after a silent window its meta is old.
    // A continuous stream is still running then and can be read here; a framed radio is
    // already in standby, so a silent framed channel (RS41) has no level.
    std::optional<float> windowRssi;
    if (!fault && result == RxResult::Timeout) {
        if (session_->isOpen() && decoder.plan().profile.frameLength == 0) {
            windowRssi = radio_.rssiDbm();
        }
    } else if (!fault) {
        windowRssi = session_->meta().rssiDbm;
    }
    if (!session_->isOpen()) {
        session_.reset();  // acquire step saw nothing, or the radio refused: open again later
    }
    const std::uint32_t now = clock_.nowMs();

    // Per-channel record.
    cs.lastResult = result;
    cs.visited = true;
    cs.lastVisitMs = now;
    cs.radioStatus = radioStatus;
    state_.radioStatus = radioStatus;
    if (decoded(result)) {
        cs.fix = decoder.fix();
        cs.meta = decoder.frameMeta();
        cs.rssiDbm = cs.meta.rssiDbm;
        cs.heard = true;
        cs.lastHeardMs = now;
        ++cs.frames;
        cs.consecutiveTimeouts = 0;
        remember(cs, result);
        if (observer_) {
            observer_->onFrame(FrameReport{.channel = channel,
                                           .config = cs.config,
                                           .result = result,
                                           .fix = cs.fix,
                                           .meta = cs.meta,
                                           .timeMs = now,
                                           .mode = state_.mode,
                                           .tuning = state_.tuning});
        }
    } else {
        cs.rssiDbm = windowRssi;
        if (result == RxResult::Timeout) {
            if (cs.consecutiveTimeouts < std::numeric_limits<std::uint16_t>::max()) {
                ++cs.consecutiveTimeouts;
            }
        } else if (!fault) {
            cs.consecutiveTimeouts = 0;  // a header was seen
        }
    }
    if (observer_) {
        observer_->onWindow(channel, cs);
    }

    // What next.
    const bool anySonde = settings_.lockAnySonde;
    const bool autoLock = settings_.lockAltitudeM > 0.0f || anySonde;
    bool advance = false;
    if (state_.mode == RxMode::Scan) {
        if (autoLock) {
            const Observation o = observation(cs, result);
            if (policy_.observe(o, now, settings_.lockAltitudeM, anySonde) == ScanAction::Lock) {
                enter(RxMode::Receive, Tuning::AutoLock);
                state_.lockedId.assign(o.id);
            } else {
                advance = true;
            }
        } else {
            policy_.clear();
            advance = true;
        }
    } else if (state_.tuning == Tuning::AutoLock) {
        if (!autoLock) {
            policy_.clear();
            enter(RxMode::Scan, Tuning::None);
            advance = true;
        } else if (policy_.observe(observation(cs, result), now, settings_.lockAltitudeM, anySonde) ==
                   ScanAction::Release) {
            enter(RxMode::Scan, Tuning::None);
            advance = true;
        }
    } else if (settings_.manualLockMs > 0 &&
               std::uint32_t(now - manualSinceMs_) >= settings_.manualLockMs) {
        enter(RxMode::Scan, Tuning::None);  // chosen by hand: the time is up
        advance = true;
    }

    if (advance) {
        scanOn(channel);
    }
    if (session_ && planHasAcquire_ && cs.consecutiveTimeouts > 0 &&
        cs.consecutiveTimeouts % kReacquireTimeouts == 0) {
        closeSession();  // measure the carrier offset again; the decoder keeps its sonde
    }
    publishState();
    if (fault) {
        clock_.sleepMs(kIdleSleepMs);
        return StepResult::RadioError;
    }
    return StepResult::Window;
}

// The fork's rule (Sonde::receive): a packet is Ok or NoPosition; it is fresh only when it is
// Ok and id, position, altitude and climb rate are all valid. Unknown values go in as NaN,
// which the policy never locks on.
Observation Receiver::observation(const ChannelState &cs, RxResult result) const {
    const SondeFix &f = cs.fix;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const char *id = policyId(f);
    const bool fresh = result == RxResult::Ok && *id && f.hasPosition() &&
                       f.altitudeM.has_value() && f.verticalMs.has_value();
    // The policy compares channel numbers only with the one it locked; this receiver only
    // ever shows it the channel it is on, so a constant keeps a lock valid when the channel
    // list is replaced and indices move.
    return Observation{.channel = 0,
                       .id = id,
                       .packet = decoded(result),
                       .fresh = fresh,
                       .altitude = f.altitudeM.value_or(nan),
                       .vertical = f.verticalMs.value_or(nan),
                       .horizontal = f.horizontalMs.value_or(nan)};
}

void Receiver::remember(const ChannelState &cs, RxResult result) {
    const std::string_view key = cs.fix.serial.empty() ? cs.fix.id.view() : cs.fix.serial.view();
    if (key.empty()) {
        return;
    }
    const std::uint32_t now = cs.lastHeardMs;
    HeardSonde *entry = nullptr;
    for (std::size_t i = 0; i < heardCount_; ++i) {
        if (heard_[i].key.view() == key) {
            entry = &heard_[i];
            break;
        }
    }
    if (!entry) {
        if (heardCount_ < kMaxHeard) {
            entry = &heard_[heardCount_++];
        } else {
            entry = &heard_[0];  // replace the one heard longest ago
            for (std::size_t i = 1; i < heardCount_; ++i) {
                if (std::uint32_t(now - heard_[i].lastHeardMs) >
                    std::uint32_t(now - entry->lastHeardMs)) {
                    entry = &heard_[i];
                }
            }
        }
        *entry = HeardSonde{};
        entry->key.assign(key);
        entry->firstHeardMs = now;
    }
    entry->fix = cs.fix;
    entry->meta = cs.meta;
    entry->lastResult = result;
    entry->channel = current_;
    entry->frequencyHz = cs.config.frequencyHz;
    entry->lastHeardMs = now;
    ++entry->frames;
}

StepResult Receiver::sweep() {
    closeSession();
    publishState();
    const RadioStatus status = sweeper_.run(radio_, clock_, settings_.spectrum, spectrum_);
    state_.radioStatus = status;
    if (status == RadioStatus::Ok && observer_) {
        observer_->onSpectrum(spectrum_);
    }
    if (settings_.spectrumDwellMs > 0 &&
        std::uint32_t(clock_.nowMs() - modeSinceMs_) >= settings_.spectrumDwellMs) {
        enter(RxMode::Scan, Tuning::None);
    }
    publishState();
    if (status != RadioStatus::Ok) {
        clock_.sleepMs(kIdleSleepMs);
        return StepResult::RadioError;
    }
    return StepResult::Sweep;
}

}  // namespace cuf
