// SPDX-License-Identifier: GPL-3.0-or-later
// HTTP API and static files on esp_http_server. Contract: docs/API.md.
//
// Threads: URI handlers, session close and the event broadcast all run in the server task.
// Other tasks only append to `outbox` under `mutex` and wake the server task with one
// httpd_queue_work() item, so the stream clients are touched by one task only.
#include "cuf/http_server.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <mutex>
#include <utility>
#include <variant>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "cuf/http_request.hpp"

namespace cuf::http {

namespace {

constexpr char kTag[] = "cuf.http";
constexpr std::size_t kMaxStreams = 4;
constexpr std::size_t kMaxPendingBytes = 16 * 1024;   // per stream client
constexpr std::size_t kMaxOutboxBytes = 24 * 1024;    // waiting for the server task
constexpr std::size_t kHeapReserve = 8 * 1024;        // left for the rest of the firmware
constexpr int kMaxBodyTimeouts = 3;                   // file upload: 15 s of silence
constexpr std::int64_t kMaxDrainUs = 30 * 1000 * 1000;
constexpr std::int64_t kMaxLingerUs = 2 * 1000 * 1000;
constexpr std::uint64_t kTickUs = 250 * 1000;
constexpr unsigned kPingTicks = 20;                   // 5 s without any other event

constexpr char kOk[] = "200 OK";
constexpr char kNoContent[] = "204 No Content";
constexpr char kBadRequest[] = "400 Bad Request";
constexpr char kUnauthorized[] = "401 Unauthorized";
constexpr char kForbidden[] = "403 Forbidden";
constexpr char kNotFound[] = "404 Not Found";
constexpr char kTimeout[] = "408 Request Timeout";
constexpr char kTooLarge[] = "413 Content Too Large";
constexpr char kUnsupported[] = "415 Unsupported Media Type";
constexpr char kUnprocessable[] = "422 Unprocessable Content";
constexpr char kUnavailable[] = "503 Service Unavailable";

// Running out of memory restarts the receiver; a missed event does not matter that much.
bool room_for(std::size_t bytes) {
    return heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT) >= bytes + kHeapReserve;
}

struct StreamClient {
    int fd = -1;
    std::string pending;
};

std::string header_value(httpd_req_t* req, const char* name) {
    const std::size_t len = httpd_req_get_hdr_value_len(req, name);
    if (len == 0 || len > 512) return {};
    std::string value(len + 1, '\0');
    if (httpd_req_get_hdr_value_str(req, name, value.data(), value.size()) != ESP_OK) return {};
    value.resize(len);
    return value;
}

esp_err_t send_json(httpd_req_t* req, const char* status, std::string_view body) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    return httpd_resp_send(req, body.data(), static_cast<ssize_t>(body.size()));
}

esp_err_t send_error(httpd_req_t* req, const char* status, std::string_view code,
                     std::string_view message, std::string_view field = {}) {
    return send_json(req, status, error_json(code, message, field));
}

void no_cache_headers(httpd_req_t* req, const char* type) {
    httpd_resp_set_type(req, type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
}

bool send_chunk(httpd_req_t* req, std::string_view data) {
    return httpd_resp_send_chunk(req, data.data(), data.size()) == ESP_OK;
}

std::string attachment(std::string_view name) {
    constexpr std::string_view plain = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.";
    constexpr char hex[] = "0123456789ABCDEF";
    std::string header = "attachment; filename=\"";
    for (const unsigned char c : name) header += c >= 32 && c < 127 ? static_cast<char>(c) : '_';
    header += "\"; filename*=UTF-8''";
    for (const unsigned char c : name) {
        if (plain.find(c) != std::string_view::npos) {
            header += static_cast<char>(c);
        } else {
            header += '%';
            header += hex[c >> 4];
            header += hex[c & 15];
        }
    }
    return header;
}

esp_err_t send_result(httpd_req_t* req, const Result& result) {
    if (result.code == ResultCode::Busy) {
        return send_error(req, kUnavailable, "busy",
                          result.message.empty() ? "receiver is busy" : result.message);
    }
    if (result.code == ResultCode::TooLarge) {
        return send_error(req, kTooLarge, "too_large", result.message);
    }
    if (result.code == ResultCode::NotSupported) {
        return send_error(req, "501 Not Implemented", "not_supported", result.message);
    }
    return send_error(req, kUnprocessable, "invalid",
                      result.message.empty() ? "not acceptable" : result.message, result.field);
}

}  // namespace

struct Server::Impl {
    Provider& provider;
    ServerConfig config;
    httpd_handle_t server = nullptr;
    esp_timer_handle_t timer = nullptr;

    // Server task only.
    std::array<StreamClient, kMaxStreams> clients;
    unsigned quiet_ticks = 0;  // since the last event went out

    // Shared with publishing tasks and the timer task.
    std::mutex mutex;
    std::vector<std::string> outbox;
    std::size_t outbox_bytes = 0;
    bool work_queued = false;
    std::atomic<std::uint32_t> seq{0};
    std::atomic<unsigned> client_count{0};
    std::atomic<unsigned> ticks{0};
    std::atomic<bool> missed{false};     // events were left out: send the whole state again

    Impl(Provider& p, ServerConfig c) : provider(p), config(std::move(c)) {}

    static Impl& of(httpd_req_t* req) { return *static_cast<Impl*>(req->user_ctx); }

    // ---- checks shared by writes and the config read -------------------------------------

    // Sends the error response itself when it returns false.
    bool same_site(httpd_req_t* req) {
        const std::string host = header_value(req, "Host");
        if (!host_is_local(host) || !origin_matches_host(header_value(req, "Origin"), host)) {
            send_error(req, kForbidden, "cross_origin", "request must come from the receiver's own page");
            return false;
        }
        return true;
    }

    bool token_ok(httpd_req_t* req) {
        const std::string auth = header_value(req, "Authorization");
        if (provider.write_allowed(bearer_token(auth))) return true;
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Bearer");
        send_error(req, kUnauthorized, "token_required", "write token required");
        return false;
    }

    // Reads a JSON body of at most `limit` bytes. On failure the response has been sent and
    // the caller returns ESP_FAIL so the connection (with its unread body) is closed.
    bool read_body(httpd_req_t* req, std::size_t limit, std::string& body) {
        if (!is_json_content_type(header_value(req, "Content-Type"))) {
            send_error(req, kUnsupported, "content_type", "Content-Type must be application/json");
            return false;
        }
        if (req->content_len > limit) {
            send_error(req, kTooLarge, "too_large", "request body too large");
            return false;
        }
        body.resize(req->content_len);
        std::size_t got = 0;
        while (got < body.size()) {
            const int n = httpd_req_recv(req, body.data() + got, body.size() - got);
            if (n <= 0) {
                if (n == HTTPD_SOCK_ERR_TIMEOUT) {
                    send_error(req, kTimeout, "timeout", "request body not received in time");
                }
                return false;
            }
            got += static_cast<std::size_t>(n);
        }
        return true;
    }

    // A handler that fails has answered without reading the whole body. Closing the socket then
    // resets the connection, and the client loses the answer (a 401 looks like a lost network).
    // So: end our side, and take in what still comes until the client closes, for a short time.
    template <esp_err_t (*Handler)(httpd_req_t*)>
    static esp_err_t answer_first(httpd_req_t* req) {
        const esp_err_t result = Handler(req);
        if (result == ESP_OK) return result;
        const int fd = httpd_req_to_sockfd(req);
        if (fd < 0 || ::shutdown(fd, SHUT_WR) != 0) return result;
        const std::int64_t until = esp_timer_get_time() + kMaxLingerUs;
        std::array<char, 1024> sink;
        while (esp_timer_get_time() < until) {
            const ssize_t n = ::recv(fd, sink.data(), sink.size(), MSG_DONTWAIT);
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) break;
            if (n < 0) vTaskDelay(pdMS_TO_TICKS(10));
        }
        return result;
    }

    // ---- API handlers --------------------------------------------------------------------

    static esp_err_t get_state(httpd_req_t* req) {
        return send_json(req, kOk, of(req).provider.state_json());
    }

    static esp_err_t get_config(httpd_req_t* req) {
        Impl& self = of(req);
        if (!self.same_site(req) || !self.token_ok(req)) return ESP_OK;
        return send_json(req, kOk, self.provider.config_json());
    }

    static esp_err_t sd_error(httpd_req_t* req, SdRead result, bool started) {
        if (started || result == SdRead::Disconnected) return ESP_FAIL;
        if (result == SdRead::Missing) {
            return send_error(req, kNotFound, "not_found", "SD card or path not found");
        }
        return send_error(req, kUnavailable, "busy", "could not read the SD card");
    }

    static esp_err_t get_files(httpd_req_t* req) {
        Impl& self = of(req);
        if (!self.same_site(req) || !self.token_ok(req)) return ESP_OK;
        std::string_view uri(req->uri);
        const auto query = uri.find('?');
        uri = query == std::string_view::npos ? "path=/" : uri.substr(query + 1);
        const auto path = uri.starts_with("path=") && uri.find('&') == std::string_view::npos
            ? decodeSdPath(uri.substr(5), true) : std::nullopt;
        if (!path) return send_error(req, kBadRequest, "invalid_path", "invalid SD card path");

        no_cache_headers(req, "application/json");
        std::string chunk = R"({"entries":[)";
        bool started = false, first = true, more = false;
        const auto result = self.provider.list_files(*path, [&](const SdEntry& entry) {
            if (!first) chunk += ',';
            first = false;
            chunk += R"({"name":")";
            chunk += json_escape(entry.name);
            chunk += R"(","size":)";
            chunk += std::to_string(entry.size);
            chunk += entry.folder ? R"(,"folder":true,"time":)" : R"(,"folder":false,"time":)";
            chunk += entry.time ? std::to_string(*entry.time) : "null";
            chunk += '}';
            if (chunk.size() < 512) return true;
            started = true;
            const bool ok = send_chunk(req, chunk);
            chunk.clear();
            return ok;
        }, more);
        if (result != SdRead::Ok) return sd_error(req, result, started);
        chunk += more ? R"(],"more":true})" : R"(],"more":false})";
        if (!send_chunk(req, chunk)) return ESP_FAIL;
        return httpd_resp_send_chunk(req, nullptr, 0);
    }

    static esp_err_t get_file(httpd_req_t* req) {
        Impl& self = of(req);
        if (!self.same_site(req) || !self.token_ok(req)) return ESP_OK;
        std::string_view uri(req->uri);
        uri = uri.substr(0, uri.find('?'));
        const auto path = decodeSdPath(uri.substr(std::string_view("/api/files").size()));
        if (!path || *path == "/") return send_error(req, kBadRequest, "invalid_path", "invalid SD card path");
        const auto name = std::string_view(*path).substr(path->rfind('/') + 1);
        const auto disposition = attachment(name);
        const auto headers = [&]() {
            no_cache_headers(req, mime_type(name).data());
            httpd_resp_set_hdr(req, "Content-Disposition", disposition.c_str());
        };
        bool started = false;
        const auto result = self.provider.download_file(*path, [&](std::string_view bytes) {
            if (!started) headers();
            started = true;
            return send_chunk(req, bytes);
        });
        if (result != SdRead::Ok) return sd_error(req, result, started);
        if (!started) headers();
        return httpd_resp_send_chunk(req, nullptr, 0);
    }

    static esp_err_t live_kml(httpd_req_t* req) {
        const auto host = header_value(req, "Host");
        // An absolute URL also works when a downloaded network link is opened from disk.
        if (!host_is_local(host) || host.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.:[]") != std::string::npos) {
            return send_error(req, kForbidden, "cross_origin", "open this link from the receiver's address");
        }
        no_cache_headers(req, "application/vnd.google-earth.kml+xml");
        httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=live.kml");
        std::string kml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<kml xmlns=\"http://www.opengis.net/kml/2.2\"><NetworkLink><name>CUFSonde</name><Link>"
            "<href>http://";
        kml += host;
        kml += "/dynamic.kml</href><refreshMode>onInterval</refreshMode>"
               "<refreshInterval>10</refreshInterval></Link></NetworkLink></kml>";
        return httpd_resp_send(req, kml.data(), kml.size());
    }

    static esp_err_t dynamic_kml(httpd_req_t* req) {
        no_cache_headers(req, "application/vnd.google-earth.kml+xml");
        if (!of(req).provider.dynamic_kml([&](std::string_view chunk) { return send_chunk(req, chunk); })) {
            return ESP_FAIL;
        }
        return httpd_resp_send_chunk(req, nullptr, 0);
    }

    static esp_err_t put_config(httpd_req_t* req) {
        Impl& self = of(req);
        if (!self.same_site(req) || !self.token_ok(req)) return ESP_FAIL;
        std::string body;
        if (!self.read_body(req, kMaxConfigBody, body)) return ESP_FAIL;
        if (!json_is_object(body)) {
            return send_error(req, kBadRequest, "bad_json", "body must be one JSON object");
        }
        const ConfigResult applied = self.provider.apply_config(body);
        if (applied.result.code != ResultCode::Ok) return send_result(req, applied.result);
        std::string out = R"({"ok":true,"restartRequired":)";
        out += applied.restart_required ? "true" : "false";
        out += R"(,"config":)";
        out += self.provider.config_json();
        out += '}';
        return send_json(req, kOk, out);
    }

    static esp_err_t post_control(httpd_req_t* req) {
        Impl& self = of(req);
        if (!self.same_site(req) || !self.token_ok(req)) return ESP_FAIL;
        std::string body;
        if (!self.read_body(req, kMaxControlBody, body)) return ESP_FAIL;
        const auto parsed = parse_control(body);
        if (const auto* error = std::get_if<ControlError>(&parsed)) {
            if (error->malformed) return send_error(req, kBadRequest, "bad_json", error->message);
            return send_error(req, kUnprocessable, "invalid", error->message, error->field);
        }
        const Result result = self.provider.control(std::get<ControlCommand>(parsed));
        if (result.code != ResultCode::Ok) return send_result(req, result);
        return send_json(req, kOk, R"({"ok":true})");
    }

    // The upload occupies the server task from start to end: other requests and the event
    // streams wait. Reception goes on, with gaps while a flash sector is erased.
    template <FirmwareResult (Provider::*Install)(std::size_t, const BodyReader&)>
    static esp_err_t post_file(httpd_req_t* req) {
        Impl& self = of(req);
        if (!self.same_site(req)) return ESP_FAIL;
        if (!self.provider.token_configured()) {
            send_error(req, kForbidden, "token_not_set",
                       "set a write token in the settings first; updates are not accepted without one");
            return ESP_FAIL;
        }
        if (!self.token_ok(req)) return ESP_FAIL;
        if (!is_binary_content_type(header_value(req, "Content-Type"))) {
            send_error(req, kUnsupported, "content_type", "Content-Type must be application/octet-stream");
            return ESP_FAIL;
        }
        if (req->content_len == 0) {
            send_error(req, kBadRequest, "no_body", "send the file as the request body, with its length");
            return ESP_FAIL;
        }
        self.close_streams();
        std::size_t left = req->content_len;
        bool lost = false;
        const BodyReader read = [&](std::uint8_t* out, std::size_t cap) -> int {
            cap = std::min(cap, left);
            if (lost || cap == 0) return 0;
            for (int silent = 0; silent < kMaxBodyTimeouts;) {
                const int n = httpd_req_recv(req, reinterpret_cast<char*>(out), cap);
                if (n > 0) {
                    left -= static_cast<std::size_t>(n);
                    return n;
                }
                if (n != HTTPD_SOCK_ERR_TIMEOUT) break;
                ++silent;
            }
            lost = true;
            return 0;
        };
        const FirmwareResult done = (self.provider.*Install)(req->content_len, read);
        if (lost) {
            send_error(req, kTimeout, "timeout", "the file was not received completely");
            return ESP_FAIL;
        }
        if (done.result.code == ResultCode::Ok) {
            std::string out = R"({"ok":true,)";
            if (!done.version.empty()) out += R"("version":")" + json_escape(done.version) + R"(",)";
            out += R"("build":")" + json_escape(done.build) + R"("})";
            return send_json(req, kOk, out);
        }
        // A client that is still sending sees a closed connection instead of the reason, so
        // take in the rest of a refused file. Not for one that is far too large.
        if (done.result.code != ResultCode::TooLarge) {
            std::array<std::uint8_t, 1024> sink;
            const std::int64_t until = esp_timer_get_time() + kMaxDrainUs;
            while (left > 0 && esp_timer_get_time() < until && read(sink.data(), sink.size()) > 0) {
            }
        }
        send_result(req, done.result);
        return left == 0 ? ESP_OK : ESP_FAIL;
    }

    static esp_err_t get_spectrum(httpd_req_t* req) {
        const auto spectrum = of(req).provider.spectrum_json();
        if (!spectrum) {
            httpd_resp_set_status(req, kNoContent);
            httpd_resp_set_hdr(req, "Cache-Control", "no-store");
            return httpd_resp_send(req, nullptr, 0);
        }
        return send_json(req, kOk, *spectrum);
    }

    static esp_err_t api_not_found(httpd_req_t* req) {
        return send_error(req, kNotFound, "not_found", "no such API path");
    }

    // ---- event stream --------------------------------------------------------------------

    void drop(StreamClient& client) {
        const int fd = client.fd;
        client.fd = -1;
        client.pending.clear();
        client.pending.shrink_to_fit();
        client_count.fetch_sub(1);
        httpd_sess_trigger_close(server, fd);
    }

    // An upload keeps this task busy for half a minute, and events would only pile up. The pages
    // connect again by themselves and then get the whole state.
    void close_streams() {
        for (auto& client : clients) {
            if (client.fd >= 0) drop(client);
        }
        const std::lock_guard lock(mutex);
        std::vector<std::string>().swap(outbox);
        outbox_bytes = 0;
    }

    // Writes what the socket takes right now; never waits for a slow client.
    void flush(StreamClient& client) {
        while (!client.pending.empty()) {
            const ssize_t n = ::send(client.fd, client.pending.data(), client.pending.size(),
                                     MSG_DONTWAIT);
            if (n > 0) {
                client.pending.erase(0, static_cast<std::size_t>(n));
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
            drop(client);
            return;
        }
        client.pending.shrink_to_fit();
        httpd_sess_update_lru_counter(server, client.fd);
    }

    // Only what the socket does not take now is kept.
    void enqueue(StreamClient& client, std::string_view frame) {
        flush(client);
        if (client.fd < 0) return;
        while (client.pending.empty() && !frame.empty()) {
            const ssize_t n = ::send(client.fd, frame.data(), frame.size(), MSG_DONTWAIT);
            if (n > 0) {
                frame.remove_prefix(static_cast<std::size_t>(n));
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            drop(client);
            return;
        }
        if (frame.empty()) return;
        const std::size_t size = client.pending.size() + frame.size();
        if (size > kMaxPendingBytes || !room_for(size)) {
            ESP_LOGW(kTag, "stream client %d too slow, closing", client.fd);
            drop(client);
            return;
        }
        client.pending.reserve(size);
        client.pending += frame;
    }

    static esp_err_t get_events(httpd_req_t* req) {
        Impl& self = of(req);
        const int fd = httpd_req_to_sockfd(req);
        StreamClient* slot = nullptr;
        for (auto& client : self.clients) {
            if (client.fd == fd) return ESP_OK;  // already streaming on this connection
            if (client.fd < 0 && slot == nullptr) slot = &client;
        }
        if (slot == nullptr) {
            httpd_resp_set_hdr(req, "Retry-After", "5");
            return send_error(req, kUnavailable, "busy", "too many event streams");
        }
        // No Content-Length and no chunking: the stream ends when the connection closes.
        static constexpr char kHead[] =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/event-stream\r\n"
            "Cache-Control: no-store\r\n"
            "X-Content-Type-Options: nosniff\r\n"
            "Connection: close\r\n\r\n";
        if (httpd_send(req, kHead, sizeof(kHead) - 1) < 0) return ESP_FAIL;
        slot->fd = fd;
        slot->pending.clear();
        self.client_count.fetch_add(1);
        std::string first = "retry: 3000\n\n";
        first += format_sse(EventKind::State, self.seq.load(), self.provider.state_json());
        self.enqueue(*slot, first);
        return ESP_OK;
    }

    // Server task: deliver queued events, retry unsent bytes, keep idle streams alive.
    static void pump(void* arg) {
        Impl& self = *static_cast<Impl*>(arg);
        std::vector<std::string> frames;
        {
            const std::lock_guard lock(self.mutex);
            frames.swap(self.outbox);
            self.outbox_bytes = 0;
            self.work_queued = false;
        }
        const unsigned ticks = self.ticks.exchange(0);
        self.quiet_ticks = frames.empty() ? self.quiet_ticks + ticks : 0;
        const bool ping = self.quiet_ticks >= kPingTicks;
        if (ping) self.quiet_ticks = 0;
        if (self.missed.exchange(false) && self.client_count.load() > 0) {
            frames.push_back(format_sse(EventKind::State, self.seq.load(), self.provider.state_json()));
        }
        for (auto& frame : frames) {
            for (auto& client : self.clients) {
                if (client.fd >= 0) self.enqueue(client, frame);
            }
            std::string().swap(frame);  // before the next one may need the memory
        }
        for (auto& client : self.clients) {
            if (client.fd < 0) continue;
            if (client.fd >= 0 && ping) self.enqueue(client, "event: ping\ndata: {}\n\n");
            if (client.fd >= 0) self.flush(client);
        }
    }

    // Any task. Caller holds `mutex`.
    void wake_locked() {
        if (work_queued || server == nullptr) return;
        if (httpd_queue_work(server, &Impl::pump, this) == ESP_OK) work_queued = true;
    }

    static void on_tick(void* arg) {
        Impl& self = *static_cast<Impl*>(arg);
        if (self.client_count.load() == 0) return;
        self.ticks.fetch_add(1);
        const std::lock_guard lock(self.mutex);
        self.wake_locked();
    }

    static void on_close(httpd_handle_t handle, int fd) {
        auto* self = static_cast<Impl*>(httpd_get_global_user_ctx(handle));
        if (self != nullptr) {
            for (auto& client : self->clients) {
                if (client.fd != fd) continue;
                client.fd = -1;
                client.pending.clear();
                self->client_count.fetch_sub(1);
            }
        }
        ::close(fd);
    }

    // ---- static files --------------------------------------------------------------------

    std::FILE* open_file(const std::string& path, bool& gzip) const {
        std::string full = config.static_root + path + ".gz";
        if (std::FILE* f = std::fopen(full.c_str(), "rb")) {
            gzip = true;
            return f;
        }
        full.resize(full.size() - 3);
        gzip = false;
        return std::fopen(full.c_str(), "rb");
    }

    static esp_err_t get_static(httpd_req_t* req) {
        Impl& self = of(req);
        StaticPath target = classify_path(req->uri);
        if (target.status != PathStatus::Ok) {
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad path");
        }
        if (target.path == "/api" || target.path.rfind("/api/", 0) == 0) return api_not_found(req);

        bool gzip = false;
        std::FILE* file = self.config.static_root.empty() ? nullptr : self.open_file(target.path, gzip);
        if (file == nullptr && !target.has_extension && !self.config.static_root.empty()) {
            target.path = "/index.html";
            target.immutable = false;
            file = self.open_file(target.path, gzip);
        }
        if (file == nullptr) {
            // The page itself is missing: say why instead of a bare 404, so a receiver that
            // was flashed without the web UI image is recognised as such.
            const bool page = target.path == "/index.html" || !target.has_extension;
            return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND,
                                       page ? "CUFSonde: the web UI files are not installed on this receiver "
                                              "(storage partition empty or not readable). The API under /api/ "
                                              "works; send webui.bin to /api/pages or flash the "
                                              "complete installer image to get the pages."
                                            : "not found");
        }

        const std::string_view type = mime_type(target.path);
        httpd_resp_set_type(req, type.data());
        httpd_resp_set_hdr(req, "Cache-Control",
                           (target.immutable ? kCacheImmutable : kCacheRevalidate).data());
        httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
        if (gzip) httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        if (type.starts_with("text/html")) {
            httpd_resp_set_hdr(req, "Content-Security-Policy", kCsp.data());
        }

        std::array<char, 1024> buffer;
        esp_err_t err = ESP_OK;
        for (;;) {
            const std::size_t n = std::fread(buffer.data(), 1, buffer.size(), file);
            if (n == 0) break;
            err = httpd_resp_send_chunk(req, buffer.data(), static_cast<ssize_t>(n));
            if (err != ESP_OK) break;
        }
        std::fclose(file);
        if (err != ESP_OK) return ESP_FAIL;  // client gone or too slow: close the connection
        return httpd_resp_send_chunk(req, nullptr, 0);
    }

    // ---- lifecycle -----------------------------------------------------------------------

    esp_err_t add(const char* uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t*)) {
        httpd_uri_t route{};
        route.uri = uri;
        route.method = method;
        route.handler = handler;
        route.user_ctx = this;
        return httpd_register_uri_handler(server, &route);
    }

    esp_err_t start() {
        if (server != nullptr) return ESP_OK;
        httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
        cfg.server_port = config.port;
        cfg.stack_size = 8192;
        cfg.max_uri_handlers = 18;
        cfg.max_open_sockets = 7;
        cfg.lru_purge_enable = true;
        cfg.recv_wait_timeout = 5;
        cfg.send_wait_timeout = 5;
        cfg.uri_match_fn = httpd_uri_match_wildcard;
        cfg.global_user_ctx = this;
        cfg.global_user_ctx_free_fn = [](void*) {};  // owned by Server, not by httpd
        cfg.close_fn = &Impl::on_close;

        httpd_handle_t handle = nullptr;
        esp_err_t err = httpd_start(&handle, &cfg);
        if (err != ESP_OK) return err;
        {
            const std::lock_guard lock(mutex);
            server = handle;
        }

        const std::array<esp_err_t, 18> results{
            add("/api/state", HTTP_GET, &Impl::get_state),
            add("/api/config", HTTP_GET, &Impl::get_config),
            add("/api/config", HTTP_PUT, &Impl::answer_first<&Impl::put_config>),
            add("/api/control", HTTP_POST, &Impl::answer_first<&Impl::post_control>),
            add("/api/firmware", HTTP_POST, &Impl::answer_first<&Impl::post_file<&Provider::install_firmware>>),
            add("/api/pages", HTTP_POST, &Impl::answer_first<&Impl::post_file<&Provider::install_pages>>),
            add("/api/spectrum", HTTP_GET, &Impl::get_spectrum),
            add("/api/events", HTTP_GET, &Impl::get_events),
            add("/api/files", HTTP_GET, &Impl::get_files),
            add("/api/files/*", HTTP_GET, &Impl::get_file),
            add("/live.kml", HTTP_GET, &Impl::live_kml),
            add("/dynamic.kml", HTTP_GET, &Impl::dynamic_kml),
            add("/api/*", HTTP_GET, &Impl::api_not_found),
            add("/api/*", HTTP_POST, &Impl::api_not_found),
            add("/api/*", HTTP_PUT, &Impl::api_not_found),
            add("/api/*", HTTP_DELETE, &Impl::api_not_found),
            add("/api/*", HTTP_PATCH, &Impl::api_not_found),
            add("/*", HTTP_GET, &Impl::get_static),
        };
        for (const esp_err_t result : results) {
            if (result != ESP_OK) err = result;
        }

        if (err == ESP_OK) {
            esp_timer_create_args_t args{};
            args.callback = &Impl::on_tick;
            args.arg = this;
            args.name = "cuf_http";
            err = esp_timer_create(&args, &timer);
            if (err == ESP_OK) err = esp_timer_start_periodic(timer, kTickUs);
        }
        if (err != ESP_OK) {
            stop();
            return err;
        }
        ESP_LOGI(kTag, "listening on port %u, files from %s", static_cast<unsigned>(config.port),
                 config.static_root.empty() ? "(none)" : config.static_root.c_str());
        return ESP_OK;
    }

    void stop() {
        if (timer != nullptr) {
            esp_timer_stop(timer);
            esp_timer_delete(timer);
            timer = nullptr;
        }
        httpd_handle_t handle = nullptr;
        {
            const std::lock_guard lock(mutex);
            std::swap(handle, server);
            outbox.clear();
            outbox_bytes = 0;
            work_queued = false;
        }
        if (handle != nullptr) httpd_stop(handle);  // closes every session through on_close
    }

    void publish(EventKind kind, std::string_view json) {
        const std::uint32_t id = seq.fetch_add(1) + 1;
        if (client_count.load() == 0) return;
        if (!room_for(json.size())) {
            missed.store(true);
            return;
        }
        std::string frame = format_sse(kind, id, json);
        const std::lock_guard lock(mutex);
        if (server == nullptr) return;
        if (outbox_bytes + frame.size() > kMaxOutboxBytes) {
            missed.store(true);
            ESP_LOGW(kTag, "event outbox full, dropping %s", to_string(kind).data());
            return;
        }
        outbox_bytes += frame.size();
        outbox.push_back(std::move(frame));
        wake_locked();
    }
};

Server::Server(Provider& provider, ServerConfig config)
    : impl_(std::make_unique<Impl>(provider, std::move(config))) {}

Server::~Server() { impl_->stop(); }

esp_err_t Server::start() { return impl_->start(); }

void Server::stop() { impl_->stop(); }

bool Server::running() const { return impl_->server != nullptr; }

bool Server::watched() const { return impl_->client_count.load() > 0; }

void Server::publish(EventKind kind, std::string_view json) { impl_->publish(kind, json); }

}  // namespace cuf::http
