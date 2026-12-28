// SPDX-License-Identifier: GPL-3.0-or-later
// Signed release manifest line. CUFSonde's own code, carried over from an
// earlier Arduino-based build with unchanged behaviour.
//
// Format, exactly one line with single spaces and a trailing newline:
//   CUF1 <variant> <sequence> <fsMajor> <fsMinor> <size> <sha256 as 64 lowercase hex>\n
// The signature over this text is checked by the caller.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace cuf {

struct Manifest {
    unsigned sequence;
    unsigned fsMajor;
    unsigned fsMinor;
    unsigned size;
    char variant[16];
    char sha[65];
};

// Accepts the manifest only if it is for this variant, newer than `current`, built for the
// same filesystem layout version, not larger than `max` bytes, and in canonical form.
inline bool parseManifest(const char *text, const char *variant, unsigned current,
                          unsigned major, unsigned minor, unsigned max, Manifest &m) {
    if (!text || std::strlen(text) > 150) {
        return false;
    }
    int n = 0;
    if (std::sscanf(text, "CUF1 %15s %u %u %u %u %64s%n", m.variant, &m.sequence, &m.fsMajor,
                    &m.fsMinor, &m.size, m.sha, &n) != 6) {
        return false;
    }
    if (std::strcmp(m.variant, variant) != 0 || m.sequence <= current || m.fsMajor != major ||
        m.fsMinor != minor || m.size == 0 || m.size > max || std::strlen(m.sha) != 64) {
        return false;
    }
    for (const char *p = m.sha; *p; p++) {
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) {
            return false;
        }
    }
    char canonical[160];
    std::snprintf(canonical, sizeof canonical, "CUF1 %s %u %u %u %u %s\n", m.variant,
                  m.sequence, m.fsMajor, m.fsMinor, m.size, m.sha);
    return std::strcmp(canonical, text) == 0;
}

}  // namespace cuf
