// SPDX-License-Identifier: GPL-3.0-or-later
// Reed-Solomon: the port (cuf::dsp::ReedSolomon, rs41_reed_solomon, rs92_reed_solomon)
// against the old code. The old rsc.cpp and rsc_decode.cpp are compiled unmodified and
// linked in; reedsolomon41()/reedsolomon92() are verbatim excerpts of RS41.cpp/RS92.cpp.
#include <cstdint>
#include <cstring>
#include <vector>

#include "cuf/dsp/reed_solomon.hpp"
#include "cuf/dsp/vaisala.hpp"
#include "testutil.hpp"

// old code (rdz-reference/rsc.cpp, rsc_decode.cpp); declared as defined there
void *init_rs_char(int symsize, int gfpoly, int fcr, int prim, int nroots, int pad);
int decode_rs_char(void *arg, unsigned char *data, int *eras_pos, int no_eras);
void free_rs_char(void *arg);
void initrsc();
int decodersc(char *data, uint32_t *eras_pos, uint32_t no_eras);

typedef uint8_t byte;
namespace old_rs41 {
#include "old_rs41_rs.inc"
}
namespace old_rs92 {
#include "old_rs92_rs.inc"
}

using cuf::dsp::ReedSolomon;

static Checks checks;

// The Vaisala code must be usable in constant expressions (tables in flash, no init call).
static_assert(cuf::dsp::kVaisalaRs.valid());
static_assert(cuf::dsp::kVaisalaRs.block_length() == 255 && cuf::dsp::kVaisalaRs.data_length() == 231);

struct Params {
    int symsize, gfpoly, fcr, prim, nroots, pad;
};

static void corrupt(Rng &rng, unsigned char *block, int len, int nerr, int symmask, std::vector<int> *where = nullptr)
{
    std::vector<int> pos;
    while (static_cast<int>(pos.size()) < nerr) {
        int p = static_cast<int>(rng.below(len));
        bool dup = false;
        for (int q : pos) dup |= q == p;
        if (dup) continue;
        pos.push_back(p);
        unsigned char e;
        do { e = rng.u8() & symmask; } while (e == 0);
        block[p] ^= e;
    }
    if (where) *where = pos;
}

static long test_codec(const Params &pr, int trials, Rng &rng)
{
    const long before = checks.count;
    void *old = init_rs_char(pr.symsize, pr.gfpoly, pr.fcr, pr.prim, pr.nroots, pr.pad);
    const ReedSolomon rs(pr.symsize, pr.gfpoly, pr.fcr, pr.prim, pr.nroots, pr.pad);
    CHECK((old != nullptr) == rs.valid());
    if (!old) return checks.count - before;

    const int nn = (1 << pr.symsize) - 1;
    const int len = nn - pr.pad;
    const int k = len - pr.nroots;
    const int t = pr.nroots / 2;
    const int mask = nn;
    CHECK(rs.block_length() == len && rs.data_length() == k && rs.parity_length() == pr.nroots);

    for (int trial = 0; trial < trials; trial++) {
        unsigned char clean[255] = {};
        for (int i = 0; i < k; i++) clean[i] = rng.u8() & mask;
        CHECK(rs.encode({clean, static_cast<size_t>(k)}, {clean + k, static_cast<size_t>(pr.nroots)}));
        {  // what encode() made is a code word for the old decoder
            unsigned char tmp[255];
            memcpy(tmp, clean, sizeof tmp);
            int eras[64] = {};
            CHECK(decode_rs_char(old, tmp, eras, 0) == 0);
            CHECK(memcmp(tmp, clean, sizeof tmp) == 0);
        }

        // errors only: 0 .. t+3 errors
        for (int nerr = 0; nerr <= t + 3 && nerr <= len; nerr++) {
            unsigned char a[255], b[255];
            memcpy(a, clean, sizeof a);
            corrupt(rng, a, len, nerr, mask);
            memcpy(b, a, sizeof b);
            int ea[64], eb[64];
            for (int i = 0; i < 64; i++) ea[i] = eb[i] = -7;
            const int ra = decode_rs_char(old, a, ea, 0);
            const int rb = rs.decode({b, static_cast<size_t>(len)}, {eb, 64}, 0);
            CHECK(ra == rb);
            CHECK(memcmp(a, b, sizeof a) == 0);
            CHECK(memcmp(ea, eb, sizeof ea) == 0);
            if (nerr <= t) {  // within the correction capacity: restored, count reported
                CHECK(rb == nerr);
                CHECK(memcmp(b, clean, sizeof b) == 0);
            }
        }

        // erasures plus errors: 2*errors + erasures <= nroots must decode
        for (int rep = 0; rep < 4; rep++) {
            const int neras = static_cast<int>(rng.below(pr.nroots + 1));
            const int room = (pr.nroots - neras) / 2;
            const int nerr = static_cast<int>(rng.below(room + 2));  // sometimes one too many
            if (neras + nerr > len) continue;
            unsigned char a[255], b[255];
            memcpy(a, clean, sizeof a);
            std::vector<int> where;
            corrupt(rng, a, len, neras + nerr, mask, &where);
            memcpy(b, a, sizeof b);
            int ea[64], eb[64];
            for (int i = 0; i < 64; i++) ea[i] = eb[i] = -7;
            for (int i = 0; i < neras; i++) ea[i] = eb[i] = where[i] + pr.pad;  // positions count the pad
            const int ra = decode_rs_char(old, a, ea, neras);
            const int rb = rs.decode({b, static_cast<size_t>(len)}, {eb, 64}, neras);
            CHECK(ra == rb);
            CHECK(memcmp(a, b, sizeof a) == 0);
            CHECK(memcmp(ea, eb, sizeof ea) == 0);
            if (nerr <= room) CHECK(memcmp(b, clean, sizeof b) == 0);
        }

        // arbitrary symbols
        {
            unsigned char a[255] = {}, b[255] = {};
            for (int i = 0; i < len; i++) a[i] = b[i] = rng.u8() & mask;
            int ea[64] = {}, eb[64] = {};
            const int ra = decode_rs_char(old, a, ea, 0);
            const int rb = rs.decode({b, static_cast<size_t>(len)}, {eb, 64}, 0);
            CHECK(ra == rb);
            CHECK(memcmp(a, b, sizeof a) == 0);
            CHECK(memcmp(ea, eb, sizeof ea) == 0);
        }
    }
    free_rs_char(old);
    return checks.count - before;
}

// A valid RS41 frame: two interleaved code words, see rs41_reed_solomon().
static void make_rs41(Rng &rng, uint8_t *frame, unsigned len2)
{
    memset(frame, 0, 560);
    for (int cw = 0; cw < 2; cw++) {
        uint8_t b[255] = {};
        for (unsigned i = 0; i <= len2; i++) b[230 - i] = rng.u8();
        CHECK(cuf::dsp::kVaisalaRs.encode({b, 231}, {b + 231, 24}));
        for (unsigned i = 0; i <= len2; i++) frame[i * 2 + 56 + cw] = b[230 - i];
        for (unsigned i = 0; i <= 23; i++) frame[i + 8 + 24 * cw] = b[254 - i];
    }
    for (int i = 0; i < 8; i++) frame[i] = rng.u8();  // header, not protected
}

static long test_rs41(int trials, Rng &rng)
{
    const long before = checks.count;
    for (int trial = 0; trial < trials; trial++) {
        const unsigned len2 = (trial & 1) ? 230u : 131u;
        uint8_t clean[560];
        make_rs41(rng, clean, len2);
        // errors per code word: 0..14, independently
        const int e0 = static_cast<int>(rng.below(15)), e1 = static_cast<int>(rng.below(15));
        uint8_t a[560];
        memcpy(a, clean, sizeof a);
        for (int cw = 0; cw < 2; cw++) {
            std::vector<unsigned> used;
            const int n = cw ? e1 : e0;
            while (static_cast<int>(used.size()) < n) {
                // a position of this code word: data pair index or parity byte
                unsigned idx;
                const unsigned r = rng.below(len2 + 1 + 24);
                idx = r <= len2 ? r * 2 + 56 + cw : (r - len2 - 1) + 8 + 24 * cw;
                bool dup = false;
                for (unsigned u : used) dup |= u == idx;
                if (dup) continue;
                used.push_back(idx);
                uint8_t e;
                do { e = rng.u8(); } while (!e);
                a[idx] ^= e;
            }
        }
        uint8_t b[560];
        memcpy(b, a, sizeof b);
        const int32_t ra = old_rs41::reedsolomon41(a, 560, len2);
        const int32_t rb = cuf::dsp::rs41_reed_solomon({b, 560}, len2);
        CHECK(ra == rb);
        CHECK(memcmp(a, b, sizeof a) == 0);
        if (e0 <= 12 && e1 <= 12) {
            CHECK(rb == e0 + e1);
            CHECK(memcmp(b, clean, sizeof b) == 0);
        }
        // the short-then-long sequence of decode41()
        uint8_t c[560], d[560];
        memcpy(c, a, 560);  // a is already processed once, like a retry; any content is fine
        for (int i = 0; i < 8; i++) c[rng.below(518)] ^= rng.u8();
        memcpy(d, c, 560);
        int32_t rc = old_rs41::reedsolomon41(c, 560, 131);
        if (rc < 0) rc = old_rs41::reedsolomon41(c, 560, 230);
        const int32_t rd = cuf::dsp::rs41_reed_solomon_auto({d, 560});
        CHECK(rc == rd);
        CHECK(memcmp(c, d, 560) == 0);
    }
    // too short a buffer is refused instead of read out of bounds
    uint8_t small[320] = {};
    CHECK(cuf::dsp::rs41_reed_solomon({small, 320}, 230) == -1);
    CHECK(cuf::dsp::rs41_reed_solomon({small, 319}, 131) == -1);
    CHECK(cuf::dsp::rs41_reed_solomon({small, 320}, 131) == 0);  // all zero is a code word
    return checks.count - before;
}

static long test_rs92(int trials, Rng &rng)
{
    const long before = checks.count;
    for (int trial = 0; trial < trials; trial++) {
        uint8_t clean[301] = {};
        uint8_t cw[255] = {};
        for (unsigned i = 0; i <= 209; i++) cw[230 - i] = rng.u8();
        CHECK(cuf::dsp::kVaisalaRs.encode({cw, 231}, {cw + 231, 24}));
        for (unsigned i = 0; i <= 209; i++) clean[i + 6] = cw[230 - i];
        for (unsigned i = 0; i <= 23; i++) clean[i + 216] = cw[254 - i];
        for (int i = 0; i < 6; i++) clean[i] = rng.u8();
        const int nerr = static_cast<int>(rng.below(16));
        uint8_t a[301];
        memcpy(a, clean, sizeof a);
        std::vector<unsigned> used;
        while (static_cast<int>(used.size()) < nerr) {
            const unsigned idx = 6 + rng.below(234);
            bool dup = false;
            for (unsigned u : used) dup |= u == idx;
            if (dup) continue;
            used.push_back(idx);
            uint8_t e;
            do { e = rng.u8(); } while (!e);
            a[idx] ^= e;
        }
        uint8_t b[301];
        memcpy(b, a, sizeof b);
        const int32_t ra = old_rs92::reedsolomon92(a, 301);
        const int32_t rb = cuf::dsp::rs92_reed_solomon({b, 240});
        CHECK(ra == rb);
        CHECK(memcmp(a, b, sizeof a) == 0);
        if (nerr <= 12) {
            CHECK(rb == nerr);
            CHECK(memcmp(b, clean, sizeof b) == 0);
        }
    }
    uint8_t small[239] = {};
    CHECK(cuf::dsp::rs92_reed_solomon({small, 239}) == -1);
    return checks.count - before;
}

int main()
{
    Rng rng(0x52534331);
    initrsc();

    // decodersc() of rsc.cpp against kVaisalaRs directly
    for (int trial = 0; trial < 2000; trial++) {
        unsigned char a[256] = {}, b[256] = {};
        for (int i = 0; i < 231; i++) a[i] = rng.u8();
        CHECK(cuf::dsp::kVaisalaRs.encode({a, 231}, {a + 231, 24}));
        corrupt(rng, a, 255, static_cast<int>(rng.below(16)), 0xff);
        memcpy(b, a, sizeof b);
        uint32_t eras[24] = {};
        const int ra = decodersc(reinterpret_cast<char *>(a), eras, 0);
        const int rb = cuf::dsp::kVaisalaRs.decode({b, 255});
        CHECK(ra == rb);
        CHECK(memcmp(a, b, sizeof a) == 0);
    }
    const long n_direct = checks.count;

    const Params sets[] = {
        {8, 0x11d, 0, 1, 24, 0},     // Vaisala RS41/RS92
        {8, 0x187, 112, 11, 32, 0},  // CCSDS: prim != 1, fcr != 0
        {8, 0x11d, 1, 1, 16, 20},    // shortened
        {8, 0x11d, 0, 1, 32, 100},   // shortened, most parity this build allows
        {5, 0x25, 1, 1, 6, 0},       // small field
        {4, 0x13, 1, 1, 4, 2},       // small field, shortened
        {8, 0x11d, 0, 1, 2, 0},      // single error correcting
        {8, 0x11c, 0, 1, 24, 0},     // not a primitive polynomial: both must refuse
        {8, 0x11d, 0, 0, 24, 0},     // bad prim: both must refuse
    };
    long n_codec = 0;
    for (const Params &p : sets) n_codec += test_codec(p, 400, rng);

    const long n41 = test_rs41(3000, rng);
    const long n92 = test_rs92(3000, rng);

    printf("CUFSonde Reed-Solomon: all %ld checks passed (old decodersc: %ld, old decode_rs_char over 9 codes: %ld, "
           "RS41 frames: %ld, RS92 frames: %ld)\n",
           checks.count, n_direct, n_codec, n41, n92);
}
