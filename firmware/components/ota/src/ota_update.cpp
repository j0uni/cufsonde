// SPDX-License-Identifier: GPL-3.0-or-later
#include "ota_update.hpp"

#include <cstring>

namespace cuf::ota {
namespace {

Error read_small(Port& port, Asset asset, std::uint8_t* out, std::size_t limit, std::size_t& size) {
    Error error = port.busy() ? Error::Busy : port.open(asset, size);
    if (error == Error::None) {
        if (!size || size > limit) error = Error::Manifest;
        for (std::size_t done = 0; error == Error::None && done < size;) {
            const int got = port.read(out + done, size - done);
            if (port.busy()) error = Error::Busy;
            else if (got <= 0 || static_cast<std::size_t>(got) > size - done) error = Error::Network;
            else done += got;
        }
    }
    port.close();
    return error;
}

}  // namespace

Error read_release(Port& port, std::string_view variant, Channel channel, Manifest& out) {
    std::uint8_t line[kManifestMax];
    std::uint8_t sig[kSignatureMax];
    std::size_t n = 0, s = 0;
    Error error = read_small(port, Asset::Manifest, line, sizeof line, n);
    if (error != Error::None) return error;
    error = read_small(port, Asset::Signature, sig, sizeof sig, s);
    if (error == Error::Missing) return Error::Network;  // A published manifest must have a signature.
    if (error != Error::None) return error;
    if (!port.signature(line, n, sig, s)) return Error::Signature;
    Manifest parsed{};
    if (!parse_manifest({reinterpret_cast<const char*>(line), n}, parsed)) return Error::Manifest;
    if (parsed.variant != variant || parsed.channel != channel) return Error::Target;
    out = parsed;
    return Error::None;
}

Error download(Port& port, Asset asset, const File& expected) {
    std::size_t size = 0;
    Error error = port.busy() ? Error::Busy : port.open(asset, size);
    if (error == Error::None && size != expected.size) error = Error::Size;
    if (error != Error::None) {
        port.close();
        return error == Error::Missing ? Error::Network : error;
    }
    std::size_t done = 0;
    port.hash_begin();
    const InstallError installed = port.write(asset, size, [&](std::uint8_t* out, std::size_t cap) -> int {
        if (port.busy()) {
            error = Error::Busy;
            return -1;
        }
        const int got = port.read(out, cap);
        if (port.busy()) error = Error::Busy;
        else if (got <= 0 || static_cast<std::size_t>(got) > cap ||
                 static_cast<std::size_t>(got) > size - done) error = Error::Network;
        else if (!port.hash_update(out, got)) error = Error::Memory;
        if (error != Error::None) return -1;
        done += got;
        if (done == size) {
            // Release TLS and require the signed digest before the installer gets its last
            // chunk. The installer cannot finish or switch slots on a short read.
            port.close();
            Digest actual{};
            if (!port.hash_finish(actual) || std::strcmp(actual, expected.sha) != 0) {
                error = Error::Digest;
                return -1;
            }
        }
        port.progress(static_cast<unsigned>(done * 100 / size));
        return got;
    });
    port.close();
    if (error != Error::None) return error;
    if (installed == InstallError::None) return Error::None;
    if (installed == InstallError::Busy || port.busy()) return Error::Busy;
    if (installed == InstallError::TooLarge) return Error::TooLarge;
    return Error::Flash;
}

}  // namespace cuf::ota
