/*
 * Functions for using SX127x in FSK mode (mainly receive)
 * Copyright (C) 2019 Hansi Reiser, dl9rdz
 *
 * Partially based on the SX1278 libraray for managing Semtech modules
 *  Copyright (C) 2015 Wireless Open Source
 *  http://wirelessopensource.com
 *
 *  SPDX-License-Identifier:	LGPL-2.1-or-later
 *
 * Ported for CUFSonde 0.2 from rdz_ttgo_sonde RX_FSK/src/SX1278FSK.h: the FSK-mode register
 * addresses and mode values the driver uses, as constants in a namespace; bit names added.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace cuf::sx127x {

// Crystal of the radio module (not the ESP32 crystal) and the synthesizer step it gives.
inline constexpr std::uint32_t kCrystalHz = 32000000;
inline constexpr double kFstepHz = kCrystalHz * 1.0 / (1 << 19);  // 61.03515625 Hz

// FSK-mode registers
inline constexpr std::uint8_t kRegFifo = 0x00;
inline constexpr std::uint8_t kRegOpMode = 0x01;
inline constexpr std::uint8_t kRegBitrateMsb = 0x02;
inline constexpr std::uint8_t kRegBitrateLsb = 0x03;
inline constexpr std::uint8_t kRegFrfMsb = 0x06;
inline constexpr std::uint8_t kRegFrfMid = 0x07;
inline constexpr std::uint8_t kRegFrfLsb = 0x08;
inline constexpr std::uint8_t kRegLna = 0x0C;
inline constexpr std::uint8_t kRegRxConfig = 0x0D;
inline constexpr std::uint8_t kRegRssiConfig = 0x0E;
inline constexpr std::uint8_t kRegRssiValue = 0x11;
inline constexpr std::uint8_t kRegRxBw = 0x12;
inline constexpr std::uint8_t kRegAfcBw = 0x13;
inline constexpr std::uint8_t kRegAfcMsb = 0x1B;
inline constexpr std::uint8_t kRegAfcLsb = 0x1C;
inline constexpr std::uint8_t kRegFeiMsb = 0x1D;
inline constexpr std::uint8_t kRegFeiLsb = 0x1E;
inline constexpr std::uint8_t kRegPreambleDetect = 0x1F;
inline constexpr std::uint8_t kRegSyncConfig = 0x27;
inline constexpr std::uint8_t kRegSyncValue1 = 0x28;
inline constexpr std::uint8_t kRegPacketConfig1 = 0x30;
inline constexpr std::uint8_t kRegPacketConfig2 = 0x31;
inline constexpr std::uint8_t kRegPayloadLength = 0x32;
inline constexpr std::uint8_t kRegFifoThresh = 0x35;
inline constexpr std::uint8_t kRegIrqFlags1 = 0x3E;
inline constexpr std::uint8_t kRegIrqFlags2 = 0x3F;
inline constexpr std::uint8_t kRegVersion = 0x42;
inline constexpr std::uint8_t kRegPllHop = 0x44;
inline constexpr std::uint8_t kRegBitRateFrac = 0x5D;

// RegOpMode values (FSK, as rdz wrote them: LongRangeMode 0, LowFrequencyModeOn 0)
inline constexpr std::uint8_t kModeSleep = 0x00;
inline constexpr std::uint8_t kModeStandby = 0x01;
inline constexpr std::uint8_t kModeFsRx = 0x04;  // frequency synthesis for RX
inline constexpr std::uint8_t kModeRx = 0x05;

// RegPllHop: bit 7 is FastHopOn, bits 6-0 are reserved and must keep their default value 0x2D
inline constexpr std::uint8_t kPllHopOff = 0x2D;
inline constexpr std::uint8_t kPllHopOn = 0x80 | 0x2D;

// RegRxConfig
inline constexpr std::uint8_t kRxConfigAfcAuto = 0x10;
inline constexpr std::uint8_t kRxConfigAgcAuto = 0x08;
inline constexpr std::uint8_t kRxConfigTriggerPreamble = 0x06;

// RegSyncConfig
inline constexpr std::uint8_t kSyncAutoRestartNoPllWait = 0x40;
inline constexpr std::uint8_t kSyncPreamblePolarity55 = 0x20;
inline constexpr std::uint8_t kSyncOn = 0x10;

// RegPreambleDetect
inline constexpr std::uint8_t kPreambleDetectorOn = 0x80;
inline constexpr std::uint8_t kPreambleDetectorOffValue = 0x1F;  // what rdz wrote for "off"

// RegPacketConfig1/2: fixed length, no DC-free coding, no CRC, no address filter; packet mode
inline constexpr std::uint8_t kPacketConfig1 = 0x08;
inline constexpr std::uint8_t kPacketConfig2 = 0x40;

// RegFifoThresh: the chip's reset value (TxStartCondition 1, FifoThreshold 15). With it,
// FifoLevel is set while the FIFO holds at least 16 bytes.
inline constexpr std::uint8_t kFifoThreshValue = 0x8F;
inline constexpr std::size_t kFifoLevelBytes = 16;
inline constexpr std::size_t kFifoSize = 64;

// RegIrqFlags1
inline constexpr std::uint8_t kIrq1ModeReady = 0x80;
inline constexpr std::uint8_t kIrq1PreambleDetect = 0x02;

// RegIrqFlags2
inline constexpr std::uint8_t kIrq2FifoFull = 0x80;
inline constexpr std::uint8_t kIrq2FifoEmpty = 0x40;
inline constexpr std::uint8_t kIrq2FifoLevel = 0x20;
inline constexpr std::uint8_t kIrq2FifoOverrun = 0x10;
inline constexpr std::uint8_t kIrq2PayloadReady = 0x04;

// RegLna: gain G1 (maximum), no boost
inline constexpr std::uint8_t kLnaMaxGain = 0x20;

// RegVersion of SX1276/77/78/79
inline constexpr std::uint8_t kChipVersion = 0x12;

}  // namespace cuf::sx127x
