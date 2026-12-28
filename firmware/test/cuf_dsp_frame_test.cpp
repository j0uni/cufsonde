// SPDX-License-Identifier: GPL-3.0-or-later
// Frame helpers (bits.hpp, crc.hpp, vaisala.hpp, dfm.hpp, line_code.hpp) against verbatim
// excerpts of the old RS41.cpp, M10M20.cpp, MP3H.cpp, DFM.cpp and DFM.h. Where the old
// code is a loop inside a function that also talks to the radio (frame preparation, block
// walk, bit loops), the loop is transcribed here and marked "transcribed".
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "cuf/dsp/bits.hpp"
#include "cuf/dsp/crc.hpp"
#include "cuf/dsp/dfm.hpp"
#include "cuf/dsp/line_code.hpp"
#include "cuf/dsp/vaisala.hpp"
#include "old_excerpts.hpp"
#include "testutil.hpp"

using namespace cuf::dsp;

static Checks checks;

// Published check values for the standard CRCs ("123456789").
constexpr std::uint8_t kCheckStr[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
static_assert(crc16_ccitt_false(kCheckStr) == 0x29B1);
static_assert(crc16_modbus(kCheckStr) == 0x4B37);
static_assert(reverse_bits(0x01) == 0x80 && reverse_bits(0xA5) == 0xA5 && reverse_bits(0x1E) == 0x78);
constexpr std::uint8_t kLe[] = {0x78, 0x56, 0x34, 0x92};
static_assert(le_u16(kLe) == 0x5678 && le_u24(kLe) == 0x345678 && le_i32(kLe) == static_cast<std::int32_t>(0x92345678));
static_assert(be_i32(kLe) == 0x78563492 && be_i16(kLe) == 0x7856 && be_i24_unsigned(kLe) == 0x785634);

static void fill(Rng &rng, uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) p[i] = rng.u8();
}

static long test_bits(Rng &rng)
{
    const long before = checks.count;
    for (int n = 0; n < 256; n++) CHECK(reverse_bits(static_cast<uint8_t>(n)) == old_rs41::reverse(static_cast<uint8_t>(n)));
    CHECK(memcmp(kRs41Mask.data(), old_rs41::scramble, 64) == 0);

    old_rs41::RS41 rs41;
    old_dfm::DFM dfm;
    for (int trial = 0; trial < 4000; trial++) {
        // bits2val
        uint8_t bits[64];
        for (auto &b : bits) b = rng.u8() & 1;
        const int len = static_cast<int>(rng.below(33));
        CHECK(bits_to_value({bits, static_cast<size_t>(len)}) == rs41.bits2val(bits, len));
        CHECK(bits_to_value({bits, static_cast<size_t>(len)}) == dfm.bits2val(bits, len));

        // bitsToBytes: the old code shifts into whatever the target holds
        const int nib = 1 + static_cast<int>(rng.below(16));
        const size_t nbytes = (static_cast<size_t>(nib) * 4 + 7) / 8;
        uint8_t o1[8], o2[8], nw[8];
        fill(rng, o1, 8);
        fill(rng, o2, 8);
        memset(nw, 0xEE, 8);
        rs41.bitsToBytes(bits, o1, nib);
        dfm.bitsToBytes(bits, o2, nib);
        CHECK(pack_nibble_bits({bits, 64}, {nw, nbytes}, nib));
        CHECK(memcmp(nw, o1, nbytes) == 0 && memcmp(nw, o2, nbytes) == 0);
        for (size_t i = nbytes; i < 8; i++) CHECK(nw[i] == 0xEE);  // nothing written past the result

        // integer fields
        uint8_t d[8];
        fill(rng, d, 8);
        if (trial < 16) memset(d, trial & 1 ? 0xFF : 0x80, 8);
        CHECK(le_i32(d) == old_rs41::getint32(d, 8, 0));
        CHECK(le_u24(d) == old_rs41::getint24(d, 8, 0));
        CHECK(le_u16(d) == old_rs41::getcard16(d, 8, 0));
        CHECK(le_i16(d) == old_rs41::getint16(d, 8, 0));
        CHECK(be_i32(d) == old_m10m20::getint32(d));
        CHECK(be_i24_unsigned(d) == old_m10m20::getint24(d));
        CHECK(le_i24_unsigned(d) == old_m10m20::getint24_r(d));
        CHECK(be_i16(d) == old_m10m20::getint16(d));
        CHECK(le_i16(d) == old_m10m20::getint16_r(d));
        CHECK(le_u32(d) == old_mp3h::u4(d));
        CHECK(le_u16(d) == old_mp3h::u2(d));
        CHECK(le_i32(d) == old_mp3h::call_i4(d));
        CHECK(le_i16(d) == old_mp3h::call_i2(d));

        // RS41 frame preparation, transcribed from RS41::receive(): the radio writes from
        // byte 8 on, then all 320 bytes are reversed and unmasked
        uint8_t o[320], n[320];
        fill(rng, o, 320);
        memcpy(n, o, 320);
        for (int i = 0; i < 320; i++) { o[i] = old_rs41::reverse(o[i]); }
        for (int i = 0; i < 320; i++) { o[i] = o[i] ^ old_rs41::scramble[i & 0x3F]; }
        rs41_descramble({n + 8, 312}, 8);
        CHECK(memcmp(o + 8, n + 8, 312) == 0);
        rs41_descramble({n, 8}, 0);
        CHECK(memcmp(o, n, 320) == 0);
    }
    return checks.count - before;
}

static long test_rs41_blocks(Rng &rng)
{
    const long before = checks.count;
    old_rs41::Gencrctab();
    for (int trial = 0; trial < 6000; trial++) {
        // single block check at any place
        uint8_t f[560];
        fill(rng, f, 560);
        const size_t from = rng.below(500);
        const size_t to = from + 2 + rng.below(58);
        if (trial & 1) {  // install the CRC the new code computes: the old code must agree
            const uint16_t crc = crc16_ccitt_false({f + from, to - 2 - from});
            f[to - 2] = crc & 0xFF;
            f[to - 1] = crc >> 8;
            if (trial & 2) f[from + rng.below(static_cast<uint32_t>(to - from))] ^= 1 << rng.below(8);
        }
        const bool o = old_rs41::crcrs(f, 560, static_cast<int32_t>(from), static_cast<int32_t>(to));
        const bool n = rs41_block_crc_ok({f, 560}, from, to);
        CHECK(o == n);
        if ((trial & 3) == 1) CHECK(n);
        if ((trial & 3) == 3) CHECK(!n);

        // a frame made of blocks, then the walk of decode41()
        uint8_t fr[800];
        fill(rng, fr, 800);
        size_t p = 57;
        const size_t maxlen = (trial % 5 == 0) ? 57 + rng.below(280) : 320;
        while (320 - p >= 4) {  // fill the frame, so that the walk ends at its end
            size_t plen = rng.below(48);
            if (plen > 320 - p - 4) plen = 320 - p - 4;
            fr[p] = static_cast<uint8_t>(0x76 + rng.below(8));
            fr[p + 1] = static_cast<uint8_t>(plen);
            const uint16_t crc = crc16_ccitt_false({fr + p + 2, plen});
            fr[p + 2 + plen] = crc & 0xFF;
            fr[p + 3 + plen] = crc >> 8;
            p += plen + 4;
        }
        const int flips = static_cast<int>(rng.below(3));
        for (int i = 0; i < flips; i++) fr[57 + rng.below(263)] ^= 1 << rng.below(8);

        std::vector<Rs41Block> oldb, newb;
        int crcok = 1;
        {  // transcribed from RS41::decode41(data, maxlen)
            uint8_t *data = fr;
            int p = 57;
            while (p < static_cast<int>(maxlen)) {
                uint8_t typ = data[p++];
                uint32_t len = data[p++] + 2UL;
                if (p + len > maxlen) break;
                bool ok = old_rs41::crcrs(data, 560, p, p + len);
                if (!ok) crcok = 0;
                oldb.push_back({typ, static_cast<size_t>(p), len, ok});
                p += len;
            }
        }
        const bool nok = rs41_for_each_block({fr, 800}, maxlen, [&](const Rs41Block &b) { newb.push_back(b); });
        CHECK(nok == (crcok != 0));
        CHECK(oldb.size() == newb.size());
        for (size_t i = 0; i < oldb.size(); i++) {
            CHECK(oldb[i].type == newb[i].type && oldb[i].offset == newb[i].offset && oldb[i].length == newb[i].length &&
                  oldb[i].crc_ok == newb[i].crc_ok);
        }
        if (flips == 0 && maxlen == 320) CHECK(nok && newb.size() >= 5);
    }
    return checks.count - before;
}

static long test_meteomodem(Rng &rng)
{
    const long before = checks.count;
    // every checksum state with every input byte
    for (int c = 0; c < 65536; c++) {
        for (int b = 0; b < 256; b++) {
            ++checks.count;
            if (m10_checksum_update(c, static_cast<uint8_t>(b)) != old_m10m20::update_checkM10M20(c, static_cast<uint8_t>(b))) CHECK(!"m10_checksum_update");
        }
    }
    for (int trial = 0; trial < 6000; trial++) {
        uint8_t m[200];
        fill(rng, m, 200);
        const int len = static_cast<int>(rng.below(120));
        CHECK(m10_checksum({m, static_cast<size_t>(len)}) == old_m10m20::crc_M10M20(len, m));

        // M10 (crcpos 99) and M20 (frame length - 2) frames, good and damaged
        const size_t crcpos = (trial & 1) ? 99 : m20_frame_length(m[0]) < 2 ? 68 : m20_frame_length(m[0]) - 2;
        if (trial & 2) {
            const uint16_t cs = m10_checksum({m, crcpos});
            m[crcpos] = cs >> 8;
            m[crcpos + 1] = cs & 0xFF;
            if (trial & 4) m[rng.below(static_cast<uint32_t>(crcpos + 2))] ^= 1 << rng.below(8);
        }
        const bool o = old_m10m20::checkM10M20crc(static_cast<int>(crcpos), m);
        const bool n = m10_frame_ok({m, 200}, crcpos);
        CHECK(o == n);
        if ((trial & 6) == 2) CHECK(n);

        // M20 first block, transcribed from decodeframeM20()
        uint8_t data[88];
        fill(rng, data, 88);
        if (trial & 8) {
            uint8_t s[32];
            s[0] = 0x16;
            for (int i = 1; i <= 21; i++) s[i] = data[i + 1];
            const uint16_t cs = m10_checksum({s, 21});
            data[22] = cs >> 8;
            data[23] = cs & 0xFF;
            if (trial & 16) data[2 + rng.below(22)] ^= 1 << rng.below(8);
        }
        bool crcbok;
        {
#define M20_CRCPOSB 22
            uint8_t s[200];
            s[0] = 0x16;
            for (int i = 1; i <= M20_CRCPOSB - 1; i++) { s[i] = data[i + 1]; }
            crcbok = (old_m10m20::crc_M10M20(M20_CRCPOSB - 1, s) ==
                      ((data[M20_CRCPOSB] << 8) | data[M20_CRCPOSB + 1]));
#undef M20_CRCPOSB
        }
        CHECK(m20_first_block_ok(data) == crcbok);
        if ((trial & 24) == 8) CHECK(crcbok);
        // frame length rule: frl = data[0] + 1, at most 88
        int frl = data[0] + 1;
        if (frl > 88) { frl = 88; }
        CHECK(m20_frame_length(data[0]) == static_cast<size_t>(frl));

        // MP3-H1
        uint8_t h[49];
        fill(rng, h, 49);
        if (trial & 32) {
            const uint16_t crc = crc16_modbus({h, 45});
            h[45] = crc & 0xFF;
            h[46] = crc >> 8;
            if (trial & 64) h[rng.below(47)] ^= 1 << rng.below(8);
        }
        CHECK(mp3h_frame_ok(h) == old_mp3h::checkMP3CRC(h));
        if ((trial & 96) == 32) CHECK(mp3h_frame_ok(h));
    }
    return checks.count - before;
}

// Builds the 33 frame bytes for the given nibbles (7 + 13 + 13), the inverse of
// de-interleaving and Hamming decoding, with bit flips applied to the code word bits.
static void dfm_encode_block(const uint8_t *nibbles, int L, const std::vector<int> &flip, uint8_t *out)
{
    static const uint8_t Hm[4][8] = {{0, 1, 1, 1, 1, 0, 0, 0}, {1, 0, 1, 1, 0, 1, 0, 0}, {1, 1, 0, 1, 0, 0, 1, 0}, {1, 1, 1, 0, 0, 0, 0, 1}};
    uint8_t block[13 * 8];
    for (int i = 0; i < L; i++) {
        uint8_t d[4];
        for (int j = 0; j < 4; j++) d[j] = (nibbles[i] >> (3 - j)) & 1;
        for (int j = 0; j < 4; j++) block[8 * i + j] = d[j];
        for (int r = 0; r < 4; r++) block[8 * i + 4 + r] = (Hm[r][0] & d[0]) ^ (Hm[r][1] & d[1]) ^ (Hm[r][2] & d[2]) ^ (Hm[r][3] & d[3]);
    }
    for (int f : flip) block[f] ^= 1;
    memset(out, 0, static_cast<size_t>(L));
    for (int j = 0; j < 8; j++)
        for (int i = 0; i < L; i++) {
            const int bit = block[8 * i + j] ? 0 : 1;  // the frame carries the inverted bit
            out[(L * j + i) / 8] |= bit << (7 - ((L * j + i) & 7));
        }
}

static long test_dfm(Rng &rng)
{
    const long before = checks.count;
    old_dfm::DFM dfm;

    // all 256 code words: check() and the corrected bits
    for (int w = 0; w < 256; w++) {
        uint8_t a[8], b[8];
        for (int j = 0; j < 8; j++) a[j] = b[j] = (w >> j) & 1;
        const int ra = dfm.check(a);
        const int rb = dfm_hamming_check(std::span<uint8_t, 8>(b));
        CHECK(ra == rb);
        CHECK(memcmp(a, b, 8) == 0);
    }

    for (int trial = 0; trial < 6000; trial++) {
        const int L = (trial & 1) ? 13 : 7;
        uint8_t str[13], oh[104], nh[104], os[52], ns[52];
        fill(rng, str, 13);
        memset(oh, 0xCC, sizeof oh);
        memset(nh, 0xCC, sizeof nh);
        dfm.deinterleave(str, L, oh);
        CHECK(dfm_deinterleave({str, static_cast<size_t>(L)}, L, {nh, static_cast<size_t>(8 * L)}));
        CHECK(memcmp(oh, nh, sizeof oh) == 0);

        dfm.use_ecc = (trial % 7) ? 1 : 0;
        const int ro = dfm.hamming(oh, L, os);
        const int rn = dfm_hamming({nh, static_cast<size_t>(8 * L)}, L, {ns, static_cast<size_t>(4 * L)}, dfm.use_ecc != 0);
        CHECK(ro == rn);
        CHECK(memcmp(oh, nh, static_cast<size_t>(8 * L)) == 0 && memcmp(os, ns, static_cast<size_t>(4 * L)) == 0);
        dfm.use_ecc = 1;

        // whole frame: random bytes, and frames built from known nibbles with 0..2 flipped
        // bits per code word
        uint8_t data[33];
        uint8_t nib[33];
        int worst[3] = {0, 0, 0}, total[3] = {0, 0, 0};
        const bool built = trial & 2;
        if (!built) {
            fill(rng, data, 33);
        } else {
            for (auto &x : nib) x = rng.u8() & 0x0F;
            const int offs[3] = {0, 7, 20}, lens[3] = {7, 13, 13};
            for (int blk = 0; blk < 3; blk++) {
                std::vector<int> flip;
                for (int i = 0; i < lens[blk]; i++) {
                    const uint32_t r = rng.below(40);
                    const int nf = r < 30 ? 0 : r < 38 ? 1 : 2;
                    if (nf > worst[blk]) worst[blk] = nf;
                    if (nf == 1) total[blk]++;
                    const int first = static_cast<int>(rng.below(8));
                    if (nf >= 1) flip.push_back(8 * i + first);
                    if (nf == 2) flip.push_back(8 * i + (first + 1 + static_cast<int>(rng.below(7))) % 8);
                }
                dfm_encode_block(nib + offs[blk], lens[blk], flip, data + offs[blk]);
            }
        }
        // transcribed from DFM::decodeFrameDFM()
        uint8_t hamming_conf[7 * 8], hamming_dat1[13 * 8], hamming_dat2[13 * 8];
        uint8_t block_conf[7 * 4], block_dat1[13 * 4], block_dat2[13 * 4];
        dfm.deinterleave(data, 7, hamming_conf);
        dfm.deinterleave(data + 7, 13, hamming_dat1);
        dfm.deinterleave(data + 20, 13, hamming_dat2);
        int ret0 = dfm.hamming(hamming_conf, 7, block_conf);
        int ret1 = dfm.hamming(hamming_dat1, 13, block_dat1);
        int ret2 = dfm.hamming(hamming_dat2, 13, block_dat2);
        byte byte_conf[4], byte_dat1[7], byte_dat2[7];
        fill(rng, byte_conf, 4);
        fill(rng, byte_dat1, 7);
        fill(rng, byte_dat2, 7);
        dfm.bitsToBytes(block_conf, byte_conf, 7);
        dfm.bitsToBytes(block_dat1, byte_dat1, 13);
        dfm.bitsToBytes(block_dat2, byte_dat2, 13);
        bool rx_ok;
        if (ret1 > 4 || ret2 > 4) rx_ok = false;
        else rx_ok = (ret0 | ret1 | ret2) >= 0;

        const DfmBlocks nb = dfm_decode_frame(std::span<const uint8_t, 33>(data));
        CHECK(nb.ret_conf == ret0 && nb.ret_dat1 == ret1 && nb.ret_dat2 == ret2);
        CHECK(memcmp(nb.conf.data(), byte_conf, 4) == 0);
        CHECK(memcmp(nb.dat1.data(), byte_dat1, 7) == 0 && memcmp(nb.dat2.data(), byte_dat2, 7) == 0);
        CHECK(nb.frame_ok() == rx_ok);
        CHECK(nb.conf_usable() == (ret0 >= 0) && nb.dat1_usable() == (ret1 >= 0 && ret1 <= 4) && nb.dat2_usable() == (ret2 >= 0 && ret2 <= 4));

        if (built) {  // the code does what a Hamming(8,4) code should
            const int rets[3] = {nb.ret_conf, nb.ret_dat1, nb.ret_dat2};
            const uint8_t *outs[3] = {nb.conf.data(), nb.dat1.data(), nb.dat2.data()};
            const int offs[3] = {0, 7, 20}, lens[3] = {7, 13, 13};
            for (int blk = 0; blk < 3; blk++) {
                if (worst[blk] == 2) {
                    CHECK(rets[blk] == -1);  // two flipped bits in a code word are detected
                    continue;
                }
                CHECK(rets[blk] == total[blk]);  // single errors are counted ...
                for (int i = 0; i < lens[blk]; i++) {  // ... and corrected
                    const uint8_t got = (i & 1) ? (outs[blk][i / 2] & 0x0F) : (i == lens[blk] - 1 ? outs[blk][i / 2] & 0x0F : outs[blk][i / 2] >> 4);
                    CHECK(got == nib[offs[blk] + i]);
                }
            }
        }
    }
    return checks.count - before;
}

// --- bit loops -----------------------------------------------------------------------
// The four old loops, transcribed from RS92::process8N1data(), DFM::processDFMdata(),
// M10M20::processM10data() and MP3H::processMP3Hdata() without the radio calls. Each
// records its sync and byte events; `framelen` bytes end a frame as in the old code.
struct Event {
    bool sync;
    uint32_t value;
    bool operator==(const Event &o) const { return sync == o.sync && value == o.value; }
};

struct OldRs92 {
    uint8_t rxbitc = 0;
    uint16_t rxbyte = 0;
    int rxp = 0;
    uint32_t rxdata = 0;
    bool rxsearching = true;
    uint8_t dataptr[512] = {};
    std::vector<Event> ev;
    void process8N1data(uint8_t dt)
    {
        for (int i = 0; i < 8; i++) {
            uint8_t d = (dt & 0x80) ? 1 : 0;
            rxdata = (rxdata << 1) | d;
            if ((rxbitc & 1) == 1) { rxbyte = (rxbyte >> 1) + (d << 9); }  // mancester decoded data
            dt <<= 1;
            //
            if (rxsearching) {
                if (rxdata == 0x669AA9A9) {
                    rxsearching = false;
                    rxbitc = 0;
                    rxp = 6;
                    ev.push_back({true, rxdata});
                }
            } else {
                rxbitc = (rxbitc + 1) % 20;
                if (rxbitc == 0) {  // got startbit, 8 data bit, stop bit
                    dataptr[rxp++] = (rxbyte >> 1) & 0xff;
                    ev.push_back({false, dataptr[rxp - 1]});
                    if (rxp == 7 && dataptr[6] != 0x65) {
                        rxsearching = true;
                    }
                    if (rxp >= 240) {
                        rxsearching = true;
                    }
                }
            }
        }
    }
};

struct OldDfm {
    uint32_t rxdata = 0;
    uint8_t rxbitc = 0;
    uint8_t rxbyte = 0;
    uint8_t rxsearching = 1;
    uint8_t rxp = 0;
    uint8_t invers = 0;
    uint8_t data[1024] = {};
    std::vector<Event> ev;
    void processDFMdata(uint8_t dt)
    {
        for (int i = 0; i < 8; i++) {
            uint8_t d = (dt & 0x80) ? 1 : 0;
            dt <<= 1;
            rxdata = (rxdata << 1) | d;
            if ((rxbitc & 1) == 0) {
                // "bit1"
                rxbyte = (rxbyte << 1) | d;
            } else {
                // "bit2" ==> 01 or 10 => 1, otherweise => 0
            }
            //
            if (rxsearching) {
                if (rxdata == 0x6566A5AA || rxdata == 0x9A995A55) {
                    rxsearching = false;
                    rxbitc = 0;
                    rxp = 0;
                    rxbyte = 0;
                    invers = (rxdata == 0x6566A5AA) ? 1 : 0;
                    ev.push_back({true, rxdata});
                }
            } else {
                rxbitc = (rxbitc + 1) % 16;  // 16;
                if (rxbitc == 0) {            // got 8 data bit
                    if (invers) rxbyte = ~rxbyte;
                    data[rxp++] = rxbyte & 0xff;
                    ev.push_back({false, data[rxp - 1]});
                    if (rxp >= 33) {
                        rxsearching = true;
                    }
                }
            }
        }
    }
};

struct OldM10 {  // also MP3H with xor == false
    bool xor_second;
    uint32_t sync1, sync2;
    int framelen;
    OldM10(bool x, uint32_t s1, uint32_t s2, int len) : xor_second(x), sync1(s1), sync2(s2), framelen(len) {}
    uint8_t rxbitc = 0;
    uint16_t rxbyte = 0;
    int rxp = 0;
    uint32_t rxdata = 0;
    bool rxsearching = true;
    uint8_t dataptr[512] = {};
    std::vector<Event> ev;
    void process(uint8_t dt)
    {
        for (int i = 0; i < 8; i++) {
            uint8_t d = (dt & 0x80) ? 1 : 0;
            dt <<= 1;
            rxdata = (rxdata << 1) | d;
            if ((rxbitc & 1) == 0) {
                // "bit1"
                rxbyte = (rxbyte << 1) | d;
            } else {
                // "bit2" ==> 01 or 10 => 1, otherweise => 0
                if (xor_second) rxbyte = rxbyte ^ d;
            }
            //
            if (rxsearching) {
                if (rxdata == sync1 || rxdata == sync2) {
                    rxsearching = false;
                    rxbitc = 0;
                    rxp = 0;
                    ev.push_back({true, rxdata});
                }
            } else {
                rxbitc = (rxbitc + 1) % 16;  // 16;
                if (rxbitc == 0) {            // got 8 data bit
                    dataptr[rxp++] = rxbyte & 0xff;  // (rxbyte>>1)&0xff;
                    ev.push_back({false, dataptr[rxp - 1]});
                    if (rxp >= framelen) {
                        rxsearching = true;
                    }
                }
            }
        }
    }
};

// Bit stream builder: raw bits, MSB first into bytes.
struct Bits {
    std::vector<uint8_t> bytes;
    int n = 0;
    void put(int b)
    {
        if (n % 8 == 0) bytes.push_back(0);
        if (b) bytes.back() |= 0x80 >> (n % 8);
        n++;
    }
    void word(uint32_t w) { for (int i = 31; i >= 0; i--) put((w >> i) & 1); }
    void noise(Rng &rng, int count) { for (int i = 0; i < count; i++) put(rng.u8() & 1); }
};

static long test_line_codes(Rng &rng)
{
    const long before = checks.count;
    for (int trial = 0; trial < 300; trial++) {
        // --- DFM: Manchester, first half carries the bit; DFM09 (sync_b) and inverted (sync_a)
        {
            Bits s;
            std::vector<std::vector<uint8_t>> frames;
            std::vector<bool> inv;
            s.noise(rng, static_cast<int>(rng.below(200)));
            for (int f = 0; f < 4; f++) {
                const bool inverted = rng.u8() & 1;
                s.word(inverted ? 0x6566A5AA : 0x9A995A55);
                std::vector<uint8_t> fr(33);
                for (auto &b : fr) b = rng.u8();
                for (uint8_t b : fr)
                    for (int i = 7; i >= 0; i--) {
                        const int bit = ((b >> i) & 1) ^ (inverted ? 1 : 0);
                        s.put(bit);
                        s.put(!bit);
                    }
                frames.push_back(fr);
                inv.push_back(inverted);
                s.noise(rng, static_cast<int>(rng.below(120)));
            }
            OldDfm o;
            BitDeframer d(BitDeframer::dfm());
            std::vector<Event> ev;
            std::vector<std::vector<uint8_t>> got;
            bool invers = false;
            int rxp = 0;
            for (uint8_t b : s.bytes) {
                o.processDFMdata(b);
                d.push(
                    b,
                    [&](uint32_t pat) {
                        invers = pat == 0x6566A5AA;
                        rxp = 0;
                        got.emplace_back();
                        ev.push_back({true, pat});
                    },
                    [&](uint8_t v) {
                        if (invers) v = static_cast<uint8_t>(~v);
                        ev.push_back({false, v});
                        got.back().push_back(v);
                        if (++rxp >= 33) d.resync();
                    });
            }
            CHECK(ev == o.ev);
            // the frames that were put in are among the ones found (noise can add false syncs)
            size_t found = 0;
            for (const auto &fr : frames)
                for (const auto &g : got)
                    if (g == fr) { found++; break; }
            CHECK(found == frames.size());
        }
        // --- M10/M20 (XOR of the two halves) and MP3-H1 (first half)
        for (int kind = 0; kind < 2; kind++) {
            const bool x = kind == 0;
            const BitDeframer::Config cfg = x ? BitDeframer::m10m20() : BitDeframer::mp3h();
            const int framelen = x ? 101 : 49;
            Bits s;
            std::vector<std::vector<uint8_t>> frames;
            s.noise(rng, static_cast<int>(rng.below(200)));
            for (int f = 0; f < 3; f++) {
                // sync_a, or the inverted signal sync_b; for the XOR code inversion does not
                // change the data, for the first-half code the caller would invert
                const bool second = rng.u8() & 1;
                s.word(second ? cfg.sync_b : cfg.sync_a);
                std::vector<uint8_t> fr(static_cast<size_t>(framelen));
                for (auto &b : fr) b = rng.u8();
                int level = rng.u8() & 1;
                for (uint8_t b : fr)
                    for (int i = 7; i >= 0; i--) {
                        const int bit = (b >> i) & 1;
                        if (x) {  // a data 1 is a transition inside the bit cell
                            s.put(level);
                            if (bit) level = !level;
                            s.put(level);
                            if (rng.u8() & 1) level = !level;  // free choice between cells
                        } else {
                            s.put(bit);
                            s.put(!bit);
                        }
                    }
                frames.push_back(fr);
                s.noise(rng, static_cast<int>(rng.below(120)));
            }
            OldM10 o(x, cfg.sync_a, cfg.sync_b, framelen);
            BitDeframer d(cfg);
            std::vector<Event> ev;
            std::vector<std::vector<uint8_t>> got;
            int rxp = 0;
            for (uint8_t b : s.bytes) {
                o.process(b);
                d.push(
                    b,
                    [&](uint32_t pat) {
                        rxp = 0;
                        got.emplace_back();
                        ev.push_back({true, pat});
                    },
                    [&](uint8_t v) {
                        ev.push_back({false, v});
                        got.back().push_back(v);
                        if (++rxp >= framelen) d.resync();
                    });
            }
            CHECK(ev == o.ev);
            size_t found = 0;
            for (const auto &fr : frames)
                for (const auto &g : got)
                    if (g == fr) { found++; break; }
            CHECK(found == frames.size());
        }
        // --- RS92: Manchester (second half carries the bit), 8N1 bytes, LSB first
        {
            Bits s;
            std::vector<std::vector<uint8_t>> frames;
            s.noise(rng, static_cast<int>(rng.below(200)));
            for (int f = 0; f < 3; f++) {
                s.word(0x669AA9A9);
                std::vector<uint8_t> fr(234);
                for (auto &b : fr) b = rng.u8();
                fr[0] = (f == 1 && (trial & 1)) ? 0x64 : 0x65;  // a wrong start byte restarts the search
                for (uint8_t b : fr) {
                    const int cell[10] = {0, b & 1, (b >> 1) & 1, (b >> 2) & 1, (b >> 3) & 1, (b >> 4) & 1, (b >> 5) & 1, (b >> 6) & 1, (b >> 7) & 1, 1};
                    for (int bit : cell) {
                        s.put(!bit);
                        s.put(bit);
                    }
                }
                frames.push_back(fr);
                s.noise(rng, static_cast<int>(rng.below(120)));
            }
            OldRs92 o;
            BitDeframer d(BitDeframer::rs92());
            std::vector<Event> ev;
            std::vector<std::vector<uint8_t>> got;
            int rxp = 0;
            uint8_t first = 0;
            for (uint8_t b : s.bytes) {
                o.process8N1data(b);
                d.push(
                    b,
                    [&](uint32_t pat) {
                        rxp = 6;
                        got.emplace_back();
                        ev.push_back({true, pat});
                    },
                    [&](uint8_t v) {
                        ev.push_back({false, v});
                        got.back().push_back(v);
                        if (rxp == 6) first = v;
                        rxp++;
                        if (rxp == 7 && first != 0x65) d.resync();
                        if (rxp >= 240) d.resync();
                    });
            }
            CHECK(ev == o.ev);
            size_t found = 0, expected = 0;
            for (const auto &fr : frames) {
                if (fr[0] != 0x65) continue;
                expected++;
                for (const auto &g : got)
                    if (g == fr) { found++; break; }
            }
            CHECK(found == expected);
        }
    }
    return checks.count - before;
}

int main()
{
    Rng rng(0x46524D31);
    const long nb = test_bits(rng);
    const long n41 = test_rs41_blocks(rng);
    const long nm = test_meteomodem(rng);
    const long nd = test_dfm(rng);
    const long nl = test_line_codes(rng);
    printf("CUFSonde frame helpers: all %ld checks passed (bits/fields/descramble: %ld, RS41 CRC and block walk: %ld, "
           "M10/M20/MP3-H1 checksums: %ld, DFM: %ld, bit loops: %ld)\n",
           checks.count, nb, n41, nm, nd, nl);
}
