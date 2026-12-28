// SPDX-License-Identifier: GPL-3.0-or-later
// The decoders of this build: one instance per sonde type, created once at start from the
// table in src/decoder_set.cpp. The receiver asks for them by channel type.
//
// DecoderSet has the lookup cuf::DecoderProvider (receiver.hpp) asks for but does not derive
// from it: `receiver` depends on `decoders`, not the other way round. The application wraps
// it in a three-line adapter (firmware/main/app.cpp).
//
// Adding a decoder: see the table in src/decoder_set.cpp. No ESP-IDF includes here.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "cuf/decoder.hpp"
#include "cuf/sonde.hpp"

namespace cuf {

// Receiver filter widths of one decoder family. A decoder puts them into its RadioProfile.
struct DecoderBandwidth {
    std::uint32_t rxHz;
    std::uint32_t afcHz;
    friend constexpr bool operator==(const DecoderBandwidth &, const DecoderBandwidth &) = default;
};

// Per family, as in the settings ("radio.bandwidth"). Defaults are those of rdz_ttgo_sonde.
struct DecoderBandwidths {
    DecoderBandwidth rs41{6300, 12500};
    DecoderBandwidth rs92{12500, 12500};
    DecoderBandwidth dfm{10400, 20800};
    DecoderBandwidth m10m20{12500, 20800};
    DecoderBandwidth mp3h{12500, 12500};
    friend constexpr bool operator==(const DecoderBandwidths &, const DecoderBandwidths &) = default;
};

// What a decoder offers to be part of the set: a function that creates it for the
// configured bandwidth of its family. Called once; the decoder lives as long as the set.
using DecoderFactory = std::unique_ptr<Decoder> (*)(const DecoderBandwidth &);

class DecoderSet {
public:
    // Creates every decoder that has a factory in the table.
    explicit DecoderSet(const DecoderBandwidths &bandwidths = {});

    // The decoder for a channel type, always the same object; nullptr when this build has
    // none. SondeType::M10 and M20 have no decoder of their own: the receiver falls back to
    // the combined M10M20 one (see cuf::DecoderProvider).
    Decoder *decoderFor(SondeType type);

    // Whether a channel of this type can be received (M10 and M20 through M10M20).
    bool canDecode(SondeType type) const;

    // Number of decoder objects in the set.
    std::size_t size() const;

    const DecoderBandwidths &bandwidths() const { return bandwidths_; }

private:
    DecoderBandwidths bandwidths_;
    std::array<std::unique_ptr<Decoder>, kSondeTypeCount> decoders_;
};

}  // namespace cuf
