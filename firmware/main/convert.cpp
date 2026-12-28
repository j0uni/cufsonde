// SPDX-License-Identifier: GPL-3.0-or-later
#include "convert.hpp"

#include <algorithm>

namespace cuf::app {

SondeType toSondeType(config::SondeKind kind) {
    switch (kind) {
        case config::SondeKind::Rs41: return SondeType::Rs41;
        case config::SondeKind::Rs92: return SondeType::Rs92;
        case config::SondeKind::Dfm: return SondeType::Dfm;
        case config::SondeKind::M10M20: return SondeType::M10M20;
        case config::SondeKind::M10: return SondeType::M10;
        case config::SondeKind::M20: return SondeType::M20;
        case config::SondeKind::Mp3h: return SondeType::Mp3h;
    }
    return SondeType::Rs41;
}

SondeType toSondeType(http::SondeType type) {
    switch (type) {
        case http::SondeType::Rs41: return SondeType::Rs41;
        case http::SondeType::Rs92: return SondeType::Rs92;
        case http::SondeType::Dfm: return SondeType::Dfm;
        case http::SondeType::M10: return SondeType::M10;
        case http::SondeType::M20: return SondeType::M20;
        case http::SondeType::M10M20: return SondeType::M10M20;
        case http::SondeType::Mp3h: return SondeType::Mp3h;
    }
    return SondeType::Rs41;
}

config::SondeKind toSondeKind(SondeType type) {
    switch (type) {
        case SondeType::Dfm: return config::SondeKind::Dfm;
        case SondeType::Rs41: return config::SondeKind::Rs41;
        case SondeType::Rs92: return config::SondeKind::Rs92;
        case SondeType::M10M20: return config::SondeKind::M10M20;
        case SondeType::M10: return config::SondeKind::M10;
        case SondeType::M20: return config::SondeKind::M20;
        case SondeType::Mp3h: return config::SondeKind::Mp3h;
    }
    return config::SondeKind::Rs41;
}

std::string_view apiTypeName(SondeType type) { return config::to_string(toSondeKind(type)); }

std::vector<Channel> toChannels(const config::Settings &settings) {
    std::vector<Channel> out;
    out.reserve(settings.channels.size());
    for (const config::Channel &in : settings.channels) {
        Channel ch;
        ch.frequencyHz = in.freq_hz;
        ch.type = toSondeType(in.kind);
        ch.active = in.active;
        ch.launchsite.assign(in.name);
        out.push_back(ch);
    }
    return out;
}

ReceiverSettings toReceiverSettings(const config::Settings &settings) {
    ReceiverSettings out;
    out.lockAltitudeM = static_cast<float>(settings.scan.altitude_m);
    out.lockAnySonde = settings.scan.follow == config::Follow::First;
    out.manualLockMs = static_cast<std::uint32_t>(settings.scan.manual_lock_min) * 60000U;

    // The sweep ("pedantic scan"): every step of the band, each configured type.
    const config::ScanSweep &sw = settings.scan.sweep;
    SweepScan &sweep = out.sweepScan;
    sweep.enabled = settings.scan.mode == config::ScanMode::Sweep;
    sweep.startHz = static_cast<std::uint32_t>(sw.start_khz) * 1000U;
    sweep.endHz = static_cast<std::uint32_t>(sw.end_khz) * 1000U;
    sweep.stepHz = static_cast<std::uint32_t>(sw.step_khz) * 1000U;
    sweep.typeCount = std::min(sw.types.size(), sweep.types.size());
    for (std::size_t i = 0; i < sweep.typeCount; ++i) sweep.types[i] = toSondeType(sw.types[i]);

    // rdz Scanner.cpp: the band is stepped in `channelbw` kHz and shown in 50 kHz columns.
    constexpr std::uint32_t kBinHz = 50000;
    constexpr std::uint32_t kSpanHz = 6050000;  // 121 columns from the start frequency
    const std::uint32_t hopHz = static_cast<std::uint32_t>(std::clamp(settings.spectrum.channel_khz, 1, 100)) * 1000U;
    SpectrumSettings &sp = out.spectrum;
    sp.startHz = static_cast<std::uint32_t>(settings.spectrum.start_mhz) * 1000000U;
    sp.hopHz = hopHz;
    sp.samplesPerBin = static_cast<std::uint16_t>(std::max<std::uint32_t>(1, kBinHz / hopHz));
    const std::uint32_t binHz = hopHz * sp.samplesPerBin;
    sp.bins = static_cast<std::uint16_t>(std::clamp<std::uint32_t>((kSpanHz + binHz - 1) / binHz, 1, 121));
    while (std::size_t(sp.bins) * sp.samplesPerBin > kMaxSpectrumHops && sp.bins > 1) --sp.bins;
    return out;
}

DecoderBandwidths toBandwidths(const config::Settings &settings) {
    const auto of = [&settings](config::Family family) {
        const config::Bandwidth &bw = settings.radio.bandwidth[static_cast<std::size_t>(family)];
        return DecoderBandwidth{bw.rx_hz, bw.afc_hz};
    };
    DecoderBandwidths out;
    out.rs41 = of(config::Family::Rs41);
    out.rs92 = of(config::Family::Rs92);
    out.dfm = of(config::Family::Dfm);
    out.m10m20 = of(config::Family::M10M20);
    out.mp3h = of(config::Family::Mp3h);
    return out;
}

}  // namespace cuf::app
