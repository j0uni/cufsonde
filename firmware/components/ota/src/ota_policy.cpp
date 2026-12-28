// SPDX-License-Identifier: GPL-3.0-or-later
#include "ota_policy.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>

namespace cuf::ota {

namespace {
bool alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

template <std::size_t N>
bool token(std::string_view field, char (&out)[N], std::string_view punctuation) {
    if (field.empty() || field.size() >= N || !alnum(field.front())) return false;
    if (!std::all_of(field.begin(), field.end(), [punctuation](char c) {
            return alnum(c) || punctuation.find(c) != std::string_view::npos;
        })) return false;
    std::copy(field.begin(), field.end(), out);
    out[field.size()] = 0;
    return true;
}

bool number(std::string_view field, std::uint32_t& out) {
    if (field.empty() || field.front() < '1' || field.front() > '9') return false;
    const auto end = field.data() + field.size();
    const auto result = std::from_chars(field.data(), end, out);
    return result.ec == std::errc{} && result.ptr == end;
}

bool digest(std::string_view field, Digest& out) {
    if (field.size() != 64 || !std::all_of(field.begin(), field.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        })) return false;
    std::copy(field.begin(), field.end(), out);
    return true;
}
}  // namespace

const char* name(Channel channel) { return channel == Channel::Prod ? "prod" : "dev"; }

bool parse_manifest(std::string_view text, Manifest& out) {
    if (text.empty() || text.size() > kManifestMax || text.back() != '\n') return false;
    text.remove_suffix(1);
    if (text.empty() || text.back() == ' ') return false;
    std::array<std::string_view, 9> fields;
    for (auto& field : fields) {
        const auto split = text.find(' ');
        field = text.substr(0, split);
        if (field.empty()) return false;
        text.remove_prefix(split == text.npos ? text.size() : split + 1);
    }
    Manifest parsed{};
    if (!text.empty() || fields[0] != "CUF2" || (fields[2] != "prod" && fields[2] != "dev") ||
        !token(fields[1], parsed.variant, "-") || !number(fields[3], parsed.sequence) ||
        !token(fields[4], parsed.version, ".-+_") ||
        !number(fields[5], parsed.firmware.size) || !digest(fields[6], parsed.firmware.sha) ||
        !number(fields[7], parsed.pages.size) || !digest(fields[8], parsed.pages.sha)) return false;
    parsed.channel = fields[2] == "prod" ? Channel::Prod : Channel::Dev;
    out = parsed;
    return true;
}

bool newer(const Manifest& release, Channel running_channel, std::uint32_t running_sequence) {
    return release.channel != running_channel || release.sequence > running_sequence;
}

bool allowed_url(std::string_view url) {
    constexpr std::string_view prefix = "https://";
    if (url.size() > kUrlMax || !url.starts_with(prefix)) return false;
    url.remove_prefix(prefix.size());
    const auto slash = url.find('/');
    if (slash == url.npos) return false;
    const auto host = url.substr(0, slash);
    constexpr std::string_view suffix = ".githubusercontent.com";
    if (host != "github.com" && !(host.size() > suffix.size() && host.ends_with(suffix))) return false;
    if (!alnum(host.front()) || host.find("..") != host.npos ||
        !std::all_of(host.begin(), host.end(), [](char c) { return alnum(c) || c == '.' || c == '-'; })) {
        return false;
    }
    return std::all_of(url.begin() + slash, url.end(), [](char c) {
        return c > ' ' && c <= '~' && c != '\\' && c != '#';
    });
}

std::optional<std::uint32_t> age(CheckTime last, std::uint64_t uptime_s, std::uint64_t utc_s) {
    std::uint64_t elapsed;
    if (last.uptime_s) elapsed = uptime_s - *last.uptime_s;
    else if (last.utc_s && utc_s >= last.utc_s) elapsed = utc_s - last.utc_s;
    else return {};
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(elapsed, std::numeric_limits<std::uint32_t>::max()));
}

std::uint32_t check_in(Settings settings, CheckTime last, std::uint64_t uptime_s,
                       std::uint64_t utc_s, unsigned first_s) {
    const auto elapsed = age(last, uptime_s, utc_s);
    const auto boot_wait = uptime_s >= first_s ? 0U : static_cast<unsigned>(first_s - uptime_s);
    if (!elapsed) return boot_wait;
    const unsigned interval = 86400U * (settings.channel == Channel::Dev ? 1 : settings.interval_days);
    const unsigned interval_wait = *elapsed >= interval ? 0 : interval - *elapsed;
    return last.uptime_s ? interval_wait : std::max(boot_wait, interval_wait);
}

bool passing(Error error) {
    return error == Error::Network || error == Error::Memory || error == Error::Size || error == Error::Digest;
}

const char* describe(Error error) {
    switch (error) {
        case Error::None:
        case Error::Missing: return "";
        case Error::Network: return "Could not reach the release server. Check Wi-Fi and try again.";
        case Error::Redirect: return "The release server sent an unsupported download address.";
        case Error::Memory: return "There is not enough free memory to download an update. Try again later.";
        case Error::Signature: return "The release signature could not be verified.";
        case Error::Manifest: return "The release information is invalid.";
        case Error::Target: return "The release is for a different receiver type or channel.";
        case Error::TooLarge: return "The update is too large for this receiver.";
        case Error::Size:
        case Error::Digest: return "The download did not match the release. Try again later.";
        case Error::Rollback: return "This firmware failed here before. Wait for a newer release.";
        case Error::Busy: return "The receiver is busy. The update will wait.";
        case Error::Flash: return "The receiver could not finish writing the update.";
        case Error::Storage: return "The receiver could not save its update history.";
    }
    return "";
}

}  // namespace cuf::ota
