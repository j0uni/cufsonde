/*
 * RS92 (Vaisala RS92-SGP) radiosonde decoder
 * Copyright (C) 2019 Hansi Reiser, dl9rdz
 *
 * SPDX-License-Identifier:	GPL-2.0+
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/RS92.h and RX_FSK/src/RS92.cpp of rdz_ttgo_sonde.
 * Changes: a cuf::Decoder that is fed raw radio bytes instead of reading the SX1278 FIFO;
 * the file-scope state became members; the GPS solver (cuf/gps/rs92gps.hpp, GPL-3.0, after
 * rs1729/RS rs92gps.c) is a member instead of a set of globals and gets its ephemerides from
 * the application; the block check sums are verified, a frame without a valid configuration
 * block is an error and a GPS block that fails its check is not used; a position is only
 * reported when the solver produced one from this frame; values that were not decoded are
 * empty instead of 0.
 *
 * An RS92 sends raw GPS measurements (pseudoranges of up to 12 satellites), not a
 * position. The position is computed here and needs the broadcast ephemerides of the day
 * (a RINEX navigation file, see cuf/gps/rinex.hpp). Without them the decoder still reports
 * serial and frame number, with RxResult::NoPosition.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "cuf/decoder.hpp"
#include "cuf/dsp/line_code.hpp"
#include "cuf/gps/rinex.hpp"
#include "cuf/gps/rs92gps.hpp"

namespace cuf {

// Large (the GPS solver keeps per-satellite tables): create it once as a long-lived object,
// never on a task stack.
class Rs92Decoder final : public Decoder {
public:
    static constexpr std::uint32_t kDefaultRxBandwidthHz = 12500;
    static constexpr std::uint32_t kDefaultAfcBandwidthHz = 12500;
    static constexpr std::uint32_t kWindowMs = 1000;
    static constexpr std::size_t kFrameLen = 240;

    explicit Rs92Decoder(std::uint32_t rxBandwidthHz = kDefaultRxBandwidthHz,
                         std::uint32_t afcBandwidthHz = kDefaultAfcBandwidthHz);

    /// Broadcast ephemerides for the position solution, or nullptr for none. The table is
    /// not copied: the application owns it and keeps it alive. It changes the table only
    /// while it holds `mutex`, or never while frames are decoded. Survives reset().
    void setEphemeris(const gps::EphemerisTable *table, std::mutex *mutex = nullptr) { gps_.set_ephemeris(table, mutex); }
    bool hasEphemeris() const { return gps_.has_ephemeris(); }

    /// Height above the ellipsoid [m] assumed for the fix from exactly three satellites
    /// (`rs92.alt2d` of the old configuration; the station height is a sensible value).
    void setAlt2d(int metres) { alt2d_ = metres; }
    int alt2d() const { return alt2d_; }

    /// Speed, heading and climb from the Doppler values of the four satellites of the
    /// position solution (rs92gps.c `--vel4`). Off by default as in the old firmware, which
    /// reported no motion for RS92.
    void setDopplerVelocity(bool on) { gps_.set_velocity(on ? gps::Rs92Velocity::Doppler : gps::Rs92Velocity::Off); velocity_ = on; }

    SondeType type() const override { return SondeType::Rs92; }
    ReceivePlan plan() const override;
    void reset() override;
    void begin() override;
    FeedStatus feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) override;
    RxResult end(WindowEnd reason) override;
    const SondeFix &fix() const override { return fix_; }
    const RxMeta &frameMeta() const override { return frameMeta_; }

    /// Diagnostics of the latest complete frame: bytes corrected by Reed-Solomon (-1 = not
    /// correctable), usable satellites and GDOP of the solution (-1 = none).
    struct FrameInfo {
        std::int32_t corrected = 0;
        bool configOk = false;
        bool gpsOk = false;
        int satellites = 0;
        double gdop = -1;
    };
    const FrameInfo &frameInfo() const { return info_; }

private:
    using Frame = std::array<std::uint8_t, kFrameLen>;

    std::uint32_t rxBandwidthHz_;
    std::uint32_t afcBandwidthHz_;
    int alt2d_ = 0;
    bool velocity_ = false;

    dsp::BitDeframer deframer_{dsp::BitDeframer::rs92()};
    Frame collecting_{};  // being received
    Frame done_{};        // complete, waits for end()
    std::size_t rxp_ = 0;
    bool doneValid_ = false;
    bool headerSeen_ = false;  // in this window

    gps::Rs92Gps gps_{};
    FrameInfo info_{};
    SondeFix fix_{};
    RxMeta headerMeta_{};
    RxMeta doneMeta_{};
    RxMeta frameMeta_{};
};

}  // namespace cuf
