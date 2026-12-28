// SPDX-License-Identifier: GPL-3.0-or-later
// Checks and sequence of the local firmware update. Pure C++, see cuf/local_update.hpp.
#include "cuf/local_update.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>

namespace cuf::ota {

namespace {

constexpr std::size_t kChunk = 4096;  // one flash sector
static_assert(kChunk >= kImageHeadBytes);

constexpr std::uint8_t kImageMagic = 0xE9;
constexpr std::size_t kChipIdAt = 12;
constexpr std::size_t kDescAt = 24 + 8;
constexpr std::uint32_t kDescMagic = 0xABCD5432;
constexpr std::size_t kVersionAt = kDescAt + 16;
constexpr std::size_t kProjectAt = kDescAt + 48;
constexpr std::size_t kElfShaAt = kDescAt + 144;
constexpr std::size_t kMarkAt = kDescAt + 256;
constexpr std::string_view kProject = "cufsonde";

std::uint32_t u32(const std::uint8_t* p) {
    return p[0] | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
}

// A fixed field of 32 characters, printable ASCII up to the first NUL.
std::string text32(const std::uint8_t* p) {
    std::string out;
    for (std::size_t i = 0; i < 32 && p[i] != 0; ++i) {
        if (p[i] < 0x20 || p[i] > 0x7E) return {};
        out += static_cast<char>(p[i]);
    }
    return out;
}

std::string hex8(const std::uint8_t* p) {
    constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    for (std::size_t i = 0; i < 4; ++i) {
        out += kHex[p[i] >> 4];
        out += kHex[p[i] & 15];
    }
    return out;
}

using HeadCheck = std::function<InstallError(std::span<const std::uint8_t>)>;

// `check` sees the first chunk (all of a smaller file) before anything is written.
InstallError transfer(std::size_t size, const ImageReader& read, const HeadCheck& check, ImageSink& sink) {
    std::unique_ptr<std::uint8_t[]> chunk(new (std::nothrow) std::uint8_t[kChunk]);
    if (!chunk) return InstallError::Flash;

    bool begun = false;
    for (std::size_t done = 0; done < size;) {
        const std::size_t want = std::min(kChunk, size - done);
        for (std::size_t got = 0; got < want;) {
            const int n = read(chunk.get() + got, want - got);
            if (n <= 0 || static_cast<std::size_t>(n) > want - got) {
                if (begun) sink.abort();
                return InstallError::Interrupted;
            }
            got += static_cast<std::size_t>(n);
        }
        if (!begun) {
            if (const InstallError e = check({chunk.get(), want}); e != InstallError::None) {
                return e;
            }
            if (const InstallError e = sink.begin(); e != InstallError::None) return e;
            begun = true;
        }
        if (!sink.write({chunk.get(), want})) {
            sink.abort();
            return InstallError::Flash;
        }
        done += want;
    }
    chunk.reset();
    if (!sink.finish()) return InstallError::Corrupt;
    return sink.activate() ? InstallError::None : InstallError::Flash;
}

}  // namespace

std::string_view describe(InstallError error) {
    switch (error) {
        case InstallError::None: return "ok";
        case InstallError::Busy:
            return "the running firmware was just updated and is still being checked; try again in a minute";
        case InstallError::TooLarge:
            return "file is too large; send firmware.bin, not the complete installer image";
        case InstallError::NotFirmware: return "file is not a CUFSonde firmware image (firmware.bin)";
        case InstallError::WrongTarget: return "firmware is for another receiver type";
        case InstallError::Interrupted: return "the file was not received completely";
        case InstallError::Flash: return "writing to flash failed; the running firmware is unchanged";
        case InstallError::Corrupt: return "the file is damaged; the running firmware is unchanged";
        case InstallError::NotPages: break;
    }
    return "";
}

std::string_view describe_pages(InstallError error) {
    switch (error) {
        case InstallError::TooLarge: return "file is too large; send webui.bin";
        case InstallError::NotPages: return "file is not a CUFSonde web page file (webui.bin)";
        case InstallError::Flash: return "writing to flash failed; send the file again";
        case InstallError::Corrupt: return "the file is damaged; the web pages are unchanged";
        default: return describe(error);
    }
}

InstallError check_image(std::span<const std::uint8_t> head, std::uint16_t chip_id, std::string_view target,
                         ImageInfo& info) {
    if (head.size() < kImageHeadBytes || head[0] != kImageMagic || u32(&head[kDescAt]) != kDescMagic ||
        text32(&head[kProjectAt]) != kProject || u32(&head[kMarkAt]) != kTargetMagic) {
        return InstallError::NotFirmware;
    }
    info.version = text32(&head[kVersionAt]);
    info.target = text32(&head[kMarkAt + 4]);
    info.build = hex8(&head[kElfShaAt]);
    const auto chip = static_cast<std::uint16_t>(head[kChipIdAt] | head[kChipIdAt + 1] << 8);
    return chip == chip_id && !info.target.empty() && info.target == target ? InstallError::None
                                                                            : InstallError::WrongTarget;
}

InstallError install(std::size_t size, const ImageReader& read, std::uint16_t chip_id, std::string_view target,
                     ImageSink& sink, ImageInfo& info) {
    if (size > sink.capacity()) return InstallError::TooLarge;
    if (size < kImageHeadBytes) return InstallError::NotFirmware;
    return transfer(size, read, [&](std::span<const std::uint8_t> head) {
        return check_image(head, chip_id, target, info);
    }, sink);
}

InstallError check_pages(std::span<const std::uint8_t> head, std::size_t file_size, PagesInfo& info) {
    if (head.size() < kPagesHeadBytes || file_size <= kPagesHeadBytes || u32(&head[0]) != kPagesMagic ||
        u32(&head[4]) != kPagesFormat || u32(&head[8]) != file_size - kPagesHeadBytes ||
        (file_size - kPagesHeadBytes) % kPagesBlock != 0) {
        return InstallError::NotPages;
    }
    info.size = file_size - kPagesHeadBytes;
    std::copy_n(&head[16], info.sha256.size(), info.sha256.begin());
    info.build = hex8(info.sha256.data());
    return InstallError::None;
}

InstallError install_pages(std::size_t size, const ImageReader& read, ImageSink& sink, PagesInfo& info) {
    if (size > sink.capacity()) return InstallError::TooLarge;
    if (size <= kPagesHeadBytes) return InstallError::NotPages;
    return transfer(size, read, [&](std::span<const std::uint8_t> head) { return check_pages(head, size, info); },
                    sink);
}

}  // namespace cuf::ota
