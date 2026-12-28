// SPDX-License-Identifier: GPL-3.0-or-later
// Test only: runs the unmodified old RS41 decoder (rdz-reference/RS41.cpp, compiled on the
// host with stand-in headers) on raw radio bytes and returns everything it stored.
#pragma once

#include <cstdint>

struct OldRs41 {
    int result;  // old RxResult: 0 RX_OK, 1 RX_TIMEOUT, 2 RX_ERROR
    // SondeData, field by field
    char id[10];
    char ser[12];
    bool validID;
    float lat, lon, alt, vs, hs, dir;
    std::uint8_t sats;
    std::uint8_t validPos;
    std::uint32_t time;
    std::uint16_t msec;
    std::uint32_t frame, vframe;
    bool validTime;
    std::uint16_t launchKT, burstKT, countKT, crefKT;
    float temperature, tempRHSensor, relativeHumidity, pressure, batteryVoltage;
    std::uint64_t cufCalMask;
    std::uint16_t cufFw;
    float cufTxMHz;
    char cufBoard[11];
    std::int8_t cufCpuTemp, cufRadioTemp;
    std::uint8_t cufSubframeNr;
    std::uint8_t cufSubframe[16];
    // RS41::getSubtype(buf, 11, si)
    bool hasSubtype;
    char subtype[11];
    // the calibration block behind SondeInfo::extra
    bool hasCalibration;
    std::uint64_t calValid;
    std::uint8_t calRaw[51 * 16];
};

// Once: time zone UTC (rs41date() uses mktime()), RS41::setup(), sonde record cleared.
void old_rs41_init();
// The sonde record as after power-up: all data cleared, calibration block freed.
void old_rs41_forget();
// One RS41::receive(). payload: the 312 bytes the radio delivers after the sync word, or
// nullptr if the radio timed out.
OldRs41 old_rs41_receive(const std::uint8_t *payload);
