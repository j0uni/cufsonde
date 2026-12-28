// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <functional>
#include <string_view>

#include "cuf/app_position.hpp"

namespace cuf {

// TCP records can end at the closing brace or a newline, regardless of recv() boundaries.
class AppPositionInput {
public:
    using Sink = std::function<void(const AppPosition &)>;
    void feed(std::string_view bytes, const Sink &sink);
    void reset();

private:
    std::array<char, 192> record_{};
    std::size_t length_ = 0;
    unsigned depth_ = 0;
    bool quoted_ = false;
    bool escaped_ = false;
    bool discard_ = false;
};

}  // namespace cuf
