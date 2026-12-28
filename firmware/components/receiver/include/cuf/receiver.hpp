// SPDX-License-Identifier: GPL-3.0-or-later
// Receiver controller: decides what the one radio does next.
//
//   Scan      one of two ways of looking for sondes, one receive window per visit: round-robin
//             over the active channels, or, with ReceiverSettings::sweepScan on, only the sweep
//             slot (kSweepChannel), which walks a band in fixed steps. In both, cuf::ScanPolicy
//             decides which sonde to stay on.
//   Receive   stays on one channel. Tuning::Manual ("MAN"): chosen by the user, a list channel
//             or an explicit frequency + type. Tuning::AutoLock ("LOCK"): chosen by the scan
//             policy; released after 30 s without the sonde, and with the altitude rule also
//             after 30 s standing still.
//   Spectrum  RSSI sweep (spectrum.hpp) instead of decoding.
//
// The controller is a step function: step() runs one receive window or one sweep and returns.
// All calls come from one task; ReceiverTask (receiver_task.hpp) is the FreeRTOS wrapper that
// adds a command queue and snapshot getters for other tasks. No ESP-IDF includes here.
//
// Behaviour follows the CUFSonde fork of rdz_ttgo_sonde (RX_FSK/src/Sonde.cpp `receive()`,
// `nextRxSonde()`, RX_FSK.ino main loop); the code is new. Differences are listed in
// receiver.cpp.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "cuf/clock.hpp"
#include "cuf/control.hpp"
#include "cuf/decoder.hpp"
#include "cuf/radio.hpp"
#include "cuf/rx_session.hpp"
#include "cuf/scan_policy.hpp"
#include "cuf/sonde.hpp"
#include "cuf/spectrum.hpp"

namespace cuf {

enum class RxMode : std::uint8_t { Scan, Receive, Spectrum };

// Why the receiver is on its channel. None while scanning or sweeping.
enum class Tuning : std::uint8_t { None, Manual, AutoLock };

// Text for the status line of a display: "MAN", "LOCK" or empty.
constexpr std::string_view tuningLabel(Tuning t) {
    return t == Tuning::Manual ? "MAN" : t == Tuning::AutoLock ? "LOCK" : "";
}

// Channel numbers: 0.. = index into the channel list.
inline constexpr int kNoChannel = -1;    // nothing to receive (empty list, no decoder)
inline constexpr int kFreeChannel = -2;  // the explicit-frequency slot (ReceiveFrequency)
inline constexpr int kSweepChannel = -3;          // the sweep slot

// Most channels a list can have (rdz MAXSONDE).
inline constexpr std::size_t kMaxChannels = 50;
// Size of the table of recently heard sondes.
inline constexpr std::size_t kMaxHeard = 16;

// Supplies the decoder for a channel type. Decoders belong to the application and must
// outlive the Receiver. One decoder instance serves every channel of its type, one at a time.
class DecoderProvider {
public:
    virtual ~DecoderProvider() = default;
    // nullptr: this build cannot decode the type; such channels are skipped and reported.
    // Must keep returning the same object for a type. For SondeType::M10 and M20 the
    // Receiver falls back to decoderFor(SondeType::M10M20).
    virtual Decoder *decoderFor(SondeType type) = 0;
};

// The sweep ("pedantic scan"): while enabled, Scan mode leaves the channel list alone and
// kSweepChannel walks startHz..endHz in stepHz steps; at each frequency every listed type that
// has a decoder gets one receive window. List channels can still be chosen by hand.
inline constexpr std::size_t kMaxSweepTypes = 4;
inline constexpr std::uint32_t kMaxSweepSteps = 1000;

struct SweepScan {
    bool enabled = false;
    std::uint32_t startHz = 400000000, endHz = 406000000, stepHz = 100000;  // end inclusive
    std::array<SondeType, kMaxSweepTypes> types{SondeType::Rs41};
    std::size_t typeCount = 1;
};

// Checked whether the sweep is enabled or not.
constexpr bool isValid(const SweepScan &s) {
    return s.startHz < s.endHz && s.stepHz > 0 && s.typeCount >= 1 &&
           s.typeCount <= kMaxSweepTypes && (s.endHz - s.startHz) / s.stepHz <= kMaxSweepSteps;
}

constexpr bool operator==(const SweepScan &a, const SweepScan &b) {
    if (a.enabled != b.enabled || a.startHz != b.startHz || a.endHz != b.endHz ||
        a.stepHz != b.stepHz || a.typeCount != b.typeCount) {
        return false;
    }
    for (std::size_t i = 0; i < a.typeCount && i < kMaxSweepTypes; ++i) {
        if (a.types[i] != b.types[i]) {
            return false;
        }
    }
    return true;
}

struct ReceiverSettings {
    // Auto-lock threshold: decoded altitude in metres (as sent by the sonde, above mean sea
    // level). 0 or less: auto-lock off, Scan only goes round.
    float lockAltitudeM = 1500.0f;
    // Which sonde to stay on, in the list round and in the sweep alike. Off (default): only a
    // descending sonde at or below lockAltitudeM. On: the first sonde decoded, at any altitude
    // and for as long as it transmits; lockAltitudeM is not used.
    bool lockAnySonde = false;
    // Manual Receive goes back to Scan this long after the command that chose the channel,
    // signal or not. 0: never. (rdz went back after 20 s of silence, or never.)
    std::uint32_t manualLockMs = 0;
    // Spectrum mode returns to Scan after this long. 0: stays until commanded (rdz: 10 s).
    std::uint32_t spectrumDwellMs = 10000;
    SpectrumSettings spectrum;
    SweepScan sweepScan;
};

constexpr bool isValid(const ReceiverSettings &s) {
    return isValid(s.spectrum) && isValid(s.sweepScan) &&
           s.lockAltitudeM == s.lockAltitudeM;  // not NaN
}

struct ReceiverCommand {
    enum class Kind : std::uint8_t {
        None,
        Scan,              // leave Receive/Spectrum, go round the list
        Receive,           // "hold": from Scan/Spectrum/LOCK stay on the current channel as
                           // MAN; when already MAN go to the next channel (rdz key 1 short).
                           // On the sweep slot: MAN on kSweepChannel at its frequency and type
        Spectrum,
        ReceiveChannel,    // MAN on list entry `channel` (may be an inactive entry)
        ReceiveFrequency,  // MAN on `frequencyHz` with decoder `type`; on the list entry that has both
        NextChannel,       // MAN on the next / previous active, decodable list entry
        PreviousChannel,
    };
    Kind kind = Kind::None;
    int channel = kNoChannel;
    std::uint32_t frequencyHz = 0;
    SondeType type = SondeType::Rs41;

    static constexpr ReceiverCommand scan() { return {.kind = Kind::Scan}; }
    static constexpr ReceiverCommand receive() { return {.kind = Kind::Receive}; }
    static constexpr ReceiverCommand spectrum() { return {.kind = Kind::Spectrum}; }
    static constexpr ReceiverCommand receiveChannel(int index) {
        return {.kind = Kind::ReceiveChannel, .channel = index};
    }
    static constexpr ReceiverCommand receiveFrequency(std::uint32_t hz, SondeType t) {
        return {.kind = Kind::ReceiveFrequency, .frequencyHz = hz, .type = t};
    }
    static constexpr ReceiverCommand nextChannel() { return {.kind = Kind::NextChannel}; }
    static constexpr ReceiverCommand previousChannel() {
        return {.kind = Kind::PreviousChannel};
    }
    // The authenticated MQTT control command (cuf/control.hpp).
    static constexpr ReceiverCommand fromControl(Command c) {
        return {.kind = c == Command::Scan       ? Kind::Scan
                        : c == Command::Receive  ? Kind::Receive
                        : c == Command::Spectrum ? Kind::Spectrum
                                                 : Kind::None};
    }
};

// What the receiver is doing. `sequence` goes up by one with every change of the other fields.
struct ReceiverState {
    RxMode mode = RxMode::Scan;
    Tuning tuning = Tuning::None;
    int channel = kNoChannel;         // list index, kFreeChannel, kSweepChannel or kNoChannel
    std::uint32_t frequencyHz = 0;    // of `channel`; 0 with kNoChannel
    SondeType type = SondeType::Rs41;
    Text<12> lockedId;                // id of the sonde an AutoLock follows, else empty
    std::uint32_t sinceMs = 0;        // Clock time when mode or tuning last changed
    std::optional<std::uint32_t> releaseMs;  // Clock time a Manual channel is let go; empty: not timed
    RadioStatus radioStatus = RadioStatus::Ok;  // result of the latest radio set-up
    std::uint32_t sequence = 0;
};

// Per channel: configuration plus what was last seen there.
struct ChannelState {
    Channel config;
    RxResult lastResult = RxResult::Unknown;  // of the latest window on this channel
    SondeFix fix;                    // state after the latest decoded frame (Ok, NoPosition)
    RxMeta meta;                     // radio data of that frame
    std::optional<float> rssiDbm;    // level in the latest window, decoded or not
    bool heard = false;              // a frame has been decoded since the list was set
    std::uint32_t lastHeardMs = 0;   // Clock time of the latest decoded frame (if heard)
    bool visited = false;
    std::uint32_t lastVisitMs = 0;   // Clock time the latest window ended (if visited)
    std::uint32_t frames = 0;        // decoded frames
    std::uint16_t consecutiveTimeouts = 0;  // windows without a header since the last signal
    bool noDecoder = false;          // active but skipped: no decoder for its type
    RadioStatus radioStatus = RadioStatus::Ok;  // not Ok: the radio refused this channel
};

// One row of the recently-heard table, keyed by serial (id when a type has no serial).
struct HeardSonde {
    Text<12> key;
    SondeFix fix;                    // latest decoded state
    RxMeta meta;
    RxResult lastResult = RxResult::Unknown;
    int channel = kNoChannel;        // where it was last heard
    std::uint32_t frequencyHz = 0;
    std::uint32_t firstHeardMs = 0;
    std::uint32_t lastHeardMs = 0;
    std::uint32_t frames = 0;
};

// One decoded frame. References are valid during the callback only; copy what is kept.
struct FrameReport {
    int channel;                     // list index, kFreeChannel or kSweepChannel
    const Channel &config;           // frequency, configured type, launch site
    RxResult result;                 // Ok or NoPosition
    const SondeFix &fix;
    const RxMeta &meta;
    std::uint32_t timeMs;            // Clock time the frame was complete
    RxMode mode;                     // mode and tuning while it was received
    Tuning tuning;
};

// Receives what happens, on the task that calls step(), before the radio is retuned (the
// fork's "report before re-tune"). Callbacks must not call back into the Receiver and should
// return quickly: the radio is not being served meanwhile.
class ReceiverObserver {
public:
    virtual ~ReceiverObserver() = default;
    // Every decoded frame (result Ok or NoPosition), exactly once.
    virtual void onFrame(const FrameReport &) {}
    // After every receive window, including silent and failed ones (RSSI, result, counters).
    virtual void onWindow(int /*channel*/, const ChannelState &) {}
    // Mode, tuning (MAN/LOCK) or channel changed.
    virtual void onState(const ReceiverState &) {}
    // An active channel is left out because no decoder exists for its type. Once per channel
    // per channel list.
    virtual void onChannelSkipped(int /*channel*/, const Channel &) {}
    // A sweep finished.
    virtual void onSpectrum(const Spectrum &) {}
};

enum class StepResult : std::uint8_t {
    Window,      // one receive window was run (see the channel's lastResult)
    Sweep,       // one spectrum sweep was run
    Idle,        // nothing to do (no usable channel); slept kIdleSleepMs
    RadioError,  // the radio refused the set-up (ReceiverState::radioStatus); slept kIdleSleepMs
};

class Receiver {
public:
    static constexpr std::uint32_t kIdleSleepMs = 100;
    // While staying on a channel whose plan has an acquire step (M10/M20: AFC measured once,
    // then held), the session is opened again after this many silent windows in a row.
    static constexpr std::uint16_t kReacquireTimeouts = 5;

    Receiver(Radio &radio, Clock &clock, DecoderProvider &decoders,
             const ReceiverSettings &settings = {});

    // nullptr removes it.
    void setObserver(ReceiverObserver *observer) { observer_ = observer; }

    // Replaces the channel list (at most kMaxChannels entries; returns how many were taken).
    // What was seen on entries that are still in the list (same frequency and type) is kept,
    // and a Receive on such an entry goes on; otherwise the receiver returns to Scan.
    // The sweep keeps its position.
    std::size_t setChannels(std::span<const Channel> channels);

    // False (nothing changed) if the settings are not valid. A changed sweepScan starts the
    // walk again at startHz; a Receive (MAN or LOCK) goes on where it is. A changed lockAnySonde
    // ends a LOCK: the sonde has to pass the new rule, starting with the channel it is on.
    bool setSettings(const ReceiverSettings &settings);
    const ReceiverSettings &settings() const { return settings_; }

    // Applies a command; it takes effect with the next step(). Every accepted command is a
    // manual action and cancels an automatic lock. False: not applicable (channel out of
    // range, no decoder for the type, no usable channel, Kind::None).
    bool apply(const ReceiverCommand &command);
    bool apply(Command command) { return apply(ReceiverCommand::fromControl(command)); }

    // One receive window (Scan, Receive) or one sweep (Spectrum). Blocks for the window
    // length of the channel's type (about 1..2.3 s) or the sweep time.
    StepResult step();

    // Radio to standby; the next step() sets it up again. For pausing the task that steps.
    void standby();

    const ReceiverState &state() const { return state_; }
    std::span<const ChannelState> channels() const { return channels_; }
    // The explicit-frequency slot (kFreeChannel).
    const ChannelState &freeChannel() const { return free_; }
    // The sweep slot (kSweepChannel). `config` is where the sweep is (or was last); it changes
    // with every sweep window. lastResult, rssiDbm, visited, consecutiveTimeouts and
    // radioStatus are those of that frequency and type only; fix, meta, heard, lastHeardMs and
    // frames are of the latest frame decoded anywhere in the sweep (meta.frequencyHz says
    // where) and are cleared when the sweep settings change.
    const ChannelState &sweepChannel() const { return sweep_; }
    // Recently heard sondes, in no particular order.
    std::span<const HeardSonde> heard() const { return {heard_.data(), heardCount_}; }
    // Latest finished sweep; Spectrum::sequence == 0 means none yet.
    const Spectrum &spectrum() const { return spectrum_; }

private:
    Decoder *decoderOf(SondeType type);
    bool usable(int channel);
    int nextUsable(int from, int direction);
    ChannelState &slot(int channel);
    void tune(int channel);
    bool tuneSweep();
    void scanOn(int from);
    void closeSession();
    void enter(RxMode mode, Tuning tuning);
    void timeManual();
    void publishState();
    StepResult window();
    StepResult sweep();
    void remember(const ChannelState &cs, RxResult result);
    Observation observation(const ChannelState &cs, RxResult result) const;

    Radio &radio_;
    Clock &clock_;
    DecoderProvider &decoders_;
    ReceiverObserver *observer_ = nullptr;
    ReceiverSettings settings_;

    std::vector<ChannelState> channels_;
    ChannelState free_;
    ChannelState sweep_;
    std::uint32_t sweepCursor_ = 0;   // next candidate: frequency index * typeCount + type index
    std::array<HeardSonde, kMaxHeard> heard_{};
    std::size_t heardCount_ = 0;
    Spectrum spectrum_;
    SpectrumSweeper sweeper_;

    ScanPolicy policy_;
    std::optional<RxSession> session_;
    bool needReset_ = true;      // decoder must forget the previous channel before open()
    bool planHasAcquire_ = false;
    int current_ = kNoChannel;
    std::uint32_t modeSinceMs_ = 0;
    std::uint32_t manualSinceMs_ = 0;  // latest command that chose a channel by hand
    ReceiverState state_;
    ReceiverState published_;
    bool everPublished_ = false;
};

}  // namespace cuf
