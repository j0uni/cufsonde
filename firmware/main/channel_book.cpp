// SPDX-License-Identifier: GPL-3.0-or-later
#include "channel_book.hpp"

#include <algorithm>
#include <string>

namespace cuf::app {

namespace {

bool isMxx(SondeType t) { return t == SondeType::M10M20 || t == SondeType::M10 || t == SondeType::M20; }

void label(Channel &ch, std::string_view serial) {
    // rdz_ttgo_sonde marks imported entries with '@' (ShFreqImport::setLabel).
    std::string text = "@";
    text += serial.empty() ? std::string_view("found") : serial;
    ch.launchsite.assign(text);
}

}  // namespace

bool ChannelBook::sameFamily(SondeType a, SondeType b) { return a == b || (isMxx(a) && isMxx(b)); }

bool ChannelBook::covers(const Channel &ch, std::uint32_t frequencyHz, SondeType type) const {
    const std::uint32_t apart = ch.frequencyHz > frequencyHz ? ch.frequencyHz - frequencyHz : frequencyHz - ch.frequencyHz;
    return apart <= kToleranceHz && sameFamily(ch.type, type);
}

void ChannelBook::setStored(std::vector<Channel> stored) {
    stored_ = std::move(stored);
    std::erase_if(found_, [this](const Found &f) {
        return std::any_of(stored_.begin(), stored_.end(), [&](const Channel &s) {
            return s.active && covers(s, f.channel.frequencyHz, f.channel.type);
        });
    });
}

bool ChannelBook::note(std::uint32_t frequencyHz, SondeType type, std::string_view serial, std::uint32_t nowMs) {
    if (frequencyHz == 0) return false;
    for (const Channel &s : stored_) {
        if (s.active && covers(s, frequencyHz, type)) return false;  // already in the round
    }
    for (Found &f : found_) {
        if (!covers(f.channel, frequencyHz, type)) continue;
        f.seenMs = nowMs;
        // A later sonde on the same frequency takes the label over.
        const Text<18> before = f.channel.launchsite;
        if (!serial.empty()) label(f.channel, serial);
        return before.view() != f.channel.launchsite.view();
    }
    Found entry;
    entry.channel.frequencyHz = frequencyHz;
    entry.channel.type = type;
    entry.channel.active = true;
    label(entry.channel, serial);
    entry.seenMs = nowMs;
    if (found_.size() >= kMaxFound) {
        // Full: the one not seen for the longest time makes room.
        const auto oldest = std::max_element(found_.begin(), found_.end(), [nowMs](const Found &a, const Found &b) {
            return std::uint32_t(nowMs - a.seenMs) < std::uint32_t(nowMs - b.seenMs);
        });
        found_.erase(oldest);
    }
    found_.push_back(entry);
    return true;
}

bool ChannelBook::expire(std::uint32_t nowMs, std::uint32_t maxAgeMs) {
    return std::erase_if(found_, [=](const Found &f) { return std::uint32_t(nowMs - f.seenMs) >= maxAgeMs; }) > 0;
}

bool ChannelBook::clearFound() {
    const bool had = !found_.empty();
    found_.clear();
    return had;
}

std::vector<Channel> ChannelBook::list() const {
    std::vector<Channel> out = stored_;
    for (const Found &f : found_) out.push_back(f.channel);
    return out;
}

std::vector<Channel> ChannelBook::found() const {
    std::vector<Channel> out;
    out.reserve(found_.size());
    for (const Found &f : found_) out.push_back(f.channel);
    return out;
}

std::size_t ChannelBook::scannedCount() const {
    return found_.size() +
           static_cast<std::size_t>(std::count_if(stored_.begin(), stored_.end(), [](const Channel &c) { return c.active; }));
}

}  // namespace cuf::app
