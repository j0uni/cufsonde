// SPDX-License-Identifier: GPL-3.0-or-later
// FreeRTOS task around cuf::Receiver. Target only; see receiver_task.hpp.
#include "cuf/receiver_task.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <vector>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace cuf {

std::uint32_t RtosClock::nowMs() {
    return static_cast<std::uint32_t>(esp_timer_get_time() / 1000);
}

void RtosClock::sleepMs(std::uint32_t ms) {
    const TickType_t ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ticks > 0 ? ticks : 1);
}

namespace {

class Lock {
public:
    explicit Lock(SemaphoreHandle_t mutex) : mutex_(mutex) { xSemaphoreTake(mutex_, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(mutex_); }
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;

private:
    SemaphoreHandle_t mutex_;
};

}  // namespace

struct ReceiverTask::Impl {
    Impl(Radio &radio, DecoderProvider &decoders, const ReceiverSettings &settings)
        : receiver(radio, clock, decoders, settings), pendingSettings(receiver.settings()) {
        mutex = xSemaphoreCreateMutex();
        done = xSemaphoreCreateBinary();
        configASSERT(mutex && done);
        mirror();
    }

    ~Impl() {
        if (queue) {
            vQueueDelete(queue);
        }
        vSemaphoreDelete(done);
        vSemaphoreDelete(mutex);
    }

    static void entry(void *arg) {
        static_cast<Impl *>(arg)->run();
        vTaskDelete(nullptr);
    }

    void run() {
        while (!stopRequested.load()) {
            takePending();
            ReceiverCommand command;
            while (xQueueReceive(queue, &command, 0) == pdTRUE) {
                receiver.apply(command);
            }
            receiver.step();
            mirror();
        }
        receiver.standby();
        isRunning.store(false);
        xSemaphoreGive(done);
    }

    // Applies a channel list or settings handed over by another task. The copies are taken
    // out under the mutex and applied outside it.
    void takePending() {
        std::vector<Channel> list;
        ReceiverSettings settings;
        bool haveList = false;
        bool haveSettings = false;
        {
            Lock lock(mutex);
            if (channelsPending) {
                list.swap(pendingChannels);
                channelsPending = false;
                haveList = true;
            }
            if (settingsPending) {
                settings = pendingSettings;
                settingsPending = false;
                haveSettings = true;
            }
        }
        if (haveSettings) {
            receiver.setSettings(settings);
        }
        if (haveList) {
            receiver.setChannels(list);
            mirror();
        }
    }

    // Copies what the getters hand out. Called on the receiver task between steps.
    void mirror() {
        Lock lock(mutex);
        state = receiver.state();
        const auto list = receiver.channels();
        channels.assign(list.begin(), list.end());
        free = receiver.freeChannel();
        sweepSlot = receiver.sweepChannel();
        const auto table = receiver.heard();
        heardCount = table.size();
        std::copy(table.begin(), table.end(), heard.begin());
        if (receiver.spectrum().sequence != spectrum.sequence) {
            spectrum = receiver.spectrum();
        }
    }

    RtosClock clock;
    Receiver receiver;
    SemaphoreHandle_t mutex = nullptr;
    SemaphoreHandle_t done = nullptr;
    QueueHandle_t queue = nullptr;
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> isRunning{false};

    // Guarded by `mutex`.
    std::vector<Channel> pendingChannels;
    bool channelsPending = false;
    ReceiverSettings pendingSettings;
    bool settingsPending = false;
    ReceiverState state;
    std::vector<ChannelState> channels;
    ChannelState free;
    ChannelState sweepSlot;
    std::array<HeardSonde, kMaxHeard> heard{};
    std::size_t heardCount = 0;
    Spectrum spectrum;
};

ReceiverTask::ReceiverTask(Radio &radio, DecoderProvider &decoders,
                           const ReceiverSettings &settings)
    : impl_(new Impl(radio, decoders, settings)) {}

ReceiverTask::~ReceiverTask() {
    stop();
    delete impl_;
}

void ReceiverTask::setObserver(ReceiverObserver *observer) {
    impl_->receiver.setObserver(observer);
}

bool ReceiverTask::start(const Config &config) {
    if (impl_->isRunning.load()) {
        return false;
    }
    if (!impl_->queue) {
        impl_->queue = xQueueCreate(static_cast<UBaseType_t>(std::max<std::size_t>(
                                        config.commandQueueLength, 1)),
                                    sizeof(ReceiverCommand));
        if (!impl_->queue) {
            return false;
        }
    }
    impl_->stopRequested.store(false);
    impl_->isRunning.store(true);
    const BaseType_t core = config.core < 0 ? tskNO_AFFINITY : config.core;
    if (xTaskCreatePinnedToCore(&Impl::entry, config.name, config.stackBytes, impl_,
                                config.priority, nullptr, core) != pdPASS) {
        impl_->isRunning.store(false);
        return false;
    }
    return true;
}

void ReceiverTask::stop() {
    if (!impl_->isRunning.load()) {
        return;
    }
    impl_->stopRequested.store(true);
    xSemaphoreTake(impl_->done, portMAX_DELAY);
}

bool ReceiverTask::running() const {
    return impl_->isRunning.load();
}

bool ReceiverTask::post(const ReceiverCommand &command) {
    return impl_->queue && xQueueSend(impl_->queue, &command, 0) == pdTRUE;
}

void ReceiverTask::setChannels(std::span<const Channel> channels) {
    std::vector<Channel> list(channels.begin(),
                              channels.begin() + static_cast<std::ptrdiff_t>(std::min(
                                                     channels.size(), kMaxChannels)));
    Lock lock(impl_->mutex);
    impl_->pendingChannels.swap(list);
    impl_->channelsPending = true;
}

bool ReceiverTask::setSettings(const ReceiverSettings &settings) {
    if (!isValid(settings)) {
        return false;
    }
    Lock lock(impl_->mutex);
    impl_->pendingSettings = settings;
    impl_->settingsPending = true;
    return true;
}

ReceiverState ReceiverTask::state() const {
    Lock lock(impl_->mutex);
    return impl_->state;
}

std::size_t ReceiverTask::channelCount() const {
    Lock lock(impl_->mutex);
    return impl_->channels.size();
}

std::size_t ReceiverTask::channels(std::span<ChannelState> out) const {
    Lock lock(impl_->mutex);
    const std::size_t n = std::min(out.size(), impl_->channels.size());
    std::copy_n(impl_->channels.begin(), n, out.begin());
    return n;
}

ChannelState ReceiverTask::freeChannel() const {
    Lock lock(impl_->mutex);
    return impl_->free;
}

ChannelState ReceiverTask::sweepChannel() const {
    Lock lock(impl_->mutex);
    return impl_->sweepSlot;
}

std::size_t ReceiverTask::heard(std::span<HeardSonde> out) const {
    Lock lock(impl_->mutex);
    const std::size_t n = std::min(out.size(), impl_->heardCount);
    std::copy_n(impl_->heard.begin(), n, out.begin());
    return n;
}

bool ReceiverTask::spectrum(Spectrum &out) const {
    Lock lock(impl_->mutex);
    if (impl_->spectrum.sequence == 0) {
        return false;
    }
    out = impl_->spectrum;
    return true;
}

std::uint32_t ReceiverTask::spectrumSequence() const {
    Lock lock(impl_->mutex);
    return impl_->spectrum.sequence;
}

}  // namespace cuf
