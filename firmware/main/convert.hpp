// SPDX-License-Identifier: GPL-3.0-or-later
// Settings (cuf::config) to the types the receiver, the decoders and the API use. Pure
// functions, no ESP-IDF includes (host-tested in firmware/test/app_config_test.cpp).
#pragma once

#include <string_view>
#include <vector>

#include "cuf/config.hpp"
#include "cuf/decoder_set.hpp"
#include "cuf/http_provider.hpp"
#include "cuf/receiver.hpp"
#include "cuf/sonde.hpp"

namespace cuf::app {

SondeType toSondeType(config::SondeKind kind);
SondeType toSondeType(http::SondeType type);
config::SondeKind toSondeKind(SondeType type);

// Channel type name of the settings document and the API: "RS41", "RS92", "DFM", "M10M20",
// "M10", "M20", "MP3H".
std::string_view apiTypeName(SondeType type);

// The frequency list as the receiver takes it (same order: channel number = index + 1).
std::vector<Channel> toChannels(const config::Settings &settings);

// scan.follow and scan.altitude_m -> auto-lock rule and threshold; scan.manual_lock_min -> end of manual receive
// to scan after that long without a signal (0 or -1: never); scan.mode and scan.sweep -> the sweep scan;
// spectrum.start_mhz and spectrum.channel_khz -> the spectrum (50 kHz bins over 400..406 MHz
// as in rdz_ttgo_sonde, measured in channel_khz steps; steps below 3 kHz cover only the lower
// part of the band, a spectrum sweep has at most 2405 steps).
ReceiverSettings toReceiverSettings(const config::Settings &settings);

DecoderBandwidths toBandwidths(const config::Settings &settings);

}  // namespace cuf::app
