// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/net_errand.hpp"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace cuf::net {

namespace {

struct Errand {
    const std::function<void()> &job;
    SemaphoreHandle_t done;
};

void entry(void *arg) {
    const auto &errand = *static_cast<const Errand *>(arg);
    errand.job();
    xSemaphoreGive(errand.done);  // `errand` is gone after this
    vTaskDelete(nullptr);
}

}  // namespace

bool run_errand(const char *name, std::uint32_t stackBytes, const std::function<void()> &job) {
    StaticSemaphore_t memory;
    Errand errand{job, xSemaphoreCreateBinaryStatic(&memory)};
    if (xTaskCreate(&entry, name, stackBytes, &errand, uxTaskPriorityGet(nullptr), nullptr) != pdPASS) return false;
    xSemaphoreTake(errand.done, portMAX_DELAY);
    return true;
}

}  // namespace cuf::net
