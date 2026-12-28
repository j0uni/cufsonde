// SPDX-License-Identifier: GPL-3.0-or-later
// Feeds: decoded frames to the rdzSonde Android app, to Chasemapper and to a log on an SD card.
//
// One low-priority task does all of it. post() copies the frame into a queue and returns, so
// a slow card or a lost phone never holds up the receiver; a frame that finds the queue full
// is dropped. A card slot can be browsed on demand without starting the feeds task.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "cuf/app_position.hpp"
#include "cuf/sonde.hpp"
#include "cuf/sd_files.hpp"

namespace cuf {

inline constexpr std::uint16_t kAppPort = 14570;  // the rdzSonde app's own default

struct SdPins {
    int cs = -1, miso = -1, mosi = -1, sclk = -1;
    bool present() const { return cs >= 0; }
};

struct FeedConfig {
    bool app = false;
    std::string hostName;     // the name the app finds the receiver by
    std::string chaseHost;    // Chasemapper; empty: off
    std::uint16_t chasePort = 0;
    bool sd = false;
    SdPins sdPins;            // on SPI2, which the radio does not use
    bool any() const { return app || !chaseHost.empty() || (sd && sdPins.present()); }
};

struct FeedFrame {
    SondeFix fix;
    RxMeta meta;
    RxResult result = RxResult::Unknown;
    Text<18> launchsite;
};

enum class AppFeed : std::uint8_t { Off, Waiting, Connected, Failed };
enum class ChaseFeed : std::uint8_t { Off, On, NoHost };
enum class SdFeed : std::uint8_t { Off, NoCard, Ok, Failed };

struct OutputStatus {
    AppFeed app = AppFeed::Off;
    ChaseFeed chasemapper = ChaseFeed::Off;
    SdFeed sd = SdFeed::Off;
    std::optional<std::uint32_t> sdFreeMb;

    friend bool operator==(const OutputStatus &, const OutputStatus &) = default;
};

class SdLog;

class Feeds {
public:
    // Call once, after the network has been started; the object must live as long as the
    // program. False: something is on, but there is no memory for it.
    using PositionSink = std::function<void(const AppPosition &)>;
    bool start(const FeedConfig &config, PositionSink positionSink);

    // Any task, never waits. Frames without a serial or an id go to nobody.
    void post(const FeedFrame &frame);
    // Where the receiver is, from its own GPS: logged on the card when it has moved.
    void ownPosition(double lat, double lon);

    OutputStatus status() const;

    // HTTP task only. The send callbacks always run outside the card lock.
    SdRead listFiles(std::string_view path, const SdEntrySink &send, bool &more);
    SdRead downloadFile(std::string_view path, const SdDataSink &send);

private:
    struct Impl;
    Impl *impl_ = nullptr;
    SdLog *sd_ = nullptr;
};

}  // namespace cuf
