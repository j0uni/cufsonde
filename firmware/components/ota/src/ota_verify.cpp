// SPDX-License-Identifier: GPL-3.0-or-later
#include "ota_verify.hpp"

#include <cstring>

#include <mbedtls/pk.h>
#include <mbedtls/version.h>

namespace cuf::ota {

bool verify_manifest_signature(const char* public_key_pem, const std::uint8_t* text, std::size_t text_len,
                               const std::uint8_t* sig, std::size_t sig_len) {
    if (!public_key_pem || !text || !sig || text_len == 0 || sig_len == 0) {
        return false;
    }
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    unsigned char hash[32];
    if (!md || mbedtls_md(md, text, text_len, hash) != 0) {
        return false;
    }
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    // The PEM parser wants the length with the terminating NUL.
    int r = mbedtls_pk_parse_public_key(&pk, reinterpret_cast<const unsigned char*>(public_key_pem),
                                        std::strlen(public_key_pem) + 1);
    // Only the one algorithm the release tooling uses; another key type in the pinned file is
    // a provisioning mistake, not something to accept.
    if (r == 0 && mbedtls_pk_get_type(&pk) != MBEDTLS_PK_ECKEY) r = -1;
    if (r == 0) {
        const auto* key = mbedtls_pk_ec(pk);
#if MBEDTLS_VERSION_NUMBER >= 0x03060000
        const auto group = mbedtls_ecp_keypair_get_group_id(key);
#else
        const auto group = key->grp.id;
#endif
        if (group != MBEDTLS_ECP_DP_SECP256R1) r = -1;
    }
    if (r == 0) {
        r = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, sizeof hash, sig, sig_len);
    }
    mbedtls_pk_free(&pk);
    return r == 0;
}

Sha256::Sha256() { mbedtls_md_init(&ctx_); }

Sha256::~Sha256() { mbedtls_md_free(&ctx_); }

void Sha256::begin() {
    mbedtls_md_free(&ctx_);
    mbedtls_md_init(&ctx_);
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    ok_ = md && mbedtls_md_setup(&ctx_, md, 0) == 0 && mbedtls_md_starts(&ctx_) == 0;
}

bool Sha256::update(const std::uint8_t* data, std::size_t len) {
    ok_ = ok_ && mbedtls_md_update(&ctx_, data, len) == 0;
    return ok_;
}

bool Sha256::finish(char hex[65]) {
    unsigned char hash[32];
    if (!ok_ || mbedtls_md_finish(&ctx_, hash) != 0) {
        ok_ = false;
        return false;
    }
    ok_ = false;
    static constexpr char kDigits[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        hex[2 * i] = kDigits[hash[i] >> 4];
        hex[2 * i + 1] = kDigits[hash[i] & 15];
    }
    hex[64] = 0;
    return true;
}

}  // namespace cuf::ota
