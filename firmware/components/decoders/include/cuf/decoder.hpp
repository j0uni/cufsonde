// SPDX-License-Identifier: GPL-3.0-or-later
// Decoder interface: one class per sonde type, raw radio bytes in, SondeFix out.
//
// A decoder never calls the radio. It states what it needs as a ReceivePlan (data, not
// code); cuf::RxSession (rx_session.hpp) carries the plan out on any Radio and feeds the
// decoder. The same decoder therefore runs on both radio chips and on recorded bytes in host
// tests. A decoder must not include ESP-IDF headers, must not block and must not allocate
// after construction.
//
// Call sequence, all from one task:
//
//   reset()                       new channel or new sonde: forget everything
//   plan()                        asked once per channel activation
//   repeat per receive window:
//     begin()
//     feed(bytes, meta) ...       as bytes arrive, in order, any chunk size >= 1
//     end(reason) -> RxResult     once; slow work (Reed-Solomon, GPS solution) goes here,
//                                 the radio is not being drained meanwhile
//   fix()                         any time; state after the latest end()
//
// Per type, from the rdz_ttgo_sonde decoders this interface was derived from (bandwidths are
// rdz defaults and were user settings there; a decoder takes them as constructor arguments):
//
//   type     bit/s  rx BW   afc BW  sync word on air         preamble  delivery        window
//   RS41     4800   6300    12500   08 6D 53 88 44 69 48 1F  OneZero   312 B per sync  1000 ms
//   RS92     4800   12500   12500   66                       ZeroOne   continuous      1000 ms
//   DFM      2500   10400   20800   AA                       ZeroOne   continuous      1300 ms
//   M10/M20  9600   12500   20800   66                       ZeroOne   continuous      1100 ms
//            preceded by an acquire step at 4800 bit/s, see AcquireStep
//   MP3-H1   2400   12500   12500   66                       ZeroOne   continuous      1100 ms
//
// (rdz wrote two sync bytes for RS92/DFM/M10/MP3-H1 but its sync size setting was one byte,
// so only the first was compared. RS41: rdz receives the 320-byte standard frame, 8 sync +
// 312; the extended frame is 518 bytes in total and would need frameLength 510.)
//
// RS41/RS92/DFM use preamble detection (16 bits, tolerance 8 quarter-bits) with automatic
// AFC and AGC; M10/M20 and MP3-H1 receive with AfcMode::Hold, AGC off and no preamble
// detector. For the continuous types the 1-byte sync word only gives a plausible byte
// alignment; the decoder finds its real header by shifting bits through the stream, so it
// must not assume that feed() bytes are aligned to anything.
#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include "cuf/radio.hpp"
#include "cuf/sonde.hpp"

namespace cuf {

// Optional first phase before the main reception, used to measure the carrier offset with a
// profile that is better at it than the main one. RxSession runs it like this:
//   configure(profile), startReceive(), wait up to timeoutMs for RxStatus::preambleDetected;
//   - detected: read afcHz(), standby(), setAfcOffset(that value), go on with the main profile
//     (which should use AfcMode::Hold so the value is kept);
//   - not detected: the channel is treated as silent (RxResult::Timeout), no main reception.
// On a radio without automaticAfc/afcReadout the step is skipped and the main profile runs
// with offset 0.
//
// M10/M20: profile = 4800 bit/s, preamble detector 16 bits / tolerance 10, AfcMode::Auto,
// autoGain, rssiAverageSamples 8, timeoutMs 1000. The sondes send 9600 bit/s, whose
// alternating preamble looks like a clean tone pair to a 4800 bit/s receiver; AFC locks well
// on it, while at 9600 bit/s it does not.
struct AcquireStep {
    RadioProfile profile;
    std::uint32_t timeoutMs = 1000;
};

struct ReceivePlan {
    RadioProfile profile;                // main reception
    std::optional<AcquireStep> acquire;  // see AcquireStep; most types leave it empty
    std::uint32_t windowMs = 1000;       // a receive window ends this long after its start or
                                         // after the last FeedStatus::Header without a frame
};

enum class FeedStatus : std::uint8_t {
    More,        // nothing to report
    Header,      // a frame start was recognised in these bytes: restart the window timer
    FrameReady,  // a frame (or, for DFM, a full cycle of frames) is complete: stop feeding
                 // and call end(WindowEnd::FrameReady)
};

enum class WindowEnd : std::uint8_t {
    FrameReady,  // feed() returned FrameReady
    Timeout,     // the window ran out
};

class Decoder {
public:
    virtual ~Decoder() = default;

    // The channel type this decoder serves (M10M20 for the combined decoder).
    virtual SondeType type() const = 0;

    virtual ReceivePlan plan() const = 0;

    // Forget the sonde: clears fix() and all frame/bit state.
    virtual void reset() = 0;

    // A receive window starts. Per-window counters restart; knowledge about the sonde and,
    // for continuous profiles, the bit-level sync state are kept (the stream goes on between
    // windows). For profiles with frameLength > 0 the next byte fed is the first byte after
    // the sync word.
    virtual void begin() = 0;

    // Consumes all bytes. `meta` was sampled when these bytes were read from the radio; a
    // decoder that wants RSSI/AFC "at the header" keeps the meta of the chunk in which it saw
    // the header. Returns the most significant thing that happened in this chunk
    // (FrameReady over Header over More). Must be quick: no heavy maths here.
    // A chunk can hold the end of one frame and the start of the next: bytes after the
    // completed frame are consumed too, so keep the completed frame apart from the one being
    // collected until end() has decoded it.
    virtual FeedStatus feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) = 0;

    // The window is over. Finishes decoding and updates fix(). Never returns
    // RxResult::Unknown. After WindowEnd::Timeout: Timeout if no header was seen in this
    // window, Error if a frame was started but not completed.
    virtual RxResult end(WindowEnd reason) = 0;

    // Accumulated state of the sonde on this channel. `fix().type` is the concrete type.
    virtual const SondeFix &fix() const = 0;

    // Radio metadata that belongs to the latest decoded frame (the chunk with its header).
    virtual const RxMeta &frameMeta() const = 0;
};

}  // namespace cuf
