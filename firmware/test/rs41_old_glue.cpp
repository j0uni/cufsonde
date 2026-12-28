// SPDX-License-Identifier: GPL-3.0-or-later
// Test only, compiled like the old code (see run-rs41-tests.sh): the pieces the unmodified
// rdz-reference/RS41.cpp needs around it (global sonde record, a radio that hands out the
// bytes of the test, DecoderBase::setup) and a plain interface for rs41_test.cpp.
#include "RS41.h"
#include "Radio.h"

#include <cstdlib>
#include <cstring>

#include "rs41_old_glue.hpp"

Sonde sonde;

#include "old_sonde_clear.inc"  // Sonde::clearAllData(), verbatim from Sonde.cpp

int DecoderBase::setup(decoderSetupCfg &, uint16_t, uint16_t) { return 0; }

namespace {

class TestRadio : public Radio {
public:
    const uint8_t *next = nullptr;
    int payloadLength = 0;

    uint8_t ON(bool) override { return 0; }
    void OFF() override {}
    uint8_t setFSK() override { return 0; }
    uint8_t setBitrate(float) override { return 0; }
    float getBitrate() override { return 4800; }
    uint8_t setRxBandwidth(float) override { return 0; }
    float getRxBandwidth() override { return 6300; }
    uint8_t setAFCBandwidth(float) override { return 0; }
    float getAFCBandwidth() override { return 12500; }
    uint8_t setFrequency(float) override { return 0; }
    float getFrequency() override { return 0; }
    uint8_t setLNAGain(int) override { return 0; }
    int getLNAGain() override { return 0; }
    uint8_t setRxConf(uint8_t) override { return 0; }
    uint8_t setSyncConf(uint8_t, int, const uint8_t *) override { return 0; }
    uint8_t setPreambleDetect(uint8_t) override { return 0; }
    uint8_t setPacketConfig(uint8_t, uint8_t) override { return 0; }
    uint8_t setPayloadLength(int len) override {
        payloadLength = len;
        return 0;
    }
    void clearIRQFlags() override {}
    int16_t getRSSI() override { return 0; }
    int32_t getFEI() override { return 0; }
    int32_t getAFC() override { return 0; }
    uint16_t getRawAFC() override { return 0; }
    void setRawAFC(uint16_t) override {}
    uint8_t receivePacketTimeout(uint32_t, uint8_t *data) override {
        if (next == nullptr) return 1;
        memcpy(data, next, static_cast<size_t>(payloadLength));
        return 0;
    }
    void startRX() override {}
    uint8_t fifoStatus() override { return 0; }
    uint8_t readFifoByte() override { return 0; }
    bool preambleDetected() override { return false; }
    void scanBegin(float, uint8_t) override {}
    void scanSetFrequency(float) override {}
    int scanRSSI() override { return 0; }
    void scanEnd() override {}
};

TestRadio testRadio;

struct OldCalibration {  // start of `struct subframeBuffer` of RS41.cpp
    uint64_t valid;
    uint8_t rawData[51 * 16];
};

}  // namespace

Radio &radio = testRadio;

void old_rs41_forget()
{
    free(sonde.si()->extra);
    sonde.si()->extra = nullptr;
    sonde.clearAllData(sonde.si());
}

void old_rs41_init()
{
    setenv("TZ", "UTC", 1);
    tzset();
    sonde.si()->type = STYPE_RS41;
    old_rs41_forget();
    rs41.setup(403.0f);
}

OldRs41 old_rs41_receive(const uint8_t *payload)
{
    testRadio.next = payload;
    OldRs41 o{};
    o.result = rs41.receive();
    const SondeInfo *si = sonde.si();
    const SondeData &d = si->d;
    memcpy(o.id, d.id, sizeof o.id);
    memcpy(o.ser, d.ser, sizeof o.ser);
    o.validID = d.validID;
    o.lat = d.lat;
    o.lon = d.lon;
    o.alt = d.alt;
    o.vs = d.vs;
    o.hs = d.hs;
    o.dir = d.dir;
    o.sats = d.sats;
    o.validPos = d.validPos;
    o.time = d.time;
    o.msec = d.msec;
    o.frame = d.frame;
    o.vframe = d.vframe;
    o.validTime = d.validTime;
    o.launchKT = d.launchKT;
    o.burstKT = d.burstKT;
    o.countKT = d.countKT;
    o.crefKT = d.crefKT;
    o.temperature = d.temperature;
    o.tempRHSensor = d.tempRHSensor;
    o.relativeHumidity = d.relativeHumidity;
    o.pressure = d.pressure;
    o.batteryVoltage = d.batteryVoltage;
    o.cufCalMask = d.cufCalMask;
    o.cufFw = d.cufFw;
    o.cufTxMHz = d.cufTxMHz;
    memcpy(o.cufBoard, d.cufBoard, sizeof o.cufBoard);
    o.cufCpuTemp = d.cufCpuTemp;
    o.cufRadioTemp = d.cufRadioTemp;
    o.cufSubframeNr = d.cufSubframeNr;
    memcpy(o.cufSubframe, d.cufSubframe, sizeof o.cufSubframe);
    o.hasSubtype = RS41::getSubtype(o.subtype, 11, sonde.si()) == 0;
    if (!o.hasSubtype) memset(o.subtype, 0, sizeof o.subtype);
    if (si->extra != nullptr) {
        const OldCalibration *c = static_cast<const OldCalibration *>(si->extra);
        o.hasCalibration = true;
        o.calValid = c->valid;
        memcpy(o.calRaw, c->rawData, sizeof o.calRaw);
    }
    return o;
}
