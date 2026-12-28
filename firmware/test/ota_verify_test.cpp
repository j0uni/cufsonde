// SPDX-License-Identifier: GPL-3.0-or-later
// Host round trip for scripts/fw-sign.py. The device's policy and verification run
// unchanged, using files for HTTPS and memory for the installer.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "ota_policy.hpp"
#include "ota_update.hpp"
#include "ota_verify.hpp"

using namespace cuf::ota;

namespace {

bool read_file(const std::string& path, std::vector<std::uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

struct FilePort final : Port {
    std::string dir;
    std::string pubkey;
    std::vector<std::uint8_t> image;
    std::size_t sent = 0;
    Sha256 sha;

    std::string variant;
    std::size_t activated = 0;

    bool busy() override { return false; }
    Error open(Asset asset, std::size_t& n) override {
        static constexpr const char* names[] = {"manifest.txt", "manifest.sig", "firmware.bin", "webui.bin"};
        sent = 0;
        if (!read_file(dir + "/" + variant + "-" + names[static_cast<unsigned>(asset)], image)) return Error::Missing;
        n = image.size();
        return Error::None;
    }
    int read(std::uint8_t* out, std::size_t cap) override {
        const std::size_t n = std::min(cap, image.size() - sent);
        std::memcpy(out, image.data() + sent, n);
        sent += n;
        return static_cast<int>(n);
    }
    void close() override {}
    bool signature(const std::uint8_t* text, std::size_t n, const std::uint8_t* sig, std::size_t s) override {
        return verify_manifest_signature(pubkey.c_str(), text, n, sig, s);
    }
    void hash_begin() override { sha.begin(); }
    bool hash_update(const std::uint8_t* data, std::size_t len) override { return sha.update(data, len); }
    bool hash_finish(Digest& hex) override { return sha.finish(hex); }
    InstallError write(Asset, std::size_t size, const ImageReader& reader) override {
        std::uint8_t buffer[4100];
        for (std::size_t at = 0; at < size;) {
            const int got = reader(buffer, std::min(sizeof buffer, size - at));
            if (got <= 0) return InstallError::Interrupted;
            at += got;
        }
        activated = size;
        return InstallError::None;
    }
    void progress(unsigned) override {}

};

// FIPS 180 test vectors, so a broken digest cannot pass by agreeing with itself.
bool sha256_known_answers() {
    char hex[65];
    Sha256 sha;
    sha.begin();
    if (!sha.update(reinterpret_cast<const std::uint8_t*>("abc"), 3) || !sha.finish(hex) ||
        std::strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") != 0) {
        return false;
    }
    if (sha.update(nullptr, 0) || sha.finish(hex)) {  // not without begin()
        return false;
    }
    sha.begin();  // in pieces
    const char* text = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    for (std::size_t i = 0; i < std::strlen(text); i += 7) {
        sha.update(reinterpret_cast<const std::uint8_t*>(text) + i, std::min<std::size_t>(7, std::strlen(text) - i));
    }
    return sha.finish(hex) &&
           std::strcmp(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (!sha256_known_answers()) {
        std::fprintf(stderr, "SHA-256 known answers failed\n");
        return 2;
    }
    if (argc != 8) {
        std::fprintf(stderr, "usage: %s pubkey.pem release-dir file-variant expected-variant channel sequence slot-size\n", argv[0]);
        return 2;
    }
    FilePort port;
    std::vector<std::uint8_t> pem;
    if (!read_file(argv[1], pem)) return 2;
    port.pubkey.assign(pem.begin(), pem.end());
    port.dir = argv[2];
    port.variant = argv[3];
    const Channel channel = std::strcmp(argv[5], "dev") == 0 ? Channel::Dev : Channel::Prod;
    const auto sequence = static_cast<std::uint32_t>(std::strtoul(argv[6], nullptr, 10));
    const auto slot = std::strtoul(argv[7], nullptr, 0);
    Manifest release{};
    auto error = read_release(port, argv[4], channel, release);
    std::size_t firmware = 0;
    std::size_t pages = 0;
    if (error == Error::None && newer(release, channel, sequence)) {
        if (release.firmware.size > slot) error = Error::TooLarge;
        else error = download(port, Asset::Firmware, release.firmware);
        firmware = port.activated;
        if (error == Error::None) {
            port.activated = 0;
            error = download(port, Asset::Pages, release.pages);
            pages = port.activated;
        }
    }
    std::printf("%u %zu %zu\n", static_cast<unsigned>(error), firmware, pages);
    return 0;
}
