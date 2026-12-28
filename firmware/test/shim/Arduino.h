// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for <Arduino.h>, only for compiling unmodified rdz-reference/ sources in the
// equivalence tests (firmware/test/run-decoder-support-tests.sh). Not used by the firmware.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

typedef uint8_t byte;

#ifndef PI
#define PI 3.1415926535897932384626433832795
#endif

class String {
public:
    String() = default;
    String(const std::string &s) : s_(s) {}
    const char *c_str() const { return s_.c_str(); }

private:
    std::string s_;
};

struct SerialShim {
    template <typename... A> void printf(const char *, A...) {}
    template <typename T> void print(const T &) {}
    template <typename T> void println(const T &) {}
    void println() {}
};
inline SerialShim Serial;
