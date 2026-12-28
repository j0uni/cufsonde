// SPDX-License-Identifier: GPL-3.0-or-later
// Manifest and transfer checks shared by the device and the fake host port.
#pragma once
#include "ota_policy.hpp"
#include "cuf/local_update.hpp"

namespace cuf::ota {

enum class Asset { Manifest, Signature, Firmware, Pages };

class Port {
public:
    virtual ~Port() = default;
    virtual bool busy() = 0;
    virtual Error open(Asset asset, std::size_t& size) = 0;
    virtual int read(std::uint8_t* out, std::size_t size) = 0;
    virtual void close() = 0;
    virtual bool signature(const std::uint8_t* text, std::size_t n,
                           const std::uint8_t* sig, std::size_t size) = 0;
    virtual void hash_begin() = 0;
    virtual bool hash_update(const std::uint8_t* bytes, std::size_t size) = 0;
    virtual bool hash_finish(Digest& digest) = 0;
    virtual InstallError write(Asset asset, std::size_t size, const ImageReader& read) = 0;
    virtual void progress(unsigned percent) = 0;
};

Error read_release(Port& port, std::string_view variant, Channel channel, Manifest& out);
Error download(Port& port, Asset asset, const File& expected);

}  // namespace cuf::ota
