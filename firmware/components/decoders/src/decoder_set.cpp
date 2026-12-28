// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/decoder_set.hpp"

#include "cuf/decoders/dfm.hpp"
#include "cuf/decoders/m10m20.hpp"
#include "cuf/decoders/mp3h.hpp"
#include "cuf/decoders/rs41.hpp"
#include "cuf/decoders/rs92.hpp"

namespace cuf {

namespace {

struct Entry {
    SondeType type;
    DecoderBandwidth DecoderBandwidths::*bandwidth;
    DecoderFactory make;
};

std::unique_ptr<Decoder> makeRs41Decoder(const DecoderBandwidth &bw) {
    return std::make_unique<Rs41Decoder>(bw.rxHz, bw.afcHz);
}

std::unique_ptr<Decoder> makeDfmDecoder(const DecoderBandwidth &bw) {
    return std::make_unique<DfmDecoder>(bw.rxHz, bw.afcHz);
}

// Without an ephemeris table (Rs92Decoder::setEphemeris) RS92 frames give serial and frame
// number but no position.
std::unique_ptr<Decoder> makeRs92Decoder(const DecoderBandwidth &bw) {
    return std::make_unique<Rs92Decoder>(bw.rxHz, bw.afcHz);
}

std::unique_ptr<Decoder> makeM10M20Decoder(const DecoderBandwidth &bw) {
    return std::make_unique<M10M20Decoder>(SondeType::M10M20, bw.rxHz, bw.afcHz);
}

std::unique_ptr<Decoder> makeMp3hDecoder(const DecoderBandwidth &bw) {
    return std::make_unique<Mp3hDecoder>(bw.rxHz, bw.afcHz);
}

// ==== DECODER TABLE ========================================================================
// One line per channel type. To add a decoder:
//   1. include its header from include/cuf/decoders/ at the top of this file; it declares
//        std::unique_ptr<cuf::Decoder> makeXxxDecoder(const cuf::DecoderBandwidth &);
//   2. replace the `nullptr` of its line with `&makeXxxDecoder`;
//   3. add its sources to ../CMakeLists.txt and to the decoder_set test in
//      scripts/cuf-test.sh.
// M10 and M20 stay nullptr: both are served by the combined M10M20 decoder.
constexpr Entry kDecoderTable[] = {
    {SondeType::Dfm,    &DecoderBandwidths::dfm,    &makeDfmDecoder},
    {SondeType::Rs41,   &DecoderBandwidths::rs41,   &makeRs41Decoder},
    {SondeType::Rs92,   &DecoderBandwidths::rs92,   &makeRs92Decoder},
    {SondeType::M10M20, &DecoderBandwidths::m10m20, &makeM10M20Decoder},
    {SondeType::M10,    &DecoderBandwidths::m10m20, nullptr},
    {SondeType::M20,    &DecoderBandwidths::m10m20, nullptr},
    {SondeType::Mp3h,   &DecoderBandwidths::mp3h,   &makeMp3hDecoder},
};
// ===========================================================================================

static_assert(sizeof(kDecoderTable) / sizeof(kDecoderTable[0]) == kSondeTypeCount,
              "one table line per SondeType");

}  // namespace

DecoderSet::DecoderSet(const DecoderBandwidths &bandwidths) : bandwidths_(bandwidths) {
    for (const Entry &entry : kDecoderTable) {
        if (entry.make != nullptr) {
            decoders_[static_cast<std::size_t>(entry.type)] = entry.make(bandwidths_.*entry.bandwidth);
        }
    }
}

Decoder *DecoderSet::decoderFor(SondeType type) {
    const auto index = static_cast<std::size_t>(type);
    return index < decoders_.size() ? decoders_[index].get() : nullptr;
}

bool DecoderSet::canDecode(SondeType type) const {
    const auto has = [this](SondeType t) {
        const auto index = static_cast<std::size_t>(t);
        return index < decoders_.size() && decoders_[index] != nullptr;
    };
    return has(type) || ((type == SondeType::M10 || type == SondeType::M20) && has(SondeType::M10M20));
}

std::size_t DecoderSet::size() const {
    std::size_t n = 0;
    for (const auto &decoder : decoders_) {
        n += decoder != nullptr ? 1 : 0;
    }
    return n;
}

}  // namespace cuf
