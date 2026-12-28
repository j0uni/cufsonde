// SPDX-License-Identifier: GPL-3.0-or-later
// The CUFSonde application: owns the subsystems and connects them.
//
//   receiver task --observer--> StateHub (snapshot) ---> HTTP /api/state, display
//         |                            |
//         +--> event queue --> event task --> MQTT packet / uptime, live (SSE) events
//
//   HTTP /api/control, MQTT control, buttons --> command_route --> App::post --> receiver task
//
// Tasks and what they may do here:
//   receiver task  the ReceiverObserver callbacks: copy into the hub, put one item on the
//                  event queue (never waits), return. No network, no JSON, no log of length.
//   event task     the only caller of net::publish_* and of the HTTP event sink; also the
//                  once-a-second network poll, the uptime report and a restart request.
//                  Also runs APRS frame handling and polls APRS and the updater.
//   HTTP task      the http::Provider methods (http_bridge.cpp).
//   MQTT task      the control handler (mqtt_bridge.cpp): route and post, nothing else.
//   console task   CUF2 USB set-up: console_config_json, console_apply_config (http_bridge.cpp).
//   UI task        fill_view, fill_spectrum, on_button (ui_bridge.cpp).
//
// Members are defined in app.cpp (boot, observer), http_bridge.cpp, mqtt_bridge.cpp (event
// task, MQTT) and ui_bridge.cpp. A subsystem that fails to start leaves its pointer empty and
// everything else goes on: no radio, no display, no network and no web files are all normal
// states of this class.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "cuf/config.hpp"
#include "cuf/decoder_set.hpp"
#include "cuf/feeds.hpp"
#include "cuf/gnss.hpp"
#include "cuf/http_provider.hpp"
#include "cuf/http_server.hpp"
#include "cuf/net.hpp"
#include "cuf/net_nearby.hpp"
#include "cuf/net_provision.hpp"
#include "cuf/orbits.hpp"
#include "cuf/predictor.hpp"
#include "cuf/radio.hpp"
#include "cuf/receiver.hpp"
#include "cuf/receiver_task.hpp"
#include "cuf/ui.hpp"

#include "board_detect.hpp"
#include "channel_book.hpp"
#include "command_route.hpp"
#include "state_hub.hpp"

namespace cuf::app {

class App final : public http::Provider,
                  private net::ConfigAccess,
                  private ReceiverObserver,
                  private DecoderProvider {
public:
    // Task and queue layout of the application's own task (the others belong to their
    // components: cuf_rx 8192/5, cuf_wifi 6144/5, cuf_prov 8192/3, cuf_ui 4096/2, httpd 8192/5).
    static constexpr char kEventTaskName[] = "cuf_app";
    static constexpr std::uint32_t kEventTaskStack = 6144;
    static constexpr unsigned kEventTaskPriority = 4;  // below the receiver, above the UI
    static constexpr std::size_t kEventQueueLength = 12;

    App() = default;
    App(const App &) = delete;
    App &operator=(const App &) = delete;

    // The boot sequence. Returns when every subsystem has been started or found missing.
    void boot();

    // The single way a command reaches the receiver, whatever its source. False: there is no
    // running receiver (no radio) or its queue is full.
    bool post(const ReceiverCommand &command);

    // http::Provider (http_bridge.cpp), on the HTTP server task.
    std::string state_json() override;
    std::string config_json() override;
    http::ConfigResult apply_config(std::string_view patch) override;
    http::Result control(const http::ControlCommand &command) override;
    std::optional<std::string> spectrum_json() override;
    SdRead list_files(std::string_view path, const SdEntrySink &send, bool &more) override;
    SdRead download_file(std::string_view path, const SdDataSink &send) override;
    bool dynamic_kml(const SdDataSink &send) override;
    bool write_allowed(std::string_view bearer_token) override;
    bool token_configured() override;
    http::FirmwareResult install_firmware(std::size_t size, const http::BodyReader &read) override;
    http::FirmwareResult install_pages(std::size_t size, const http::BodyReader &read) override;

private:
    // net::ConfigAccess (http_bridge.cpp), on the console task: CUF2 USB set-up reads and
    // writes the settings through the same two functions as GET and PUT /api/config.
    std::string console_config_json() override;
    net::ConfigReply console_apply_config(std::string_view patch) override;

    class Quiet;

    // One item of the event queue. Plain data: FreeRTOS copies it byte by byte.
    struct Event {
        enum class Kind : std::uint8_t {
            Frame,     // decoded frame: MQTT packet and `sonde` event
            Slot,      // failed window on a heard sonde's channel: `sonde` event
            State,     // network, settings or found channels changed: `state` event
            Receiver,  // tuning, mode or lock changed: `receiver` event
            Settings,  // settings changed: `position` and `state` events
            Spectrum,  // a sweep finished: `spectrum` event
            Restart,   // POST /api/control {"cmd":"reboot"}
        };
        Kind kind = Kind::State;
        SondeKey key;
        SondeFix fix;
        RxMeta meta;
        RxResult result = RxResult::Unknown;
        Text<18> launchsite;
        int channel = kNoChannel;        // Frame: where it was heard
        std::uint32_t frequencyHz = 0;
        SondeType channelType = SondeType::Rs41;
    };

    // ---- boot steps (app.cpp) -----------------------------------------------------------------
    void logBanner();
    void loadSettings();
    void bringUpRadio();
    void describeDevice();
    void startReceiver();
    void startNetwork();
    void startHttp();
    static void mountPages(bool mounted);
    void startUi();

    // ---- finding sondes (finding.cpp) ---------------------------------------------------------
    // The channel book (stored + found channels) goes to the receiver and the hub. Call with
    // bookMutex_ held.
    void pushChannels();
    // After a settings change: stored list, import on/off. Call with settingsMutex_ held.
    void applyFinding(bool settingsChanged);
    void startImport();                                   // settingsMutex_ held
    void onNearby(std::span<const net::NearbySonde> sondes);  // import task
    void noteFrame(const Event &event);                   // event task
    void updateFeeds();                                   // event task, once a second
    void updatePrediction();                              // event task, once a second
    void findingEverySecond(std::uint32_t nowMs);         // event task

    // ---- receiver side (app.cpp), on the receiver task ----------------------------------------
    void onFrame(const FrameReport &report) override;
    void onWindow(int channel, const ChannelState &state) override;
    void onState(const ReceiverState &state) override;
    void onChannelSkipped(int channel, const Channel &config) override;
    void onSpectrum(const Spectrum &spectrum) override;
    Decoder *decoderFor(SondeType type) override;

    // ---- event task (mqtt_bridge.cpp) ---------------------------------------------------------
    bool startEventTask();
    static void eventTaskEntry(void *self);
    void eventLoop();
    void handle(const Event &event);
    void everySecond();
    void publishPacket(const Event &event);
    void publishUptime();
    void reportPosition(bool brokerConnected);
    void checkHealth(std::uint64_t nowMs);
    void emit(http::EventKind kind, const std::string &json);
    void emitState();
    bool enqueue(const Event &event);
    void requestState();
    void requestReceiver();
    static bool onMqttControl(net::ControlCommand command, void *self);

    // ---- feature bridges ----------------------------------------------------------------------
    void startAprs();                                     // boot, before the event task
    void aprsFrame(const FeedFrame &frame);                // event task
    void updateAprs();                                    // event task, once a second
    void startUpdater();                                  // boot, before the event task
    void updateUpdater(std::uint64_t nowMs);                // event task, once a second
    void checkTrial(std::uint64_t nowMs);                   // event task
    http::Result updateCommand(http::ControlKind command); // HTTP task
    void startFeeds();                                     // boot, after network initialization
    void onAppPosition(const AppPosition &position);        // feeds task, once the parser is wired

    // ---- display and buttons (ui_bridge.cpp), on the UI task ----------------------------------
    static void fillView(void *self, ui::StatusView &view);
    static std::size_t fillSpectrum(void *self, std::span<std::int8_t> bins, ui::SpectrumView &axis);
    static void onButton(void *self, ui::ButtonEvent event, ui::UiCommand command);

    static std::uint64_t uptimeMs();

    // Settings in use. `settingsMutex_` guards settings_ and serialises apply_config().
    std::mutex settingsMutex_;
    config::Settings settings_;
    bool storeOk_ = false;
    // Set at the end of boot(). Until then the subsystems apply_config() hands changes to
    // are still being created on the main task, so a write from the console is told "busy".
    std::atomic<bool> booted_{false};

    StateHub hub_;
    BoardChoice board_;
    Gnss gps_;
    BatteryMeter battery_;             // event task, like the three below
    BatteryView batteryNow_, batteryShown_;
    std::optional<float> cpuC_, powerChipC_;
    std::uint64_t cpuReadMs_ = 0;
    std::uint64_t healthReadMs_ = 0, healthShownMs_ = 0;
    bool batteryMissed_ = false;
    Feeds feeds_;
    Orbits orbits_;
    prediction::Predictor predictor_;
    std::uint32_t predictionShown_ = 0;  // event task
    std::unique_ptr<Radio> radio_;
    std::unique_ptr<DecoderSet> decoders_;
    std::array<bool, kSondeTypeCount> decodable_{};
    std::unique_ptr<ReceiverTask> receiver_;
    std::unique_ptr<http::Server> http_;
    bool networkStarted_ = false;

    // Stored + found channels. Lock order: settingsMutex_ before bookMutex_.
    std::mutex bookMutex_;
    ChannelBook book_;
    net::NearbyImport import_;
    bool importRunning_ = false;      // settingsMutex_
    std::uint32_t lastExpiryMs_ = 0;  // event task
    net::NearbyImportStatus importShown_{};  // event task

    // Latest finished sweep, copied on the receiver task.
    std::mutex spectrumMutex_;
    std::unique_ptr<Spectrum> spectrum_;

    QueueHandle_t events_ = nullptr;
    std::atomic<bool> statePending_{false};
    std::atomic<bool> receiverPending_{false};
    std::atomic<std::uint32_t> droppedEvents_{0};
    std::atomic<std::uint32_t> seq_{0};  // id of the latest event; equals the HTTP server's

    std::atomic<std::uint32_t> lastUpdateFrameMs_{0};  // receiver callback, read by updater
    std::atomic<bool> updateHttpNeedsStart_{false};
    std::atomic<bool> uploading_{false};  // a file is being taken in: see Quiet in http_bridge.cpp
    bool trial_ = false;  // set in boot, then event task only

    // Event task only.
    std::uint32_t reportedDrops_ = 0;
    bool brokerWasConnected_ = false;
    std::uint64_t lastUptimeReportMs_ = 0;
    std::uint64_t lastGpsReportMs_ = 0;
    std::string lastPosition_;  // the latest `position` event
    std::uint64_t lastHeapLogMs_ = 0;
    std::array<char, 3072> packet_{};  // an RS41 packet with every extra key is about 2.3 kB
};

}  // namespace cuf::app
