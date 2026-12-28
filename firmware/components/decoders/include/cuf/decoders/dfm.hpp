/*
 * DFM (DFM06, DFM09, DFM17, PS15 and their P variants) sonde decoder.
 *
 * Functions for decoding DFM sondes with SX127x chips
 * Copyright (C) 2019 Hansi Reiser, dl9rdz, and the rdz_ttgo_sonde contributors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/DFM.h and RX_FSK/src/DFM.cpp of rdz_ttgo_sonde.
 * The serial number search follows finddnmae() of sondeudp.c in dxlAPRS (Christian Rabler,
 * OE5DXL), the temperature formula the DFM decoder of rs1729/RS (Zilog80) as used in
 * radiosonde_auto_rx.
 * Changes: a cuf::Decoder fed with radio bytes instead of a class that drives the SX1278;
 * the file-static `dfmstate` and the fields of the global SondeData record that the old
 * code wrote are one record per received frequency, kept in the decoder; results are
 * published as a SondeFix whose unknown values are empty.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "cuf/decoder.hpp"
#include "cuf/dsp/dfm.hpp"
#include "cuf/dsp/line_code.hpp"
#include "cuf/sonde.hpp"

namespace cuf {

// What happens to the bytes (as in the old decoder unless noted):
//
//   radio bytes -> BitDeframer::dfm(): 32 bit sync 0x6566A5AA (inverted signal: DFM06/DFM17)
//   or 0x9A995A55 (DFM09), then 33 Manchester decoded bytes -> dsp::dfm_decode_frame():
//   CFG block (7 nibbles) + two DAT blocks (13 nibbles each), Hamming(8,4) corrected.
//   - CFG: one measurement channel or one half of the serial number per frame. The serial
//     and from it the sonde model are known only after several frames (finddfname()).
//   - DAT: block number in the last nibble. 0..4 carry time of day, position and speeds,
//     8 the date. A "cycle" ends with block 8 or when the block number wraps around.
//
// Receive windows (old DFM::receive()): a window ends with the first frame after which
//   - a cycle ended that had blocks 0,1,2,3,4 and a date        -> Ok (NoPosition, see below)
//   - a cycle ended without all of them                           -> Error
//   - five frames were received in this window                    -> Error
// and by timeout otherwise: Error if a frame was received or started in it, else Timeout.
//
// Differences from the old decoder, both in the result code only:
//   - A complete cycle without a valid latitude/longitude is NoPosition (the old code
//     said RX_OK; RxResult::Ok promises a position).
//   - A window that times out after a sync pattern but before the end of that frame is
//     Error as decoder.hpp asks (the old code said RX_TIMEOUT unless a frame was complete).
//
// Knowledge that needs many frames survives reset(): the receiver calls reset() on every
// channel hop, and a DFM needs up to some ten frames for its serial. The decoder therefore
// keeps the complete per-sonde state (serial search, measurement channels, date, block
// bookkeeping and the last decoded values) for the kCacheEntries most recently used
// frequencies, keyed by RxMeta::frequencyHz. A record is created when the first sync
// pattern is found on a frequency (noise does not use up records); the least recently
// selected one is replaced. reset() clears only fix(), frameMeta() and the bit/frame state.
//
// A decoder has no clock. A different sonde on a remembered frequency is recognised the way
// the old code did it on a channel it stayed on (killid()): the serial and all search state
// are dropped when a date block is more than kMaxIdAgeS later than the previous one or any
// amount earlier, or when latitude or longitude jump by more than 0.25 degrees. Until one
// of these is seen, frames are taken as coming from the remembered sonde.
class DfmDecoder final : public Decoder {
public:
    static constexpr std::uint32_t kDefaultRxBandwidthHz = 10400;
    static constexpr std::uint32_t kDefaultAfcBandwidthHz = 20800;
    static constexpr std::uint32_t kBitRate = 2500;
    static constexpr std::uint32_t kWindowMs = 1300;
    static constexpr int kFramesPerWindow = 5;          // UP TO 5 frames, stop at type 8 frame
    static constexpr std::uint32_t kMaxIdAgeS = 1800;   // old MAXIDAGE
    static constexpr std::size_t kCacheEntries = 4;

    explicit DfmDecoder(std::uint32_t rxBandwidthHz = kDefaultRxBandwidthHz,
                        std::uint32_t afcBandwidthHz = kDefaultAfcBandwidthHz);

    SondeType type() const override { return SondeType::Dfm; }
    ReceivePlan plan() const override;
    void reset() override;
    void begin() override;
    FeedStatus feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) override;
    RxResult end(WindowEnd reason) override;
    const SondeFix &fix() const override { return fix_; }
    const RxMeta &frameMeta() const override { return frameMeta_; }

    // True if the frame that was decoded last came with the inverted sync pattern
    // (DFM06/DFM17/PS15); false for DFM09 or before any frame.
    bool inverted() const { return inverse_; }

    // Diagnostics (tests, logs): is there a record for this frequency, and how many exist.
    bool remembers(std::uint32_t frequencyHz) const;
    std::size_t remembered() const;

private:
    // The old `enum DFMSubtype`.
    enum Subtype : std::int8_t { DFM_UNDEF, DFM_UNK, DFM_06, DFM_06P, DFM_PS15, DFM_09, DFM_09P, DFM_17, DFM_17P };

    // The old file-static `dfmstate` (struct st_dfmstat), field for field.
    struct State {
        int idcnt0 = 0;
        int idcnt1 = 0;
        int lastfrid = 0;
        int lastfrcnt = 0;
        std::uint8_t invers = 0;
        std::uint8_t start[50] = {};
        std::uint16_t dat[50 * 2] = {};
        std::uint8_t cnt[50 * 2] = {};
        std::uint16_t good = 0;
        std::uint32_t datesec = 0;
        std::uint8_t frame = 0;
        std::uint8_t posmode = 0;
        std::uint16_t msec = 0;
        std::uint8_t nameregok = 0;
        std::uint8_t nameregtop = 0;
        std::uint8_t lastdat = 0;
        std::uint8_t cycledone = 0;  // 0=no; 1=OK, 2=partially/with errors
        float meas[9] = {};
        std::uint16_t measok = 0;    // Bit-mask showing which meas entries have been received
        std::uint8_t ptu_chan = 0;   // always the max channel. used as subtype before, but 0xC can be DFM09 (with P) or DFM17 (w/o P)
        std::uint8_t sensP = 0;      // P channel in data (0xC DMF09 (but not 0xC DFM17), 0xD DFM17P, 0x8 DFM6P (but not PS15) (0 or 1)
    };

    // The fields of the old SondeData that DFM.cpp wrote, with the old types and meaning
    // (validPos is the old bit mask: 0x01 lat, 0x02 lon, 0x04 alt, 0x08 vs, 0x10 hs,
    // 0x20 dir, 0x40 sats). The have* flags are new: the old record could not tell "never
    // set" from 0.
    struct Data {
        char id[10] = {};
        char ser[12] = {};
        bool validID = false;
        std::int8_t subtype = 0;
        float lat = 0;
        float lon = 0;
        float alt = 0;
        float vs = 0;
        float hs = 0;
        float dir = 0;
        std::uint8_t sats = 0;
        std::uint8_t validPos = 0;
        std::uint32_t time = 0;
        std::uint32_t frame = 0;
        std::uint32_t vframe = 0;
        float temperature = std::numeric_limits<float>::quiet_NaN();  // NaN: not known
        float batteryVoltage = -1;                                    // -1: not known
        bool haveTime = false;
        bool haveFrame = false;
    };

    struct Sonde {
        bool used = false;
        std::uint32_t frequencyHz = 0;
        std::uint32_t lastUse = 0;
        State st;
        Data d;
    };

    int find(std::uint32_t frequencyHz) const;
    int create(std::uint32_t frequencyHz);
    void select(int index);
    void resetFraming();

    void frameDone();
    bool verdict();
    void publish();

    static void killid(Sonde &s);
    static void finddfname(Sonde &s, const std::uint8_t *b);
    static float get_Temp(const Sonde &s);
    static void decodeCFG(Sonde &s, const std::uint8_t *cfg);
    static void decodeDAT(Sonde &s, const std::uint8_t *dat);

    ReceivePlan plan_;

    // per frequency, survives reset()
    std::array<Sonde, kCacheEntries> sondes_{};
    int cur_ = -1;              // record of the frequency being received, -1: none yet
    std::uint32_t useCounter_ = 0;

    // bit and frame state, cleared by reset()
    dsp::BitDeframer deframer_{dsp::BitDeframer::dfm()};
    std::array<std::uint8_t, dsp::kDfmFrameLen> data_{};
    std::uint8_t rxp_ = 0;
    bool inverse_ = false;
    bool haveFrequency_ = false;
    std::uint32_t frequencyHz_ = 0;
    RxMeta headerMeta_{};       // sampled with the chunk that held the sync pattern
    RxMeta lastFrameMeta_{};    // headerMeta_ of the frame decoded last

    // per window
    int frames_ = 0;            // frames completed in this window
    bool headerSeen_ = false;   // a sync pattern was found in this window
    bool latched_ = false;      // the window's verdict is in; fix_ holds the state at that frame
    bool carry_ = false;        // frames_/cycledone already count for the next window
    RxResult latchedResult_ = RxResult::Timeout;

    SondeFix fix_{};
    RxMeta frameMeta_{};
};

}  // namespace cuf
