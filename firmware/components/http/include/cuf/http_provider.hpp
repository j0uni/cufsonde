// SPDX-License-Identifier: GPL-3.0-or-later
// What the HTTP server needs from the rest of the firmware. No ESP-IDF includes: the
// application implements Provider, tests use stub/stub_provider.hpp. Contract: docs/API.md.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "cuf/sd_files.hpp"

namespace cuf::http {

enum class SondeType { Rs41, Rs92, Dfm, M10, M20, M10M20, Mp3h };

// "RS41", "RS92", "DFM", "M10", "M20", "M10M20", "MP3H".
std::string_view to_string(SondeType type);
std::optional<SondeType> sonde_type_from(std::string_view name);

enum class ControlKind { Scan, Receive, Spectrum, Reboot, UpdateCheck, UpdateInstall };

// POST /api/control after validation. For Receive: either nothing (next active channel),
// `channel` (1-based index in the frequency list), or `freq_mhz` together with `type`.
struct ControlCommand {
    ControlKind kind = ControlKind::Scan;
    std::optional<int> channel;
    std::optional<double> freq_mhz;
    std::optional<SondeType> type;
};

enum class ResultCode {
    Ok,       // 200
    Invalid,  // 422, `message` and optionally `field` say what
    Busy,     // 503
    TooLarge, // 413
    NotSupported, // 501
};

struct Result {
    ResultCode code = ResultCode::Ok;
    std::string message;
    std::string field;  // dotted config path of the first bad value, or empty
};

struct ConfigResult {
    Result result;
    bool restart_required = false;
};

// Reads up to `cap` bytes of a request body; <= 0 means that no more will come.
using BodyReader = std::function<int(std::uint8_t* out, std::size_t cap)>;

struct FirmwareResult {
    Result result;
    std::string version;  // of the installed image; empty for web pages
    std::string build;
};

// Every method except install_firmware() and install_pages() is called from the HTTP server task and must return quickly (no network or
// flash waits beyond a config write) and be safe against the tasks that own the data.
// Strings are complete JSON documents as specified in docs/API.md.
class Provider {
public:
    virtual ~Provider() = default;

    // GET /api/state and the first event of every stream. Includes the latest frame of each
    // sonde heard since boot ("sondes").
    virtual std::string state_json() = 0;

    // GET /api/config. Must not contain any secret.
    virtual std::string config_json() = 0;

    // PUT /api/config. `patch` is a well-formed JSON object of at most kMaxConfigBody bytes.
    // Validate everything, then store; store nothing unless the result is Ok.
    virtual ConfigResult apply_config(std::string_view patch) = 0;

    // POST /api/control. Ok means accepted, not finished. For Reboot, restart only after
    // returning (the server still has to send the response).
    virtual Result control(const ControlCommand& command) = 0;

    // GET /api/spectrum. nullopt when no sweep has finished since boot.
    virtual std::optional<std::string> spectrum_json() = 0;

    // Incremental reads on the HTTP task. The callbacks may wait for a client.
    virtual SdRead list_files(std::string_view, const SdEntrySink &, bool &) { return SdRead::Missing; }
    virtual SdRead download_file(std::string_view, const SdDataSink &) { return SdRead::Missing; }
    virtual bool dynamic_kml(const SdDataSink &) { return false; }

    // Whether a write (and a config read) may proceed. `bearer_token` is the value of
    // "Authorization: Bearer ..." or empty. Return true when no token is configured; compare
    // with constant_time_equal() otherwise.
    virtual bool write_allowed(std::string_view bearer_token) = 0;

    // Whether a write token is configured. Without one no firmware or web pages are accepted.
    virtual bool token_configured() = 0;

    // POST /api/firmware: a body of `size` bytes, read with `read`. Returns when the image has
    // been written and verified, or refused; that takes as long as the transfer. After Ok the
    // application restarts by itself once the response has been sent.
    virtual FirmwareResult install_firmware(std::size_t size, const BodyReader& read) = 0;

    // POST /api/pages: the same for the web page files. No restart; after Ok the new files are
    // served from the next request on. `static_root` is not readable during the call.
    virtual FirmwareResult install_pages(std::size_t size, const BodyReader& read) = 0;
};

enum class EventKind { State, Receiver, Sonde, Position, Spectrum };
std::string_view to_string(EventKind kind);

// Live events towards the browsers. Implemented by cuf::http::Server; the application calls
// publish() from any task whenever something in docs/API.md "GET /api/events" changes.
class EventSink {
public:
    virtual ~EventSink() = default;
    // `json` is one JSON document without line breaks. Never blocks; an event is dropped for
    // a client that cannot keep up.
    virtual void publish(EventKind kind, std::string_view json) = 0;
    // False while nobody listens: the documents need not be built then. A client that connects
    // later starts with a fresh `state`.
    virtual bool watched() const { return true; }
};

bool constant_time_equal(std::string_view a, std::string_view b);

}  // namespace cuf::http
