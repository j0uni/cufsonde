// SPDX-License-Identifier: GPL-3.0-or-later
// Reads a gzip file a piece at a time (RFC 1951, RFC 1952). The ESP32's ROM has an inflater,
// but it needs 11 kB of tables and cannot be tested on a computer; this one needs 3 kB. Both
// need the last 32 kB of the text; here text of numbers alone takes half of that.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

namespace cuf {

enum class GunzipResult : std::uint8_t {
    Ok,
    NoMemory,
    NotGzip,
    Damaged,   // not a valid stream, or it ends too early
    Checksum,  // length or CRC-32 differ
    Stopped,   // the sink said no
};

// `read` fills the span and returns the number of bytes, 0 at the end. `sink` gets the text
// in order, in pieces of up to 512 bytes, and returns false to stop. `room` is asked before
// each piece of memory is taken; false ends it with NoMemory. Takes up to 36 kB of heap in small
// pieces, for a file of satellite orbits about 21 kB.
GunzipResult gunzip(const std::function<std::size_t(std::span<std::uint8_t>)> &read,
                    const std::function<bool(std::string_view)> &sink,
                    const std::function<bool(std::size_t)> &room = {});

}  // namespace cuf
