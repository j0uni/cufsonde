// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

#include "ota_update.hpp"

using namespace cuf::ota;

namespace {
const std::string hash(64, 'a');
const std::string line = "CUF2 esp32-heltec-v2 prod 55 0.3.0 " + std::to_string(6000) +
                         " " + hash + " 4160 " + hash + "\n";

std::string change(std::string text, std::string_view from, std::string_view to) {
    return text.replace(text.find(from), from.size(), to);
}

struct FakePort final : Port {
    std::array<std::string, 4> files{line, "signature", std::string(6000, 'f'), std::string(4160, 'p')};
    Error open_error = Error::None;
    InstallError write_error = InstallError::None;
    bool valid_signature = true;
    bool good_hash = true;
    bool flash_ok = true;
    bool stopped = false;
    bool opened = false;
    bool cut = false;
    unsigned cancel_after = 0;
    unsigned reads = 0;
    unsigned activations = 0;
    unsigned writes = 0;
    unsigned signature_calls = 0;
    Asset selected{};
    std::size_t done = 0;
    std::size_t hashed = 0;
    unsigned percent = 0;

    bool busy() override { return stopped || (cancel_after && reads >= cancel_after); }

    Error open(Asset asset, std::size_t& size) override {
        assert(!opened);
        if (open_error != Error::None) return open_error;
        selected = asset;
        done = 0;
        size = files[static_cast<unsigned>(asset)].size();
        opened = true;
        return Error::None;
    }

    int read(std::uint8_t* out, std::size_t cap) override {
        assert(opened);
        ++reads;
        if (cut && done != 0) return 0;
        const auto& file = files[static_cast<unsigned>(selected)];
        const auto n = std::min({cap, file.size() - done, std::size_t{1400}});
        std::memcpy(out, file.data() + done, n);
        done += n;
        return static_cast<int>(n);
    }

    void close() override { opened = false; }

    bool signature(const std::uint8_t*, std::size_t, const std::uint8_t*, std::size_t) override {
        assert(!opened);
        ++signature_calls;
        return valid_signature;
    }

    void hash_begin() override { hashed = 0; }
    bool hash_update(const std::uint8_t*, std::size_t size) override {
        hashed += size;
        return good_hash;
    }
    bool hash_finish(Digest& sum) override {
        assert(!opened);
        std::strcpy(sum, hash.c_str());
        return true;
    }

    InstallError write(Asset, std::size_t size, const ImageReader& reader) override {
        ++writes;
        std::uint8_t chunk[1536];
        for (std::size_t at = 0; at < size;) {
            const int n = reader(chunk, std::min(sizeof chunk, size - at));
            if (n <= 0) return InstallError::Interrupted;
            at += n;
        }
        assert(!opened && hashed == size && percent == 100);
        if (!flash_ok) return InstallError::Corrupt;
        if (write_error != InstallError::None) return write_error;
        ++activations;
        return InstallError::None;
    }
    void progress(unsigned value) override { percent = value; }
};

void manifest_tests() {
    Manifest parsed{};
    assert(parse_manifest(line, parsed));
    assert(std::string_view(parsed.variant) == "esp32-heltec-v2");
    assert(std::string_view(parsed.version) == "0.3.0");
    assert(parsed.channel == Channel::Prod && parsed.sequence == 55);
    assert(parsed.firmware.size == 6000 && parsed.pages.size == 4160 && parsed.pages.sha == hash);
    for (const auto& bad : {
             change(line, "CUF2", "CUF1"), change(line, "prod", "stable"),
             change(line, "esp32-heltec-v2", std::string(32, 't')),
             change(line, "0.3.0", std::string(32, 'v')), change(line, "0.3.0", "v/../x"),
             change(line, "55", "055"), change(line, "55", "+55"),
             change(line, "55", "4294967296"), change(line, "55", "0"),
             change(line, "6000", "4294967296"), change(line, "6000", "-1"),
             change(line, "4160", "0"), change(line, "prod ", "prod  "),
             change(line, "55", "55 55"), change(line, hash, hash.substr(1)),
             change(line, hash, std::string(64, 'A')), change(line, hash, std::string(65, 'a')),
             change(line, "\n", " \n"), change(line, "\n", " prod\n"),
             change(line, "\n", "\r\n"), change(line, "\n", "\n\n"),
             change(line, "\n", ""), change(line, "prod", "prod\t"),
             line + std::string(256, 'x'), change(line, "55", std::string("55\0", 3)),
         }) {
        assert(!parse_manifest(bad, parsed));
        assert(parsed.sequence == 55);
    }
    assert(newer(parsed, Channel::Prod, 54));
    assert(!newer(parsed, Channel::Prod, 55));
    assert(!newer(parsed, Channel::Prod, 56));
    assert(newer(parsed, Channel::Dev, 99));
    assert(parse_manifest(change(line, "prod", "dev"), parsed));
    assert(newer(parsed, Channel::Prod, 99));
    assert(!newer(parsed, Channel::Dev, 99));
}

void schedule_and_url_tests() {
    Settings settings{};
    assert(check_in(settings, {}, 299, 0, 300) == 1);
    assert(check_in(settings, {}, 899, 0, 900) == 1);
    assert(check_in(settings, {}, 900, 0, 900) == 0);
    const CheckTime stable{42, 1000000};
    assert(check_in(settings, stable, 43, 0, 900) == 7 * 86400 - 1);
    assert(check_in(settings, {{}, 1000000}, 4, 1000001, 900) == 7 * 86400 - 1);
    assert(check_in(settings, {{}, 1000000}, 4, 2000000, 900) == 896);
    assert(check_in(settings, {{}, 1000000}, 900, 2000000, 900) == 0);
    assert(!age({{}, 1000000}, 4, 0));
    assert(!age({{}, 1000000}, 4, 999999));
    settings.interval_days = 30;
    assert(check_in(settings, stable, 42, 0, 900) == 30 * 86400);
    settings.channel = Channel::Dev;
    assert(check_in(settings, stable, 42, 0, 900) == 86400);
    assert(check_in(settings, stable, 86442, 0, 900) == 0);

    assert(allowed_url("https://github.com/j0uni/cufsonde/releases/latest/download/a"));
    assert(allowed_url("https://release-assets.githubusercontent.com/" + std::string(900, 'a')));
    for (auto bad : {"http://github.com/a", "https://github.com.evil.test/a", "https://github.com@evil.test/a",
                     "https://evil.test/github.com", "https://githubusercontent.com/a", "https://a..githubusercontent.com/a",
                     "https://a@b.githubusercontent.com/a", "https://github.com:443/a", "//github.com/a",
                     "https://github.com\\evil.test/a", "https://github.com/a#part", "https://github.com/a b"}) {
        assert(!allowed_url(bad));
    }
    assert(!allowed_url("https://github.com/" + std::string(kUrlMax, 'a')));
}

void transfer_tests() {
    Manifest parsed{};
    FakePort check;
    assert(read_release(check, "esp32-heltec-v2", Channel::Prod, parsed) == Error::None);
    assert(check.signature_calls == 1 && check.writes == 0);
    assert(read_release(check, "esp32-heltec-v2", Channel::Dev, parsed) == Error::Target);
    assert(read_release(check, "esp32s3-sx1262", Channel::Prod, parsed) == Error::Target);
    check.valid_signature = false;
    check.files[0] = "malformed";
    assert(read_release(check, "esp32-heltec-v2", Channel::Prod, parsed) == Error::Signature);
    check.valid_signature = true;
    assert(read_release(check, "esp32-heltec-v2", Channel::Prod, parsed) == Error::Manifest);

    FakePort absent;
    absent.open_error = Error::Missing;
    assert(read_release(absent, "esp32-heltec-v2", Channel::Prod, parsed) == Error::Missing);
    assert(absent.signature_calls == 0);

    for (const auto asset : {Asset::Firmware, Asset::Pages}) {
        const auto& file = asset == Asset::Firmware ? parsed.firmware : parsed.pages;
        FakePort ok;
        assert(download(ok, asset, file) == Error::None && ok.activations == 1);
        FakePort length;
        length.files[static_cast<unsigned>(asset)] += 'x';
        assert(download(length, asset, file) == Error::Size && length.writes == 0 && !length.opened);
        FakePort digest;
        auto wrong = file;
        wrong.sha[0] = 'b';
        assert(download(digest, asset, wrong) == Error::Digest && digest.activations == 0);
        FakePort network;
        network.cut = true;
        assert(download(network, asset, file) == Error::Network && network.activations == 0);
        FakePort busy;
        busy.cancel_after = 2;
        assert(download(busy, asset, file) == Error::Busy && busy.activations == 0);
        FakePort paused;
        paused.stopped = true;
        assert(download(paused, asset, file) == Error::Busy && paused.writes == 0);
        FakePort flash;
        flash.flash_ok = false;
        assert(download(flash, asset, file) == Error::Flash && flash.activations == 0);
        FakePort heap;
        heap.good_hash = false;
        assert(download(heap, asset, file) == Error::Memory && heap.activations == 0);
    }
}
}  // namespace

int main() {
    manifest_tests();
    schedule_and_url_tests();
    transfer_tests();
    for (const auto e : {Error::Network, Error::Memory, Error::Size, Error::Digest}) assert(passing(e));
    for (const auto e : {Error::None, Error::Missing, Error::Busy, Error::Signature, Error::Rollback, Error::Storage}) assert(!passing(e));
    std::puts("OTA policy and download checks passed");
}
