// SPDX-License-Identifier: GPL-3.0-or-later
// The boards people choose from by picture on the install page, and the package each one needs.
// Whether that package exists and can be installed is not decided here but by releases/index.json.
//
// Sources, checked 2026-12-27:
// - Crystals of the Heltec boards: V1 26 MHz, V2 40 MHz (Heltec "Hardware Update Log",
//   wiki.heltec.org, WiFi LoRa 32 V3). The rdz_ttgo_sonde wiki lists V2 as 26 MHz.
// - Heltec V2 display on GPIO 4 and 15, reset 16, GPIO 21 switches its power (Heltec pin map).
// - LoRa32 V1.6.1 and T-Beam pins (LilyGo-LoRa-Series pin maps); a LoRa32 V1.6.1 class board with an
//   ESP32-PICO-D4 reported a 40 MHz crystal to esptool.
export const BOARDS = [
  {id: 'tbeam', name: 'LilyGO T-Beam', variant: 'esp32-sx127x-40',
    marks: '10 cm long, with a GPS module and a holder for one 18650 battery on the back.',
    note: 'Versions 0.7 to 1.2 with SX1278. Select T-Beam 0.7 in Settings or USB setup if you have that version.'},
  {id: 'lora32-v21', name: 'LilyGO LoRa32 V2.1', variant: 'esp32-sx127x-40',
    marks: '6.6 cm long, black, marked T3_V1.6 or T3_V1.6.1. It has a display, a memory card slot and a brass antenna socket.'},
  {id: 'heltec-v2', name: 'Heltec WiFi LoRa 32 V2', variant: 'esp32-heltec-v2',
    marks: '5 cm long, white, micro USB, and V2 printed beside the antenna socket.'},
  {id: 'heltec-v1', name: 'Heltec WiFi LoRa 32 V1', variant: 'esp32-sx127x-26',
    marks: 'As V2 but without the V2 mark. The first TTGO LoRa32 V1 takes this one too.'},
  {id: 'heltec-v3', name: 'Heltec V3 and V4', variant: 'esp32s3-sx1262',
    marks: '5 cm long, white, USB-C, and V3 or V4 printed on the board.',
    blocked: 'Not supported yet: these have another processor (ESP32-S3) and radio (SX1262).'},
  {id: 't3-s3', name: 'LilyGO T3-S3, T-Beam Supreme', variant: 'esp32s3-sx1262',
    marks: 'Black, USB-C, and S3 printed on the board.',
    blocked: 'Not supported yet: these have another processor (ESP32-S3).'},
  {id: 'm5-core', name: 'M5Stack Core Gray', variant: 'esp32-sx127x-40', picture: false,
    marks: 'M5Stack Core Gray with a separate 433 MHz SX127x module.'},
  {id: 'm5-core2', name: 'M5Stack Core2', variant: 'esp32-sx127x-40', picture: false,
    marks: 'M5Stack Core2 with a separate 433 MHz SX127x module.'},
  {id: 'cyd', name: 'CYD E32R28T', variant: 'esp32-sx127x-40', picture: false,
    marks: 'E32R28T with a separate 433 MHz SX127x module.',
    note: 'Select CYD in Settings or USB setup after installing.'},
  {id: 'custom', name: 'Custom ESP32 board', variant: 'esp32-sx127x-40', picture: false,
    marks: 'ESP32 with a 40 MHz crystal and a 433 MHz SX127x radio.',
    note: 'Select Custom and enter the pins in Settings or USB setup.'},
];
