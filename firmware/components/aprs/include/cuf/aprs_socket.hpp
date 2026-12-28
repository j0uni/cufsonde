// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cuf/aprs_session.hpp"

namespace cuf::aprs {

// The device's single APRS socket. Only the event task drives it. DNS uses the existing
// lwIP task and a mailbox that stays alive even if the socket closes during a lookup.
class EspSocket final : public Transport {
public:
    EspSocket() = default;
    ~EspSocket() override;
    EspSocket(const EspSocket &) = delete;
    EspSocket &operator=(const EspSocket &) = delete;

    void start(std::string_view host, std::uint16_t port) override;
    Open pollOpen() override;
    int read(std::span<char> bytes) override;
    int write(std::span<const char> bytes) override;
    void close() override;

private:
    Open startConnect(std::uint32_t address);

    int fd_ = -1;
    Text<64> host_;
    std::uint16_t port_ = 0;
    bool ownsLookup_ = false;
};

}  // namespace cuf::aprs
