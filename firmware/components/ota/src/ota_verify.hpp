// SPDX-License-Identifier: GPL-3.0-or-later
// The cryptographic checks of the update, on mbedTLS only (no ESP-IDF includes), so the
// host test runs this same code against releases made by scripts/fw-sign.py.
#pragma once
#include <cstddef>
#include <cstdint>

#include <mbedtls/md.h>

namespace cuf::ota {

// True only when sig is a DER ECDSA signature by the P-256 key in public_key_pem over the
// SHA-256 of the text bytes. This is what "openssl dgst -sha256 -sign" writes.
bool verify_manifest_signature(const char* public_key_pem, const std::uint8_t* text, std::size_t text_len,
                               const std::uint8_t* sig, std::size_t sig_len);

// Streaming SHA-256 with the digest as 64 lowercase hex characters, as in the manifest.
class Sha256 {
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    void begin();
    bool update(const std::uint8_t* data, std::size_t len);
    bool finish(char hex[65]);

private:
    mbedtls_md_context_t ctx_;
    bool ok_ = false;
};

}  // namespace cuf::ota
