// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for rdz-reference/Radio.h, only for compiling the unmodified old DFM.cpp in
// firmware/test/run-dfm-tests.sh: a byte queue in place of the SX1278 FIFO. One byte is
// handed out per poll-and-delay round of the old receive loop, as on the real radio where
// a byte takes 3.2 ms; time passes (see delay() in dfm_test.cpp) only while the queue is
// empty, like cuf::FakeRadio with cuf::FakeClock. Not used by the firmware.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#define FIFO_EMPTY 0x01
#define FIFO_FULL 0x02
#define FIFO_OVERRUN 0x04
#define FIFO_PAYLOAD_READY 0x08

struct OldRadioShim {
    std::vector<uint8_t> fifo;
    std::size_t pos = 0;
    bool gate = true;
    long rssiCalls = 0;  // the old code reads the RSSI once per sync pattern found

    bool empty() const { return pos >= fifo.size(); }

    int ON() { return 0; }
    int setPacketConfig(int, int) { return 0; }
    void setPayloadLength(int) {}
    int setFrequency(float) { return 0; }
    void clearIRQFlags() {}
    void startRX() {}
    int getRSSI()
    {
        ++rssiCalls;
        return 0;
    }
    int getFEI() { return 0; }
    int getAFC() { return 0; }
    uint8_t fifoStatus() { return (gate && !empty()) ? 0 : FIFO_EMPTY; }
    uint8_t readFifoByte()
    {
        gate = false;
        return fifo[pos++];
    }
};
inline OldRadioShim radio;
