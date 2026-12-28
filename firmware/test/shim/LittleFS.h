// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for <LittleFS.h>: files are strings registered by the test. The read
// functions behave like the Arduino File of the ESP32 core at the points the old RINEX
// reader depends on (short reads at the end, -1 from read(), terminator consumed by
// readStringUntil()).
#pragma once

#include <Arduino.h>

#include <map>

class File {
public:
    File() = default;
    explicit File(const std::string *d) : d_(d) {}
    explicit operator bool() const { return d_ != nullptr; }
    int available() const { return d_ ? static_cast<int>(d_->size() - pos_) : 0; }
    size_t read(uint8_t *buf, size_t n)
    {
        size_t have = static_cast<size_t>(available());
        if (n > have) n = have;
        if (n) memcpy(buf, d_->data() + pos_, n);
        pos_ += n;
        return n;
    }
    int read()
    {
        if (available() <= 0) return -1;
        return static_cast<unsigned char>((*d_)[pos_++]);
    }
    String readStringUntil(char terminator)
    {
        std::string out;
        for (;;) {
            int c = read();
            if (c < 0 || c == terminator) break;
            out.push_back(static_cast<char>(c));
        }
        return String(out);
    }
    void close() {}

private:
    const std::string *d_ = nullptr;
    size_t pos_ = 0;
};

struct LittleFSShim {
    std::map<std::string, std::string> files;
    File open(const char *path, const char * = "r")
    {
        auto it = files.find(path);
        return it == files.end() ? File() : File(&it->second);
    }
};
inline LittleFSShim LittleFS;
