// SPDX-License-Identifier: GPL-3.0-or-later
// Counting assert for the host tests of config/ and net/.
#pragma once
#include <cstdio>
#include <cstdlib>

inline int g_checks = 0;
#define CHECK(cond)                                                                  \
    do {                                                                             \
        ++g_checks;                                                                  \
        if (!(cond)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                            \
        }                                                                            \
    } while (0)
