// SPDX-License-Identifier: GPL-3.0-or-later
// Asks the prediction server of the settings about the sonde heard last, while somebody has a
// page open. The receiver asks and not the page: a Tawhiri server does not let pages of another
// address read its answers, and this way the pages talk to nobody but the receiver.
//
// Privacy: a Tawhiri server gets the place, height and speed of the sonde; Open-Meteo gets the
// place rounded to 0.1 degrees. Neither is told anything about the receiver.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "cuf/config.hpp"
#include "cuf/predict_api.hpp"

namespace cuf::prediction {

enum class State : std::uint8_t { Idle, Asking, Ok, Failed };

struct Status {
    State state = State::Idle;
    std::string error;               // why it failed: "no answer", "HTTP 404", "bad answer"
    std::string serial;              // whose
    std::uint32_t version = 0;       // counts the answers
    std::uint32_t askedMs = 0;
    std::vector<Point> path;         // Tawhiri: from the sonde to the landing
    std::int64_t seconds = 0;
    bool rising = false;
    std::vector<Wind> winds;         // Open-Meteo
    float ground = 0;
};

class Predictor {
public:
    // Any task, about once a second. No flight: nothing to ask.
    void want(const config::Prediction &settings, const std::string &serial, const std::optional<Flight> &flight);
    std::shared_ptr<const Status> status() const;

private:
    struct Question {
        config::Prediction settings;
        std::string serial;
        Flight flight;
    };
    static void entry(void *self);
    void loop();
    static Status ask(const Question &question);
    bool due(const Question &question) const;

    mutable std::mutex mutex_;
    std::optional<Question> question_;
    std::optional<Question> asked_;   // the latest one, for due()
    bool running_ = false;
    std::shared_ptr<const Status> status_ = std::make_shared<const Status>();
};

}  // namespace cuf::prediction
