// SPDX-License-Identifier: GPL-3.0-or-later
// Local firmware update (components/ota/src/local_update.cpp): which files are accepted, and
// that no refused, interrupted or damaged upload ever changes what starts next.
// With arguments "<image> <target> <chip id>" or "<webui.bin>" it checks a really built file instead.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "cuf/local_update.hpp"

using namespace cuf::ota;
using Bytes = std::vector<std::uint8_t>;

static int checks = 0;
#define CHECK(x)                                                      \
    do {                                                              \
        ++checks;                                                     \
        if (!(x)) {                                                   \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
            std::exit(1);                                             \
        }                                                             \
    } while (0)

static Bytes image(std::size_t size, const char* target = "esp32-sx127x-40", std::uint8_t chip = 0) {
    Bytes b(size);
    for (std::size_t i = 0; i < size; ++i) b[i] = static_cast<std::uint8_t>(i * 7);
    std::fill(b.begin(), b.begin() + kImageHeadBytes, 0);
    b[0] = 0xE9;
    b[12] = chip;
    const std::uint8_t desc[] = {0x32, 0x54, 0xCD, 0xAB};
    std::copy(desc, desc + 4, b.begin() + 32);
    std::strcpy(reinterpret_cast<char*>(&b[48]), "0.2.1");
    std::strcpy(reinterpret_cast<char*>(&b[80]), "cufsonde");
    b[176] = 0xAB; b[177] = 0x12; b[178] = 0xCD; b[179] = 0x04;
    std::memcpy(&b[288], "CUFT", 4);
    std::strcpy(reinterpret_cast<char*>(&b[292]), target);
    return b;
}

struct FakeSink final : ImageSink {
    std::size_t room = 0x180000;
    InstallError begin_error = InstallError::None;
    std::size_t fail_write_at = SIZE_MAX;
    bool finish_ok = true, activate_ok = true;
    Bytes flash;
    int begins = 0, aborts = 0, finishes = 0;
    bool active = false;

    std::size_t capacity() override { return room; }
    InstallError begin() override { ++begins; return begin_error; }
    bool write(std::span<const std::uint8_t> d) override {
        if (flash.size() + d.size() > fail_write_at) return false;
        flash.insert(flash.end(), d.begin(), d.end());
        return true;
    }
    void abort() override { ++aborts; }
    bool finish() override { ++finishes; return finish_ok; }
    bool activate() override { active = activate_ok; return activate_ok; }
};

// Sends `data` in pieces of `step` bytes and stops after `limit`.
static InstallError send(const Bytes& data, FakeSink& sink, std::size_t limit = SIZE_MAX, std::size_t step = 1000) {
    std::size_t at = 0;
    ImageInfo info;
    return install(data.size(), [&](std::uint8_t* out, std::size_t cap) {
        const std::size_t n = std::min({cap, step, data.size() - at, limit - std::min(limit, at)});
        std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(at), n, out);
        at += n;
        return static_cast<int>(n);
    }, 0, "esp32-sx127x-40", sink, info);
}

static Bytes pages(std::size_t blocks) {
    Bytes b(kPagesHeadBytes + blocks * kPagesBlock);
    for (std::size_t i = kPagesHeadBytes; i < b.size(); ++i) b[i] = static_cast<std::uint8_t>(i * 7);
    std::fill(b.begin(), b.begin() + kPagesHeadBytes, 0);
    std::memcpy(b.data(), "CUFW", 4);
    b[4] = 1;
    for (int i = 0; i < 4; ++i) b[8 + i] = static_cast<std::uint8_t>((blocks * kPagesBlock) >> (8 * i));
    b[16] = 0xAB; b[17] = 0x12; b[18] = 0xCD; b[19] = 0x04; b[47] = 0x77;
    return b;
}

static InstallError send_pages(const Bytes& data, FakeSink& sink, PagesInfo& info, std::size_t limit = SIZE_MAX) {
    std::size_t at = 0;
    return install_pages(data.size(), [&](std::uint8_t* out, std::size_t cap) {
        const std::size_t n = std::min({cap, std::size_t{1436}, data.size() - at, limit - std::min(limit, at)});
        std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(at), n, out);
        at += n;
        return static_cast<int>(n);
    }, sink, info);
}

static void check_pages_update() {
    const Bytes good = pages(3);
    {
        FakeSink s;
        PagesInfo info;
        CHECK(send_pages(good, s, info) == InstallError::None);
        CHECK(s.active && s.flash == good && s.finishes == 1 && s.aborts == 0);
        CHECK(info.size == 3 * kPagesBlock && info.build == "ab12cd04" && info.sha256[31] == 0x77);
    }
    {   // refused before anything is written: other files, other format, wrong length
        FakeSink s;
        PagesInfo info;
        CHECK(send_pages(image(10000), s, info) == InstallError::NotPages);
        CHECK(send(good, s) == InstallError::NotFirmware);
        for (const std::size_t at : {0U, 4U, 9U}) {
            Bytes bad = good;
            bad[at] ^= 2;
            CHECK(send_pages(bad, s, info) == InstallError::NotPages);
        }
        Bytes cut = good;
        cut.resize(good.size() - kPagesBlock);
        CHECK(send_pages(cut, s, info) == InstallError::NotPages);
        CHECK(send_pages(pages(0), s, info) == InstallError::NotPages);
        CHECK(send_pages(Bytes(10, 'C'), s, info) == InstallError::NotPages);
        s.room = good.size() - 1;
        CHECK(send_pages(good, s, info) == InstallError::TooLarge);
        CHECK(s.begins == 0 && !s.active);
    }
    {   // the pages are replaced only after the whole file has arrived and matches
        FakeSink cut, damaged, busy;
        PagesInfo info;
        CHECK(send_pages(good, cut, info, good.size() - 1) == InstallError::Interrupted);
        CHECK(cut.aborts == 1 && cut.finishes == 0 && !cut.active);
        damaged.finish_ok = false;
        CHECK(send_pages(good, damaged, info) == InstallError::Corrupt && !damaged.active);
        busy.begin_error = InstallError::Busy;
        CHECK(send_pages(good, busy, info) == InstallError::Busy && busy.flash.empty() && !busy.active);
    }
    for (const InstallError e : {InstallError::Busy, InstallError::TooLarge, InstallError::NotPages,
                                 InstallError::Interrupted, InstallError::Flash, InstallError::Corrupt}) {
        CHECK(!describe_pages(e).empty());
    }
}

static int check_real_pages(const char* path) {
    std::ifstream f(path, std::ios::binary);
    const Bytes b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    PagesInfo info;
    CHECK(check_pages(b, b.size(), info) == InstallError::None);
    std::printf("%s: web pages %s, %zu bytes\n", path, info.build.c_str(), b.size());
    return 0;
}

static int check_real(const char* path, const char* target, int chip) {
    std::ifstream f(path, std::ios::binary);
    const Bytes b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    ImageInfo info;
    CHECK(check_image(b, static_cast<std::uint16_t>(chip), target, info) == InstallError::None);
    CHECK(check_image(b, static_cast<std::uint16_t>(chip), "other", info) == InstallError::WrongTarget);
    CHECK(b.size() <= 0x180000);
    std::printf("%s: %s %s build %s, %zu bytes\n", path, info.target.c_str(), info.version.c_str(),
                info.build.c_str(), b.size());
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2) return check_real_pages(argv[1]);
    if (argc == 4) return check_real(argv[1], argv[2], std::atoi(argv[3]));

    ImageInfo info;
    const Bytes good = image(10000);
    CHECK(check_image(good, 0, "esp32-sx127x-40", info) == InstallError::None);
    CHECK(info.version == "0.2.1" && info.target == "esp32-sx127x-40" && info.build == "ab12cd04");

    // same chip, other crystal; other chip; mark without a name
    CHECK(check_image(image(400, "esp32-sx127x-26"), 0, "esp32-sx127x-40", info) == InstallError::WrongTarget);
    CHECK(info.target == "esp32-sx127x-26");
    CHECK(check_image(image(400, "esp32-sx127x-40", 9), 0, "esp32-sx127x-40", info) == InstallError::WrongTarget);
    CHECK(check_image(image(400, ""), 0, "", info) == InstallError::WrongTarget);
    // not ours: every identifying field matters
    for (const std::size_t at : {0U, 32U, 80U, 288U}) {
        Bytes bad = good;
        bad[at] ^= 1;
        CHECK(check_image(bad, 0, "esp32-sx127x-40", info) == InstallError::NotFirmware);
    }
    CHECK(check_image(std::span(good).first(kImageHeadBytes - 1), 0, "esp32-sx127x-40", info) ==
          InstallError::NotFirmware);
    {   // unterminated text stays inside its field
        Bytes b = good;
        std::fill_n(b.begin() + 48, 32, 'v');
        CHECK(check_image(b, 0, "esp32-sx127x-40", info) == InstallError::None && info.version.size() == 32);
    }

    for (const std::size_t size : {kImageHeadBytes, std::size_t{4096}, std::size_t{4097}, std::size_t{10000}}) {
        for (const std::size_t step : {std::size_t{1}, std::size_t{1436}, std::size_t{9999}}) {
            FakeSink s;
            const Bytes b = image(size);
            CHECK(send(b, s, SIZE_MAX, step) == InstallError::None);
            CHECK(s.active && s.flash == b && s.begins == 1 && s.finishes == 1 && s.aborts == 0);
        }
    }
    {   // refused before anything is erased
        FakeSink s;
        CHECK(send(image(5000, "esp32-sx127x-26"), s) == InstallError::WrongTarget);
        CHECK(send(Bytes(5000, 0xFF), s) == InstallError::NotFirmware);
        CHECK(send(Bytes(10, 0xE9), s) == InstallError::NotFirmware);
        CHECK(send(good, s, 100) == InstallError::Interrupted);
        s.room = good.size() - 1;
        CHECK(send(good, s) == InstallError::TooLarge);
        CHECK(s.begins == 0 && s.aborts == 0 && !s.active);
        s.room = good.size();
        CHECK(send(good, s) == InstallError::None);
    }
    {   // the sender goes away in the middle, or one byte short
        for (const std::size_t limit : {std::size_t{4096}, std::size_t{5000}, good.size() - 1}) {
            FakeSink s;
            CHECK(send(good, s, limit) == InstallError::Interrupted);
            CHECK(s.aborts == 1 && s.finishes == 0 && !s.active);
        }
    }
    {
        FakeSink s;
        s.begin_error = InstallError::Busy;
        CHECK(send(good, s) == InstallError::Busy && s.flash.empty() && s.aborts == 0 && !s.active);
    }
    {
        FakeSink s;
        s.fail_write_at = 6000;
        CHECK(send(good, s) == InstallError::Flash && s.aborts == 1 && !s.active);
    }
    {   // esp_ota_end() has already released the write: no abort after it
        FakeSink s;
        s.finish_ok = false;
        CHECK(send(good, s) == InstallError::Corrupt && s.aborts == 0 && !s.active);
        FakeSink t;
        t.activate_ok = false;
        CHECK(send(good, t) == InstallError::Flash && !t.active);
    }
    check_pages_update();
    std::printf("CUFSonde local update: %d checks passed\n", checks);
    return 0;
}
