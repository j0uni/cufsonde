// SPDX-License-Identifier: GPL-3.0-or-later
// Request validation and response helpers of the HTTP API. Pure C++ (host-tested in
// components/http/test). Contract: docs/API.md.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

#include "cuf/http_provider.hpp"

namespace cuf::http {

inline constexpr std::size_t kMaxConfigBody = 8192;
inline constexpr std::size_t kMaxControlBody = 512;
inline constexpr double kMinFreqMhz = 400.0;
inline constexpr double kMaxFreqMhz = 406.0;
inline constexpr int kMaxChannels = 50;
inline constexpr int kMaxJsonDepth = 8;

// True when `text` is exactly one JSON object (RFC 8259, nesting at most kMaxJsonDepth,
// valid UTF-8 not checked beyond rejecting raw control characters in strings).
bool json_is_object(std::string_view text);

std::string json_escape(std::string_view text);

// {"error":{"code":..,"message":..[,"field":..]}}
std::string error_json(std::string_view code, std::string_view message,
                       std::string_view field = {});

struct ControlError {
    bool malformed = false;  // true: 400 bad_json, false: 422 invalid
    std::string message;
    std::string field;
};

std::variant<ControlCommand, ControlError> parse_control(std::string_view body);

// "application/json" with optional parameters, case-insensitive.
bool is_json_content_type(std::string_view content_type);

// "application/octet-stream", the only type POST /api/firmware takes. An HTML form cannot
// send it, so a page of another site cannot post without a CORS preflight.
bool is_binary_content_type(std::string_view content_type);

// Value after "Bearer " or empty.
std::string_view bearer_token(std::string_view authorization);

// `origin` is the Origin header ("http://host[:port]"); empty means not sent and passes.
// Host and port must equal the Host header (default port 80 on both sides).
bool origin_matches_host(std::string_view origin, std::string_view host);

// IP literal, single-label name, or a name under a local-only suffix (see docs/API.md).
bool host_is_local(std::string_view host);

enum class PathStatus { Ok, Bad };

struct StaticPath {
    PathStatus status = PathStatus::Bad;
    std::string path;            // starts with '/', query removed, "/" mapped to /index.html
    bool has_extension = false;  // last segment contains a '.'
    bool immutable = false;      // under /assets/
};

StaticPath classify_path(std::string_view uri);

std::string_view mime_type(std::string_view path);

inline constexpr std::string_view kCacheImmutable = "public, max-age=31536000, immutable";
inline constexpr std::string_view kCacheRevalidate = "no-cache";
inline constexpr std::string_view kCsp =
    "default-src 'self'; img-src 'self' data: https:; style-src 'self' 'unsafe-inline'; "
    "connect-src 'self'; frame-ancestors 'none'";

// One Server-Sent Event: "event: <kind>\nid: <seq>\ndata: <json>\n\n". Line breaks inside
// `json` are replaced by spaces so the frame stays one data line.
std::string format_sse(EventKind kind, std::uint32_t seq, std::string_view json);

}  // namespace cuf::http
