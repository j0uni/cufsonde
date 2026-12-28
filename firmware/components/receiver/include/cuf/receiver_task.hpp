// SPDX-License-Identifier: GPL-3.0-or-later
// FreeRTOS wrapper around cuf::Receiver: one task that calls step() for ever, a command
// queue other tasks post to, and snapshot getters that copy under a mutex. Target only (the
// implementation includes FreeRTOS); the logic and its tests are in receiver.hpp.
//
// Threading:
// - post(), setChannels(), setSettings() and the getters may be called from any task (not
//   from an ISR). Commands, lists and settings are applied between two steps, so they wait
//   for the running receive window or sweep to end (up to about 2.3 s for M10/M20, a few
//   seconds for a sweep) - as in the old firmware, where keys were read after each window.
// - The observer runs on the receiver task, inside step(): every frame is delivered before
//   the radio is retuned. It should hand the data on (queue, publish) and return.
// - Getters return the state after the latest finished step.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "cuf/clock.hpp"
#include "cuf/receiver.hpp"

namespace cuf {

// Clock on esp_timer (1 ms resolution) and vTaskDelay (sleeps at least one tick).
class RtosClock final : public Clock {
public:
    std::uint32_t nowMs() override;
    void sleepMs(std::uint32_t ms) override;
};

class ReceiverTask {
public:
    struct Config {
        const char *name = "cuf_rx";
        std::uint32_t stackBytes = 8192;   // decoders run on this stack (Reed-Solomon, GPS)
        unsigned priority = 5;
        int core = -1;                     // -1: no affinity
        std::size_t commandQueueLength = 8;
    };

    // The radio and the decoders must outlive this object. Nothing runs until start().
    ReceiverTask(Radio &radio, DecoderProvider &decoders, const ReceiverSettings &settings = {});
    ~ReceiverTask();
    ReceiverTask(const ReceiverTask &) = delete;
    ReceiverTask &operator=(const ReceiverTask &) = delete;

    // Set before start(); not thread-safe.
    void setObserver(ReceiverObserver *observer);

    // False if the task or its queue could not be created, or it is already running.
    bool start(const Config &config);
    bool start() { return start(Config{}); }
    // Ends the task after its current step and puts the radio in standby. Blocks until then.
    void stop();
    bool running() const;

    // Queues a command; false if the queue is full or the task was never started. Whether
    // the receiver could apply it shows in state().
    bool post(const ReceiverCommand &command);
    bool post(Command command) { return post(ReceiverCommand::fromControl(command)); }

    // Taken over before the next step.
    void setChannels(std::span<const Channel> channels);
    bool setSettings(const ReceiverSettings &settings);

    // Snapshots. The span versions copy as many entries as fit and return the count.
    ReceiverState state() const;
    std::size_t channelCount() const;
    std::size_t channels(std::span<ChannelState> out) const;
    ChannelState freeChannel() const;
    ChannelState sweepChannel() const;
    std::size_t heard(std::span<HeardSonde> out) const;
    // False if no sweep has finished yet; `out` is then left alone. Compare
    // Spectrum::sequence to see whether it is a new one.
    bool spectrum(Spectrum &out) const;
    std::uint32_t spectrumSequence() const;

private:
    struct Impl;
    Impl *impl_;
};

}  // namespace cuf
