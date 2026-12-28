// SPDX-License-Identifier: GPL-3.0-or-later
// CUF2 USB set-up without the device parts: the console line assembler, which protocol a
// line belongs to, and the CUF2 commands and replies. Pure C++, tested on the host
// (firmware/test/app_cuf2_test.cpp) and run by test/cuf_usb_device_sim.cpp.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "cuf/net_provision.hpp"

namespace cuf::net {

// A PUT can carry the full stored document plus room for board pins, white space and
// unknown keys. Saving still requires the compact document to fit config::kMaxJsonBytes.
inline constexpr std::size_t kCuf2MaxJson = 6144;
// "!CUF2 PUT 6144 89abcdef " is 24 bytes; a line longer than this is not read to its end.
inline constexpr std::size_t kConsoleMaxLine = kCuf2MaxJson + 32;
// A CUF1 request is at most about 2.5 kB of hex; longer lines were never answered.
inline constexpr std::size_t kCuf1MaxLine = 3072;

// CRC-32 as in zlib, PNG and Ethernet (reflected 0xEDB88320, initial and final 0xFFFFFFFF).
std::uint32_t crc32(std::string_view bytes);

// Collects console bytes into lines. The buffer lives on the heap, grows in 1 kB steps, is
// zeroed after every line (a line may hold passwords) and is given back after a long line.
class LineAssembler {
public:
    explicit LineAssembler(std::size_t max_line = kConsoleMaxLine) : max_(max_line) {}

    // Calls on_line(std::string_view line, bool overflow) for every non-empty line that ends
    // in `data`. `overflow`: the line was longer than the limit and `line` is only its start.
    template <typename OnLine>
    void feed(const char* data, std::size_t size, OnLine&& on_line) {
        for (std::size_t i = 0; i < size; ++i) {
            const char c = data[i];
            if (c == '\n' || c == '\r') {
                if (!line_.empty()) on_line(std::string_view(line_.data(), line_.size()), overflow_);
                wipe();
            } else if (line_.size() >= max_) {
                overflow_ = true;
            } else {
                if (line_.size() == line_.capacity()) line_.reserve(line_.capacity() + kStep);
                line_.push_back(c);
            }
        }
    }

    std::size_t capacity() const { return line_.capacity(); }

private:
    static constexpr std::size_t kStep = 1024;
    void wipe();

    std::vector<char> line_;
    std::size_t max_;
    bool overflow_ = false;
};

enum class LineKind {
    Ignore,  // too long for CUF1 and not CUF2: say nothing
    Cuf1,    // handle_provision_line() decides, as before CUF2 existed
    Cuf2,    // handle_cuf2_line()
};

// `cuf2`: whether the application gave a ConfigAccess. Without one, "!CUF2..." lines go to
// the CUF1 handler and get its "CUF1 ERR invalid fields", exactly as on older firmware.
LineKind classify_line(std::string_view line, bool overflow, bool cuf2);

// "CUF2 CONFIG <length> <crc32> <json>"
std::string cuf2_config_line(std::string_view json);

// The reply to one "!CUF2..." line, without line end. Never empty.
//   CUF2 READY max=<bytes> | CUF2 CONFIG ... | CUF2 OK restart=0|1 | CUF2 ERR <code> [...]
// Error codes: syntax, too-large, length, crc, json, field <path> <reason>, storage, busy.
std::string handle_cuf2_line(ConfigAccess& access, std::string_view line, bool overflow);

}  // namespace cuf::net
