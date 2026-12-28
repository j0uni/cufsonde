// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/gunzip.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <new>

namespace cuf {

namespace {

constexpr std::size_t kWindow = 32768;
constexpr std::size_t kPage = 512;

// The last 32 kB of text, in pages. A page of numbers alone (the 16 characters below, which is
// all that satellite data uses) is kept in half the space. Small pieces, because the heap of a
// running receiver has no large ones left.
class Window {
public:
    explicit Window(const std::function<bool(std::size_t)> &room) : room_(room) {}

    // `page` is the next kPage bytes. False: no memory.
    bool add(const std::array<std::uint8_t, kPage> &page) {
        std::array<std::uint8_t, kPage / 2> packed;
        bool numbers = true;
        for (std::size_t i = 0; i < kPage && numbers; i += 2) {
            const int a = code(page[i]), b = code(page[i + 1]);
            numbers = a >= 0 && b >= 0;
            packed[i / 2] = static_cast<std::uint8_t>((a & 15) << 4 | (b & 15));
        }
        Slot &slot = slots_[next_];
        next_ = (next_ + 1) % slots_.size();
        if (!slot.bytes || slot.packed != numbers) {
            slot.bytes.reset();
            const std::size_t size = numbers ? kPage / 2 : kPage;
            if (room_ && !room_(size)) return false;
            slot.bytes.reset(new (std::nothrow) std::uint8_t[size]);
            if (!slot.bytes) return false;
            slot.packed = numbers;
        }
        if (numbers) std::copy(packed.begin(), packed.end(), slot.bytes.get());
        else std::copy(page.begin(), page.end(), slot.bytes.get());
        return true;
    }

    // The byte at `position` of the whole text; one of the last kWindow before the open page.
    std::uint8_t at(std::size_t position) const {
        const Slot &slot = slots_[position / kPage % slots_.size()];
        const std::size_t i = position % kPage;
        if (!slot.packed) return slot.bytes[i];
        return static_cast<std::uint8_t>(kNumbers[i % 2 ? slot.bytes[i / 2] & 15 : slot.bytes[i / 2] >> 4]);
    }

private:
    static constexpr std::string_view kNumbers = "0123456789 .-+D\n";
    static int code(std::uint8_t c) {
        if (c >= '0' && c <= '9') return c - '0';
        const std::size_t i = kNumbers.find(static_cast<char>(c));
        return i == std::string_view::npos ? -1 : static_cast<int>(i);
    }

    struct Slot {
        std::unique_ptr<std::uint8_t[]> bytes;
        bool packed = false;
    };
    const std::function<bool(std::size_t)> &room_;
    std::array<Slot, kWindow / kPage> slots_;
    std::size_t next_ = 0;
};

// A canonical Huffman code: how many codes there are of each length, and the symbols in the
// order of their codes.
template <std::size_t N>
struct Code {
    std::array<std::uint16_t, 16> count{};
    std::array<std::uint16_t, N> symbol{};

    // False when the lengths promise more codes than there are. Fewer is allowed: a block may
    // use a single distance.
    bool build(std::span<const std::uint8_t> lengths) {
        count.fill(0);
        for (const std::uint8_t length : lengths) ++count[length];
        count[0] = 0;
        int left = 1;
        std::array<std::uint16_t, 16> offset{};
        for (std::size_t i = 1; i < 16; ++i) {
            left = left * 2 - count[i];
            if (left < 0) return false;
            if (i < 15) offset[i + 1] = static_cast<std::uint16_t>(offset[i] + count[i]);
        }
        for (std::size_t i = 0; i < lengths.size(); ++i) {
            if (lengths[i] != 0) symbol[offset[lengths[i]]++] = static_cast<std::uint16_t>(i);
        }
        return true;
    }
};

class Inflater {
public:
    Inflater(const std::function<std::size_t(std::span<std::uint8_t>)> &read,
             const std::function<bool(std::string_view)> &sink, const std::function<bool(std::size_t)> &room)
        : read_(read), sink_(sink), window_(room) {}

    GunzipResult run() {
        if (!header()) return GunzipResult::NotGzip;
        bool last = false;
        while (!last && state_ == GunzipResult::Ok) {
            last = bits(1) != 0;
            switch (bits(2)) {
                case 0: stored(); break;
                case 1: fixed(); break;
                case 2: dynamic(); break;
                default: damaged(); break;
            }
        }
        if (state_ == GunzipResult::Ok) flush();
        if (state_ != GunzipResult::Ok) return state_;
        bitCount_ = 0;  // the rest of the last byte is padding
        const std::uint32_t crc = word(), size = word();
        if (state_ != GunzipResult::Ok) return state_;
        return crc == ~crc_ && size == total_ ? GunzipResult::Ok : GunzipResult::Checksum;
    }

private:
    void damaged() {
        if (state_ == GunzipResult::Ok) state_ = GunzipResult::Damaged;
    }

    // 0 after the end of the input; state_ tells.
    std::uint32_t byte() {
        if (inPos_ == inSize_) {
            inPos_ = 0;
            inSize_ = state_ == GunzipResult::Ok ? read_(in_) : 0;
            if (inSize_ == 0) {
                damaged();
                return 0;
            }
        }
        return in_[inPos_++];
    }

    std::uint32_t bits(unsigned n) {
        while (bitCount_ < n) {
            bitBuffer_ |= byte() << bitCount_;
            bitCount_ += 8;
        }
        const std::uint32_t value = bitBuffer_ & ((1U << n) - 1U);
        bitBuffer_ >>= n;
        bitCount_ -= n;
        return value;
    }

    std::uint32_t word() {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < 32; i += 8) value |= byte() << i;
        return value;
    }

    bool header() {
        if (byte() != 0x1F || byte() != 0x8B || byte() != 8) return false;
        const std::uint32_t flags = byte();
        for (int i = 0; i < 6; ++i) byte();
        if (flags & 0x04) {
            std::uint32_t extra = byte();
            extra |= byte() << 8;
            while (extra-- > 0 && state_ == GunzipResult::Ok) byte();
        }
        for (const std::uint32_t text : {0x08U, 0x10U}) {  // file name, comment
            if (flags & text) while (byte() != 0) {}
        }
        if (flags & 0x02) {
            byte();
            byte();
        }
        return state_ == GunzipResult::Ok && !(flags & 0xE0);
    }

    void put(std::uint8_t value) {
        page_[at_++] = value;
        if (at_ < kPage) return;
        if (!window_.add(page_) && state_ == GunzipResult::Ok) state_ = GunzipResult::NoMemory;
        flush();
    }

    void flush() {
        for (std::size_t i = 0; i < at_; ++i) {
            crc_ ^= page_[i];
            for (int k = 0; k < 8; ++k) crc_ = (crc_ >> 1) ^ (0xEDB88320U & (0U - (crc_ & 1U)));
        }
        total_ += static_cast<std::uint32_t>(at_);
        if (at_ > 0 && state_ == GunzipResult::Ok && !sink_(std::string_view(reinterpret_cast<const char *>(page_.data()), at_))) {
            state_ = GunzipResult::Stopped;
        }
        at_ = 0;
    }

    template <std::size_t N>
    int decode(const Code<N> &code) {
        int value = 0, first = 0, index = 0;
        for (std::size_t length = 1; length < 16; ++length) {
            value |= static_cast<int>(bits(1));
            const int count = code.count[length];
            if (value - count < first) return code.symbol[static_cast<std::size_t>(index + value - first)];
            index += count;
            first = (first + count) << 1;
            value <<= 1;
        }
        damaged();
        return -1;
    }

    void stored() {
        bitBuffer_ = 0;
        bitCount_ = 0;
        std::uint32_t size = byte();
        size |= byte() << 8;
        std::uint32_t check = byte();
        check |= byte() << 8;
        if (size != (check ^ 0xFFFFU)) return damaged();
        while (size-- > 0 && state_ == GunzipResult::Ok) put(static_cast<std::uint8_t>(byte()));
    }

    void fixed() {
        std::array<std::uint8_t, 288> lengths;
        for (std::size_t i = 0; i < 288; ++i) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        literals_.build(lengths);
        std::array<std::uint8_t, 30> distances;
        distances.fill(5);
        distances_.build(distances);
        codes();
    }

    void dynamic() {
        static constexpr std::array<std::uint8_t, 19> kOrder{16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        const std::size_t literals = bits(5) + 257, distances = bits(5) + 1, given = bits(4) + 4;
        if (literals > 286 || distances > 30) return damaged();
        std::array<std::uint8_t, 316> lengths{};
        for (std::size_t i = 0; i < given; ++i) lengths[kOrder[i]] = static_cast<std::uint8_t>(bits(3));
        if (!literals_.build(std::span(lengths).first(19))) return damaged();
        lengths.fill(0);
        for (std::size_t i = 0; i < literals + distances;) {
            const int symbol = decode(literals_);
            if (state_ != GunzipResult::Ok) return;
            if (symbol < 16) {
                lengths[i++] = static_cast<std::uint8_t>(symbol);
                continue;
            }
            if (symbol == 16 && i == 0) return damaged();
            const std::uint8_t value = symbol == 16 ? lengths[i - 1] : std::uint8_t{0};
            std::size_t repeat = symbol == 16 ? 3 + bits(2) : symbol == 17 ? 3 + bits(3) : 11 + bits(7);
            if (i + repeat > literals + distances) return damaged();
            while (repeat-- > 0) lengths[i++] = value;
        }
        const std::span all(lengths);
        if (lengths[256] == 0 || !literals_.build(all.first(literals)) ||
            !distances_.build(all.subspan(literals, distances))) {
            return damaged();
        }
        codes();
    }

    // Literals and copies until the end of the block.
    void codes() {
        static constexpr std::array<std::uint16_t, 29> kLength{3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                                               31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr std::array<std::uint8_t, 29> kLengthBits{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                                                  2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr std::array<std::uint16_t, 30> kDistance{1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                                                 33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                                                 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        while (state_ == GunzipResult::Ok) {
            int symbol = decode(literals_);
            if (state_ != GunzipResult::Ok || symbol == 256) return;
            if (symbol < 256) {
                put(static_cast<std::uint8_t>(symbol));
                continue;
            }
            symbol -= 257;
            if (symbol >= 29) return damaged();
            std::size_t length = kLength[static_cast<std::size_t>(symbol)] + bits(kLengthBits[static_cast<std::size_t>(symbol)]);
            const int far = decode(distances_);
            if (state_ != GunzipResult::Ok) return;
            if (far >= 30) return damaged();
            const std::size_t distance = kDistance[static_cast<std::size_t>(far)] + bits(far < 4 ? 0U : static_cast<unsigned>(far) / 2U - 1U);
            if (distance > total_ + at_) return damaged();
            while (length-- > 0 && state_ == GunzipResult::Ok) put(distance <= at_ ? page_[at_ - distance] : window_.at(total_ + at_ - distance));
        }
    }

    const std::function<std::size_t(std::span<std::uint8_t>)> &read_;
    const std::function<bool(std::string_view)> &sink_;
    GunzipResult state_ = GunzipResult::Ok;
    std::array<std::uint8_t, 512> in_{};
    std::size_t inPos_ = 0, inSize_ = 0;
    std::uint32_t bitBuffer_ = 0;
    unsigned bitCount_ = 0;
    std::uint32_t crc_ = 0xFFFFFFFFU;
    std::uint32_t total_ = 0;
    std::size_t at_ = 0;
    Code<288> literals_;
    Code<30> distances_;
    std::array<std::uint8_t, kPage> page_{};  // the text that is not in window_ yet
    Window window_;
};

}  // namespace

GunzipResult gunzip(const std::function<std::size_t(std::span<std::uint8_t>)> &read,
                    const std::function<bool(std::string_view)> &sink, const std::function<bool(std::size_t)> &room) {
    if (room && !room(sizeof(Inflater))) return GunzipResult::NoMemory;
    const std::unique_ptr<Inflater> inflater(new (std::nothrow) Inflater(read, sink, room));
    return inflater ? inflater->run() : GunzipResult::NoMemory;
}

}  // namespace cuf
