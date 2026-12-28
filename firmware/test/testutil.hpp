// SPDX-License-Identifier: GPL-3.0-or-later
// Small helpers for the decoder support host tests.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// Deterministic generator (xorshift64*), so every run tests the same cases.
struct Rng {
    std::uint64_t s;
    explicit Rng(std::uint64_t seed) : s(seed ? seed : 1) {}
    std::uint64_t next()
    {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 0x2545F4914F6CDD1DULL;
    }
    std::uint32_t u32() { return static_cast<std::uint32_t>(next() >> 32); }
    std::uint8_t u8() { return static_cast<std::uint8_t>(next() >> 56); }
    // uniform in [0, n)
    std::uint32_t below(std::uint32_t n) { return n ? static_cast<std::uint32_t>((next() >> 11) % n) : 0; }
    // uniform in [lo, hi)
    double real(double lo, double hi) { return lo + (hi - lo) * (static_cast<double>(next() >> 11) / 9007199254740992.0); }
};

// Counts checks; a failed check prints where and stops the test (also with NDEBUG).
struct Checks {
    long count = 0;
    void operator()(bool ok, const char *expr, const char *file, int line)
    {
        ++count;
        if (!ok) {
            fprintf(stderr, "%s:%d: check failed: %s (after %ld passed)\n", file, line, expr, count - 1);
            exit(1);
        }
    }
};
#define CHECK(x) checks((x), #x, __FILE__, __LINE__)

inline bool same_bits(double a, double b) { return memcmp(&a, &b, sizeof a) == 0; }
inline bool same_bits(float a, float b) { return memcmp(&a, &b, sizeof a) == 0; }
