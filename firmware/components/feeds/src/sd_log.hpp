// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <mutex>

#include "ff.h"
#include "sdmmc_cmd.h"

#include "cuf/feeds.hpp"

namespace cuf {

// FAT is shared by the feeds and HTTP tasks. Hold the card lock only for filesystem I/O.
class SdLog {
public:
    void start(const SdPins &pins, bool logging);
    void poll(std::uint32_t nowMs);
    void frame(const std::string &folder, const std::string &name, std::string_view row, std::uint32_t nowMs);
    void own(std::string_view row);
    SdFeed state() const;
    void report(OutputStatus &out) const;
    SdRead list(std::string_view path, const SdEntrySink &send, bool &more, std::uint32_t nowMs);
    SdRead download(std::string_view path, const SdDataSink &send, std::uint32_t nowMs);

private:
    bool mount();
    bool ready(std::uint32_t nowMs);
    void fail(const char *what);
    void sync(std::uint32_t nowMs);
    void closeFile();
    void closeReader();
    SdRead startRead(std::uint32_t nowMs, std::string &root, std::uint32_t &generation);
    SdRead scanFolder(const std::string &path, std::uint32_t generation,
                      const std::function<bool(const FILINFO &)> &visit);
    SdRead visiblePath(std::string_view path, std::string &fatPath, std::uint32_t generation, FILINFO &info);

    mutable std::mutex mutex_;
    SdPins pins_;
    bool logging_ = false;
    SdFeed state_ = SdFeed::Off;
    sdmmc_card_t *card_ = nullptr;
    std::string drive_;
    std::uint32_t generation_ = 0;
    bool busReady_ = false;
    bool tried_ = false;
    std::uint32_t triedMs_ = 0;
    std::string path_;
    FIL file_{};
    bool dirty_ = false;
    std::uint32_t syncedMs_ = 0;
    std::uint32_t measuredMs_ = 0;
    std::optional<std::uint32_t> freeMb_;
    FIL *reader_ = nullptr;  // the single HTTP task owns its storage
};

}  // namespace cuf
