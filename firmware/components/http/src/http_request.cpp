// SPDX-License-Identifier: GPL-3.0-or-later
// Pure request validation for the HTTP API. No ESP-IDF includes.
#include "cuf/http_request.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <utility>

namespace cuf::http {

namespace {

constexpr std::array<std::pair<SondeType, std::string_view>, 7> kTypeNames{{
    {SondeType::Rs41, "RS41"},
    {SondeType::Rs92, "RS92"},
    {SondeType::Dfm, "DFM"},
    {SondeType::M10, "M10"},
    {SondeType::M20, "M20"},
    {SondeType::M10M20, "M10M20"},
    {SondeType::Mp3h, "MP3H"},
}};

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (lower(a[i]) != lower(b[i])) return false;
    }
    return true;
}

bool istarts_with(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && iequals(text.substr(0, prefix.size()), prefix);
}

bool iends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() &&
           iequals(text.substr(text.size() - suffix.size()), suffix);
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool is_hex(char c) {
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// Strict RFC 8259 reader over a string_view. Every method returns false on a syntax error
// and leaves the position unspecified.
class JsonReader {
public:
    explicit JsonReader(std::string_view text) : text_(text) {}

    void skip_ws() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
            ++pos_;
        }
    }

    bool at_end() const { return pos_ >= text_.size(); }
    char peek() const { return at_end() ? '\0' : text_[pos_]; }

    bool consume(char c) {
        if (peek() != c) return false;
        ++pos_;
        return true;
    }

    // Reads a string; when `out` is given, stores the unescaped value (\u escapes above
    // U+007F are kept as '?', control commands only use ASCII).
    bool string(std::string* out) {
        if (!consume('"')) return false;
        while (!at_end()) {
            const char c = text_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') {
                if (out != nullptr) out->push_back(c);
                continue;
            }
            if (at_end()) return false;
            const char e = text_[pos_++];
            char decoded = '\0';
            switch (e) {
                case '"': decoded = '"'; break;
                case '\\': decoded = '\\'; break;
                case '/': decoded = '/'; break;
                case 'b': decoded = '\b'; break;
                case 'f': decoded = '\f'; break;
                case 'n': decoded = '\n'; break;
                case 'r': decoded = '\r'; break;
                case 't': decoded = '\t'; break;
                case 'u': {
                    if (text_.size() - pos_ < 4) return false;
                    unsigned code = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = text_[pos_++];
                        if (!is_hex(h)) return false;
                        code = code * 16 +
                               static_cast<unsigned>(is_digit(h) ? h - '0' : (lower(h) - 'a' + 10));
                    }
                    decoded = (code < 0x80 && code >= 0x20) ? static_cast<char>(code) : '?';
                    break;
                }
                default: return false;
            }
            if (out != nullptr) out->push_back(decoded);
        }
        return false;
    }

    bool number(double* out) {
        const std::size_t start = pos_;
        consume('-');
        if (consume('0')) {
            // no leading zeros
        } else {
            if (!is_digit(peek())) return false;
            while (is_digit(peek())) ++pos_;
        }
        if (consume('.')) {
            if (!is_digit(peek())) return false;
            while (is_digit(peek())) ++pos_;
        }
        if (peek() == 'e' || peek() == 'E') {
            ++pos_;
            if (peek() == '+' || peek() == '-') ++pos_;
            if (!is_digit(peek())) return false;
            while (is_digit(peek())) ++pos_;
        }
        if (out != nullptr) {
            // std::from_chars for double is missing in some host libc++ versions.
            const std::string copy(text_.substr(start, pos_ - start));
            double value = 0.0;
            if (std::sscanf(copy.c_str(), "%lf", &value) != 1) return false;
            *out = value;
        }
        return true;
    }

    bool literal(std::string_view word) {
        if (text_.substr(pos_, word.size()) != word) return false;
        pos_ += word.size();
        return true;
    }

    bool skip_value(int depth) {
        skip_ws();
        switch (peek()) {
            case '{': return skip_object(depth);
            case '[': return skip_array(depth);
            case '"': return string(nullptr);
            case 't': return literal("true");
            case 'f': return literal("false");
            case 'n': return literal("null");
            default: return number(nullptr);
        }
    }

    bool skip_object(int depth) {
        if (depth >= kMaxJsonDepth || !consume('{')) return false;
        skip_ws();
        if (consume('}')) return true;
        for (;;) {
            skip_ws();
            if (!string(nullptr)) return false;
            skip_ws();
            if (!consume(':')) return false;
            if (!skip_value(depth + 1)) return false;
            skip_ws();
            if (consume('}')) return true;
            if (!consume(',')) return false;
        }
    }

    bool skip_array(int depth) {
        if (depth >= kMaxJsonDepth || !consume('[')) return false;
        skip_ws();
        if (consume(']')) return true;
        for (;;) {
            if (!skip_value(depth + 1)) return false;
            skip_ws();
            if (consume(']')) return true;
            if (!consume(',')) return false;
        }
    }

private:
    std::string_view text_;
    std::size_t pos_ = 0;
};

ControlError invalid(std::string message, std::string field = {}) {
    return ControlError{false, std::move(message), std::move(field)};
}

struct HostPort {
    std::string_view host;
    std::string_view port;
};

// "name", "name:port", "[v6]" or "[v6]:port".
HostPort split_host(std::string_view value) {
    value = trim(value);
    if (!value.empty() && value.front() == '[') {
        const std::size_t close = value.find(']');
        if (close == std::string_view::npos) return {};
        HostPort out{value.substr(0, close + 1), "80"};
        const std::string_view rest = value.substr(close + 1);
        if (!rest.empty()) {
            if (rest.front() != ':') return {};
            out.port = rest.substr(1);
        }
        return out;
    }
    const std::size_t colon = value.rfind(':');
    if (colon == std::string_view::npos) return {value, "80"};
    return {value.substr(0, colon), value.substr(colon + 1)};
}

bool is_ipv4(std::string_view host) {
    int parts = 0;
    while (true) {
        std::size_t digits = 0;
        unsigned value = 0;
        while (!host.empty() && is_digit(host.front())) {
            value = value * 10 + static_cast<unsigned>(host.front() - '0');
            host.remove_prefix(1);
            if (++digits > 3) return false;
        }
        if (digits == 0 || value > 255) return false;
        ++parts;
        if (host.empty()) break;
        if (host.front() != '.') return false;
        host.remove_prefix(1);
    }
    return parts == 4;
}

}  // namespace

std::string_view to_string(SondeType type) {
    for (const auto& [value, name] : kTypeNames) {
        if (value == type) return name;
    }
    return "RS41";
}

std::optional<SondeType> sonde_type_from(std::string_view name) {
    for (const auto& [value, text] : kTypeNames) {
        if (text == name) return value;
    }
    return std::nullopt;
}

std::string_view to_string(EventKind kind) {
    switch (kind) {
        case EventKind::State: return "state";
        case EventKind::Receiver: return "receiver";
        case EventKind::Sonde: return "sonde";
        case EventKind::Position: return "position";
        case EventKind::Spectrum: return "spectrum";
    }
    return "state";
}

bool constant_time_equal(std::string_view a, std::string_view b) {
    // Length is not hidden; the loop always covers the longer input.
    const std::size_t n = a.size() > b.size() ? a.size() : b.size();
    unsigned diff = static_cast<unsigned>(a.size() ^ b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char ca = i < a.size() ? static_cast<unsigned char>(a[i]) : 0;
        const unsigned char cb = i < b.size() ? static_cast<unsigned char>(b[i]) : 0;
        diff |= static_cast<unsigned>(ca ^ cb);
    }
    return diff == 0;
}

bool json_is_object(std::string_view text) {
    JsonReader reader(text);
    reader.skip_ws();
    if (reader.peek() != '{') return false;
    if (!reader.skip_object(0)) return false;
    reader.skip_ws();
    return reader.at_end();
}

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (u < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", u);
            out += buf;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string error_json(std::string_view code, std::string_view message, std::string_view field) {
    std::string out = R"({"error":{"code":")";
    out += json_escape(code);
    out += R"(","message":")";
    out += json_escape(message);
    out += '"';
    if (!field.empty()) {
        out += R"(,"field":")";
        out += json_escape(field);
        out += '"';
    }
    out += "}}";
    return out;
}

std::variant<ControlCommand, ControlError> parse_control(std::string_view body) {
    if (!json_is_object(body)) return ControlError{true, "body must be one JSON object", {}};

    std::optional<std::string> cmd;
    std::optional<std::string> type_name;
    std::optional<double> channel;
    std::optional<double> freq;

    JsonReader reader(body);
    reader.skip_ws();
    reader.consume('{');
    reader.skip_ws();
    while (reader.peek() != '}') {
        std::string key;
        reader.skip_ws();
        reader.string(&key);
        reader.skip_ws();
        reader.consume(':');
        reader.skip_ws();
        if (key == "cmd" || key == "type") {
            std::string value;
            if (reader.peek() != '"') return invalid(key + " must be a string", key);
            reader.string(&value);
            auto& slot = key == "cmd" ? cmd : type_name;
            if (slot) return invalid("duplicate key", key);
            slot = std::move(value);
        } else if (key == "channel" || key == "freq") {
            double value = 0.0;
            const char first = reader.peek();
            if (first != '-' && !is_digit(first)) return invalid(key + " must be a number", key);
            reader.number(&value);
            auto& slot = key == "channel" ? channel : freq;
            if (slot) return invalid("duplicate key", key);
            slot = value;
        } else {
            return invalid("unknown key", key);
        }
        reader.skip_ws();
        reader.consume(',');
        reader.skip_ws();
    }

    if (!cmd) return invalid("cmd is required", "cmd");
    ControlCommand out;
    if (*cmd == "scan") {
        out.kind = ControlKind::Scan;
    } else if (*cmd == "receive") {
        out.kind = ControlKind::Receive;
    } else if (*cmd == "spectrum") {
        out.kind = ControlKind::Spectrum;
    } else if (*cmd == "reboot") {
        out.kind = ControlKind::Reboot;
    } else if (*cmd == "update_check") {
        out.kind = ControlKind::UpdateCheck;
    } else if (*cmd == "update_install") {
        out.kind = ControlKind::UpdateInstall;
    } else {
        return invalid("unknown cmd", "cmd");
    }

    if (out.kind != ControlKind::Receive) {
        if (channel) return invalid("channel is only for receive", "channel");
        if (freq) return invalid("freq is only for receive", "freq");
        if (type_name) return invalid("type is only for receive", "type");
        return out;
    }

    if (channel) {
        if (freq || type_name) return invalid("channel cannot be combined with freq/type", "channel");
        if (!std::isfinite(*channel) || *channel != std::floor(*channel) || *channel < 1 ||
            *channel > kMaxChannels) {
            return invalid("channel must be an integer from 1 to 50", "channel");
        }
        out.channel = static_cast<int>(*channel);
        return out;
    }
    if (freq || type_name) {
        if (!freq) return invalid("freq is required with type", "freq");
        if (!type_name) return invalid("type is required with freq", "type");
        if (!std::isfinite(*freq) || *freq < kMinFreqMhz || *freq > kMaxFreqMhz) {
            return invalid("freq must be 400.000 to 406.000 MHz", "freq");
        }
        const auto type = sonde_type_from(*type_name);
        if (!type) return invalid("unknown sonde type", "type");
        out.freq_mhz = *freq;
        out.type = *type;
    }
    return out;
}

bool is_json_content_type(std::string_view content_type) {
    const std::size_t semi = content_type.find(';');
    return iequals(trim(content_type.substr(0, semi)), "application/json");
}

bool is_binary_content_type(std::string_view content_type) {
    const std::size_t semi = content_type.find(';');
    return iequals(trim(content_type.substr(0, semi)), "application/octet-stream");
}

std::string_view bearer_token(std::string_view authorization) {
    authorization = trim(authorization);
    if (!istarts_with(authorization, "Bearer ")) return {};
    return trim(authorization.substr(7));
}

bool origin_matches_host(std::string_view origin, std::string_view host) {
    origin = trim(origin);
    if (origin.empty()) return true;
    std::string_view default_port = "80";
    if (istarts_with(origin, "http://")) {
        origin.remove_prefix(7);
    } else if (istarts_with(origin, "https://")) {
        origin.remove_prefix(8);
        default_port = "443";
    } else {
        return false;  // includes "null"
    }
    HostPort a = split_host(origin);
    const HostPort b = split_host(host);
    if (a.host.empty() || b.host.empty()) return false;
    if (origin.find(':', a.host.size()) == std::string_view::npos) a.port = default_port;
    return iequals(a.host, b.host) && a.port == b.port;
}

bool host_is_local(std::string_view host) {
    const std::string_view name = split_host(host).host;
    if (name.empty()) return false;
    if (name.front() == '[') return name.size() > 2;
    if (is_ipv4(name)) return true;
    for (const char c : name) {
        const bool ok = is_digit(c) || (lower(c) >= 'a' && lower(c) <= 'z') || c == '-' || c == '.';
        if (!ok) return false;
    }
    if (name.find('.') == std::string_view::npos) return true;
    for (const std::string_view suffix : {".local", ".lan", ".home", ".home.arpa", ".internal",
                                          ".localdomain", ".fritz.box"}) {
        if (iends_with(name, suffix)) return true;
    }
    return false;
}

StaticPath classify_path(std::string_view uri) {
    StaticPath out;
    const std::size_t cut = uri.find_first_of("?#");
    if (cut != std::string_view::npos) uri = uri.substr(0, cut);
    if (uri.empty() || uri.front() != '/' || uri.size() > 128) return out;
    for (const char c : uri) {
        if (static_cast<unsigned char>(c) < 0x20 || c == '\\' || c == 0x7f || c == '%') return out;
    }
    if (uri.find("..") != std::string_view::npos || uri.find("//") != std::string_view::npos) {
        return out;
    }
    out.status = PathStatus::Ok;
    out.path = uri == "/" ? std::string("/index.html") : std::string(uri);
    const std::size_t slash = out.path.rfind('/');
    out.has_extension = out.path.find('.', slash) != std::string::npos;
    out.immutable = out.path.rfind("/assets/", 0) == 0;
    return out;
}

std::string_view mime_type(std::string_view path) {
    const std::size_t dot = path.rfind('.');
    const std::string_view ext = dot == std::string_view::npos ? std::string_view{} : path.substr(dot);
    constexpr std::array<std::pair<std::string_view, std::string_view>, 17> kTypes{{
        {".html", "text/html; charset=utf-8"},
        {".js", "text/javascript; charset=utf-8"},
        {".css", "text/css; charset=utf-8"},
        {".json", "application/json"},
        {".svg", "image/svg+xml"},
        {".png", "image/png"},
        {".ico", "image/x-icon"},
        {".txt", "text/plain; charset=utf-8"},
        {".webmanifest", "application/manifest+json"},
        {".woff2", "font/woff2"},
        {".csv", "text/csv; charset=utf-8"},
        {".kml", "application/vnd.google-earth.kml+xml"},
        {".gpx", "application/gpx+xml"},
        {".jpeg", "image/jpeg"},
        {".jpg", "image/jpeg"},
        {".pdf", "application/pdf"},
        {".zip", "application/zip"},
    }};
    for (const auto& [suffix, type] : kTypes) {
        if (iequals(ext, suffix)) return type;
    }
    return "application/octet-stream";
}

std::string format_sse(EventKind kind, std::uint32_t seq, std::string_view json) {
    std::string out;
    out.reserve(json.size() + 48);
    out += "event: ";
    out += to_string(kind);
    out += "\nid: ";
    out += std::to_string(seq);
    out += "\ndata: ";
    for (const char c : json) out.push_back((c == '\n' || c == '\r') ? ' ' : c);
    out += "\n\n";
    return out;
}

}  // namespace cuf::http
