// SPDX-License-Identifier: GPL-3.0-or-later
// Local firmware update: the owner sends firmware.bin (the application image) to POST /api/firmware (docs/API.md) and
// it goes into the inactive app slot. Independent of the signed automatic update (cuf/ota.hpp)
// and built into every firmware. No ESP-IDF includes: the checks and the install sequence are
// host-tested (firmware/test/local_update_test.cpp); local_update_esp.cpp has the flash side.
// The web pages are updated the same way: webui.bin to POST /api/pages.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace cuf::ota {

// Every image starts with: image header (24 bytes), first segment header (8), the ESP-IDF
// application description (256), then our own target mark (64). The chip alone does not tell
// two targets apart: the 26 MHz and 40 MHz builds are both for the ESP32.
inline constexpr std::size_t kImageHeadBytes = 24 + 8 + 256 + 64;
inline constexpr std::uint32_t kTargetMagic = 0x54465543;  // "CUFT"

struct TargetMark {
    std::uint32_t magic;
    char target[32];  // NUL-terminated target profile name
    char reserved[28];
};
static_assert(sizeof(TargetMark) == 64);

struct ImageInfo {
    std::string version;
    std::string target;
    std::string build;  // first 8 hex digits of the ELF's SHA-256: tells two builds apart
};

enum class InstallError : std::uint8_t {
    None,
    Busy,         // the running firmware is itself still on trial
    TooLarge,     // does not fit the app slot
    NotFirmware,  // not a CUFSonde 0.2 application image
    WrongTarget,  // for another chip or target profile
    Interrupted,  // the sender stopped before the last byte
    Flash,        // writing or switching failed
    Corrupt,      // the finished image fails its own checksum
    NotPages,     // not a web page file
};
std::string_view describe(InstallError error);
std::string_view describe_pages(InstallError error);

// `head` holds at least kImageHeadBytes. Fills `info` when the image is a CUFSonde one.
InstallError check_image(std::span<const std::uint8_t> head, std::uint16_t chip_id, std::string_view target,
                         ImageInfo& info);

// Reads up to `cap` bytes of the image; <= 0 means the sender is gone.
using ImageReader = std::function<int(std::uint8_t* out, std::size_t cap)>;

class ImageSink {
public:
    virtual ~ImageSink() = default;
    virtual std::size_t capacity() = 0;
    virtual InstallError begin() = 0;
    virtual bool write(std::span<const std::uint8_t> data) = 0;
    virtual void abort() = 0;
    virtual bool finish() = 0;    // verifies the written image; also ends the write on failure
    virtual bool activate() = 0;  // the next start runs the written image
};

// Nothing is written before the head has been checked, and the boot choice changes only
// after the whole image has been written and verified.
InstallError install(std::size_t size, const ImageReader& read, std::uint16_t chip_id, std::string_view target,
                     ImageSink& sink, ImageInfo& info);

// ---- web pages ------------------------------------------------------------------------------

// webui.bin (scripts/fw-package.py): this head, then the LittleFS image without the empty
// blocks at its end. All numbers little-endian.
//   0 "CUFW", 4 format (1), 8 image size, 12 zero, 16 SHA-256 of the image, 48 zero
inline constexpr std::size_t kPagesHeadBytes = 64;
inline constexpr std::uint32_t kPagesMagic = 0x57465543;  // "CUFW"
inline constexpr std::uint32_t kPagesFormat = 1;
inline constexpr std::size_t kPagesBlock = 4096;

struct PagesInfo {
    std::size_t size = 0;  // of the filesystem image
    std::array<std::uint8_t, 32> sha256{};
    std::string build;  // first 8 hex digits of the SHA-256
};

InstallError check_pages(std::span<const std::uint8_t> head, std::size_t file_size, PagesInfo& info);

// The pages have one place in flash, so `sink` first collects the whole file elsewhere.
// finish() compares it with `info`, which is filled in before begin(); only then does
// activate() replace the pages. A lost connection or a damaged file leaves them as they were.
InstallError install_pages(std::size_t size, const ImageReader& read, ImageSink& sink, PagesInfo& info);

// ---- on the device (local_update_esp.cpp) ---------------------------------------------------

// Writes the image to the inactive slot of this device. The caller restarts afterwards.
// The automatic updater can check its cancellation flag and record the pending boot
// after flash verification, just before activation.
using BeforeActivate = std::function<bool()>;
InstallError install_image(std::size_t size, const ImageReader& read, ImageInfo& info,
                           const BeforeActivate& authorize = {});

// Collects webui.bin in the inactive app slot, checks it and copies it to the `storage`
// partition. Refused while the running image is on trial: the slot then holds the image to go
// back to. `mount(false)` is called before the pages are overwritten, `mount(true)` after.
InstallError install_pages_file(std::size_t size, const ImageReader& read, const std::function<void(bool)>& mount,
                                PagesInfo& info, const BeforeActivate& authorize = {});

std::string running_build();

// True on the first start of an updated image. Any restart before confirm_image() makes the
// bootloader go back to the previous image.
bool image_on_trial();
bool confirm_image();

}  // namespace cuf::ota
