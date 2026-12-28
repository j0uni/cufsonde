# Credits

CUFSonde 0.2 (`firmware/`) is a new firmware structure that reuses proven code from other
projects. This file is the list of what was taken from where. Every ported source file also keeps its original author lines and has an SPDX
identifier in its first comment.

## rdz_ttgo_sonde

<https://github.com/dl9rdz/rdz_ttgo_sonde> — Hansi Reiser (DL9RDZ) and contributors,
GPL-2.0-or-later except as noted in `Licenses/Exceptions`. CUFSonde started as a fork of its
`dev2` branch at commit `cba9d3fe57730e6fedd43a5ab43e7629dd3bba18`; paths
that start with `RX_FSK/`, here and in code comments, mean that repository at that commit. The 19 files that the decoder
tests need, and two APRS files of a later version, are in `firmware/test/rdz-reference/`. "The CUFSonde fork" means early CUFSonde builds that changed
rdz_ttgo_sonde itself; they were not published. CUFSonde is not an rdz_ttgo_sonde release.

Ported into `firmware/`:

| File in `firmware/` | Source in `RX_FSK/src/` | Original authors | Licence |
|---|---|---|---|
| `components/core/src/telemetry.cpp` | `json.cpp` (`sonde2json`, `getType`, string escaping), `conn-mqtt.cpp` (`publishPacket`, `publishUptime` payload formats) | DL9RDZ and rdz_ttgo_sonde contributors; `rs41*` keys by CUFSonde | GPL-2.0-or-later |
| `components/aprs/src/aprs_packet.cpp` | `aprs.cpp` from `dev20261226` (`aprs_senddata` object packet and DAO precision), also compiled for tests from `test/rdz-reference/` | Hansi Reiser (DL9RDZ), in part based on dxlAPRS by Christian Rabler (OE5DXL) | GPL-2.0-or-later |
| `components/receiver/src/spectrum.cpp` | `Scanner.cpp` (`Scanner::scan`: stepped sweep, three passes keeping the strongest level, per-bin averaging, peak smoothing) — rewritten on the `Radio` scan API, not copied | DL9RDZ and rdz_ttgo_sonde contributors | new code GPL-3.0-or-later; source GPL-2.0-or-later |
| `components/radio/src/sx127x_core.cpp`, `components/radio/include/cuf/sx127x_core.hpp`, `components/radio/include/cuf/sx127x_regs.hpp` | `SX1278FSK.cpp`, `SX1278FSK.h` (register sequences and formulas; the wait of `Scanner.cpp`, the AFC write-back of `M10M20.cpp`) | DL9RDZ; based on the SX1278 library by Wireless Open Source / pdelmo | LGPL-2.1-or-later |
| `components/radio/src/sx127x.cpp` | `SX1278FSK.cpp` (`setup`, `transferRegister`) | DL9RDZ; based on the SX1278 library by Wireless Open Source / pdelmo | LGPL-2.1-or-later |
| `test/sx127x_test.cpp` (namespace `rdz`: the old register sequences, as the reference the driver is tested against) | `SX1278FSK.cpp`, `DecoderBase.cpp`, `setup()` of `RS41.cpp`, `RS92.cpp`, `DFM.cpp`, `M10M20.cpp`, `MP3H.cpp` | DL9RDZ; based on the SX1278 library by Wireless Open Source / pdelmo | LGPL-2.1-or-later |

The radio and decoder interfaces (`components/radio/include/cuf/radio.hpp`,
`components/decoders/include/cuf/decoder.hpp`, `rx_session.*`) are new code; what they must be
able to express was worked out from rdz's `Radio.h`, `SX1278FSK.cpp`, `DecoderBase.cpp`,
`Scanner.cpp` and the `setup()`/`receive()` functions of its decoders.

The receiver controller (`components/receiver/`: `receiver.*`, `receiver_task.*`) is new code;
its behaviour (channel round, what happens after each receive window, key/command meanings,
spectrum dwell) was taken from rdz's `Sonde.cpp` (`receive()`, `nextRxSonde()`) and the RX task
and `loopSpectrum()` of `RX_FSK.ino`, and from the fork's own scan-lock integration there.

### Ported: decoders (`firmware/components/decoders/`)

Paths are below `firmware/components/decoders/`. The tests of each decoder
(`firmware/test/<type>_test.cpp`, `run-<type>-tests.sh` and their stand-in headers) are new
code under GPL-3.0-or-later; they compile the old sources in `firmware/test/rdz-reference/` at test time.

| New file | Ported from `RX_FSK/src/` | Original authors / basis | Licence |
|---|---|---|---|
| `include/cuf/decoders/rs41.hpp`, `src/rs41/rs41.cpp` | `RS41.cpp`, `RS41.h` (`decode41`, `ProcessSubframe`, `GetRAP`, `GetRATemp`, `GetRAHumidity`, `getSubtype`, frame reception of `receive`) | DL9RDZ (Hansi Reiser, 2019); frame and position handling from the dxlAPRS toolchain (Christian Rabler OE5DXL); sub-frame layout and temperature/humidity maths "taken from" einergehtnochrein/ra-firmware (BSD-3-Clause, `Licenses/LICENSE-ra-firmware.txt`); row numbering after bazjo/RS41_Decoding | GPL-2.0-or-later |
| `include/cuf/decoders/dfm.hpp`, `src/dfm/dfm.cpp` | `DFM.h`, `DFM.cpp` | DL9RDZ and rdz_ttgo_sonde contributors; serial search after `finddnmae()` in `sondeudp.c` of dxlAPRS (OE5DXL); temperature formula from the rs1729/RS DFM decoder (Zilog80) as used in radiosonde_auto_rx | GPL-2.0-or-later |
| `include/cuf/decoders/m10m20.hpp`, `src/m10m20/m10m20.cpp` | `M10M20.h`, `M10M20.cpp` (frame handling, `decodeframeM10/M20`, two-step radio set-up) | DL9RDZ and rdz_ttgo_sonde contributors; frame repair and variable-byte tables after sondeudp of dxlAPRS (OE5DXL); checksum and M10 sensor formulas from rs1729/RS (Zilog80) | GPL-2.0-or-later |
| `include/cuf/decoders/mp3h.hpp`, `src/mp3h/mp3h.cpp` | `MP3H.h`, `MP3H.cpp` | DL9RDZ (2021); frame offsets from rs1729/RS `demod/mod/mp3h1mod.c` (Zilog80) | GPL-2.0-or-later |
| `include/cuf/decoders/rs92.hpp`, `src/rs92/rs92.cpp` | `RS92.h`, `RS92.cpp` | DL9RDZ (2019); uses the rs1729/RS-derived solver `cuf/gps/rs92gps` (GPL-3.0) and the dxlAPRS Reed-Solomon code | GPL-2.0-or-later |

### Ported: decoder support (`firmware/components/decoders/`, `cuf/dsp/` and `cuf/gps/`)

Interface-independent parts only (no radio, no decoder `receive()` logic). Paths are below
`firmware/components/decoders/`; each `.hpp` is in `include/cuf/`, each `.cpp` in `src/`.

| New file | Ported from `RX_FSK/src/` | Original authors / basis | Licence |
|---|---|---|---|
| `dsp/reed_solomon.hpp`, `dsp/reed_solomon.cpp` | `rsc_decode.cpp` (`init_rs_char`, `decode_rs_char`) | Reed-Solomon decoder by Phil Karn KA9Q (2003), cleaned up by Hannes Schmelzer OE5HPM (2016) | LGPL-2.1-or-later (the original says "LGPL" without a version) |
| `dsp/vaisala.hpp`, `dsp/vaisala.cpp` | `rsc.cpp`, `rsc.h` (`initrsc`, `decodersc`), `RS41.cpp` (`reedsolomon41`, scrambling mask, block walk of `decode41`), `RS92.cpp` (Reed-Solomon call of `stobyte92`) | dxlAPRS toolchain, Christian Rabler OE5DXL; DL9RDZ | GPL-2.0-or-later |
| `dsp/crc.hpp` | `RS41.cpp` (`crc16`, `crcrs`), `RS92.cpp` (`crc16`), `M10M20.cpp` (`update_checkM10`, `checkM10`, `crc_M10M20`, M20 block and frame length rules), `MP3H.cpp` (frame CRC check) | DL9RDZ; dxlAPRS (OE5DXL); rs1729/RS (Zilog80) | GPL-2.0-or-later |
| `dsp/dfm.hpp`, `dsp/dfm.cpp` | `DFM.cpp` (`deinterleave`, `check`, `hamming`, block layout of `processDFMdata`) | DL9RDZ, following the DFM decoder of rs1729/RS (Zilog80) | GPL-2.0-or-later |
| `dsp/line_code.hpp` | Manchester and sync word loops of `RS92.cpp`, `DFM.cpp`, `M10M20.cpp`, `MP3H.cpp` | DL9RDZ | GPL-2.0-or-later |
| `dsp/bits.hpp` | bit and field helpers of `RS41.cpp`, `DFM.cpp`, `M10M20.cpp`, `MP3H.cpp` (`bits2val`, `getint16`, `getcard16`, `getint32`, ...) | DL9RDZ; dxlAPRS (OE5DXL) | GPL-2.0-or-later |
| `dsp/geodesy.hpp`, `dsp/geodesy.cpp` | `RS41.cpp` and `MP3H.cpp` (`atang2`, `wgs84r`, velocity to climb/speed/course) | dxlAPRS toolchain, OE5DXL; DL9RDZ | GPL-2.0-or-later |
| `dsp/timeconv.hpp` | time conversions of `RS41.cpp`, `RS92.cpp`, `DFM.cpp`, `M10M20.cpp`, `MP3H.cpp` | DL9RDZ | GPL-2.0-or-later |
| `gps/nav_gps_vel.hpp`, `gps/nav_gps_vel.cpp` | `nav_gps_vel.cpp`, `nav_gps_vel.h` | rs1729/RS `nav_gps_vel.c` (Zilog80) | GPL-3.0 |
| `gps/rinex.hpp`, `gps/rinex.cpp` | `nav_gps_vel.cpp` (`read_RNXpephs`, `readDbl`) | rs1729/RS (Zilog80); DL9RDZ | GPL-3.0 |
| `gps/rs92gps.hpp`, `gps/rs92gps.cpp` | `rs92gps.cpp`, `rs92gps.h` | rs1729/RS `rs92gps.c` (Zilog80); DL9RDZ | GPL-3.0 |
| `gps/eph_source.hpp` | `geteph.cpp` (path pattern, time stamp, gzip header length; the FTP download itself is not ported) | DL9RDZ | GPL-2.0-or-later |

The host tests in `firmware/test/` compile the files in `firmware/test/rdz-reference/` (or excerpts
cut from them at test time) next to the new code. Five of those files have CUFSonde changes; its README lists them.

## Licence of the whole

CUFSonde 0.2 is licensed GPL-3.0-or-later. Most new files carry
`SPDX-License-Identifier: GPL-3.0-or-later`. Reasons: the RS92 GPS code from rs1729/RS is
GPL-3.0, rdz_ttgo_sonde's GPL-2.0-or-later code may be combined under GPL-3, and ESP-IDF's
Apache-2.0 licence is compatible with GPL-3 but not with GPL-2. Ported files keep their
original identifiers; LGPL parts stay LGPL. Full licence texts are in `Licenses/`
(`gpl-3.0.txt`). The files in `firmware/test/rdz-reference/` keep the upstream terms
described in `Licenses/README` and `Licenses/Exceptions`.

## Other

- ESP-IDF, Espressif Systems, Apache-2.0 — framework the firmware is built on.
- Leaflet and Leaflet.SlideTo — bundled in the on-device web UI, see "Settings" below.
- ESP Web Tools 10.5.2, Apache-2.0 — USB installer, see `flasher/vendor/esp-web-tools/ORIGIN.txt`. Its files contain
  other libraries; their licences are in `Licenses/LICENSES-esp-web-tools-bundled.txt`.
- The board pictures in `flasher/boards/` were drawn for CUFSonde after the makers' photos and pin maps.

## Display and buttons (`firmware/components/ui`, `board/include/cuf/board_ui.hpp`)

| File in `firmware/` | Taken from | Original authors | Licence |
|---|---|---|---|
| `components/ui/src/font5x7.hpp` | `src/font/glcdfont.h` of "GFX Library for Arduino" 1.7.0 (the built-in font of the old TFT display), printable ASCII only | Adafruit Industries | BSD, `Licenses/LICENSE-Arduino_GFX.txt` |
| `components/board/include/cuf/board_ui.hpp` | Display and button pins from `RX_FSK/src/Startup.cpp`, `Sonde.cpp`, `DisplayTFT.cpp`; TFT orientation bytes from Arduino_GFX 1.7.0 `setRotation(1)` | DL9RDZ and contributors; Arduino_GFX (moononournation) | New file, GPL-3.0-or-later; facts only |
| `components/ui/include/cuf/ui/buttons.hpp` | Press timing thresholds (100/500/1500/4000 ms) from `RX_FSK/src/Keyboard.cpp` | DL9RDZ and contributors | New file, GPL-3.0-or-later; thresholds only |

The screen layouts, canvas, display backends and UI task are new code on ESP-IDF's `esp_lcd`.

## Settings, Wi-Fi, MQTT, USB setup

New code under GPL-3.0-or-later that follows the behaviour of these files of the old tree
(no upstream author lines or SPDX lines exist in the first two; the others are the fork's own):

| File in `firmware/components/` | Follows `RX_FSK/src/` | Original authors | What was taken |
|---|---|---|---|
| `net/src/mqtt.cpp` | `conn-mqtt.cpp`, `conn-mqtt.h` | rdz_ttgo_sonde contributors (DL9RDZ and others); control channel by the CUFSonde fork | Topics, QoS, retain flags, last will, client id form, control envelope check and constant-time HMAC compare. Rewritten for `esp-mqtt` |
| `net/src/wifi_fsm.cpp`, `net/src/wifi.cpp` | `netmgr.cpp` | rdz_ttgo_sonde contributors; broker failover by the CUFSonde fork | Join strongest saved network, AP fallback, rescan while the AP is idle, access point parameters. New state machine |
| `net/src/provision_core.cpp`, `net/src/provision.cpp` | The fork's own USB set-up code | CUFSonde fork | CUF1 replies, NVS staging, apply on boot, which saved networks are kept |
| `config/src/settings.cpp` | The fork's own USB set-up code; `RX_FSK/data/config.txt`, `Sonde.cpp` | CUFSonde fork; rdz_ttgo_sonde | Field rules; setting names and default bandwidths |

`net/src/policy_adapter.hpp` uses the policy headers in `components/core` (the modernised
copies of the fork's own Wi-Fi, control and USB set-up rules).

- CUFSonde 0.2 web UI (`web/`, built into `firmware/www/`): Leaflet 1.9.4, Volodymyr Agafonkin and
  contributors, BSD-2-Clause, from npm; Leaflet.Marker.SlideTo, Iván Sánchez Ortega, Beer-ware,
  copied from the rdz_ttgo_sonde data directory into `web/src/vendor/` with one import line added.
  Both licence texts are shipped in the build as `licenses.txt`.

## Signed automatic update (`firmware/components/ota`)

New code under GPL-3.0-or-later that reworks the CUFSonde fork's own files of the old tree
(no rdz_ttgo_sonde code; the old tree has no signed update of its own):

| File in the new tree | Follows | Original authors | What was taken |
|---|---|---|---|
| `firmware/components/ota/src/ota_policy.cpp`, `ota_update.cpp`, `ota_esp.cpp`, `ota_verify.cpp` | Earlier CUFSonde builds | CUFSonde fork | Check timing, order of manifest / signature / download / digest / boot switch, confirmation after 60 s, the ESP-IDF and mbedTLS calls used. New state machine, port interface and Kconfig provisioning |
| `scripts/fw-sign.py`, `scripts/fw-check-ota-build.sh` | Earlier CUFSonde scripts | CUFSonde fork | Manifest and signature format (unchanged), the throw-away fixture idea |

The host test of the verifier links mbedTLS (Apache-2.0 OR GPL-2.0-or-later), from ESP-IDF's
copy or an installed library; nothing of it is in this repository.

## Application assembly (`firmware/main`)

- `main/board_detect.cpp` follows the board probing in `RX_FSK/src/Startup.cpp` and
  `RX_FSK/src/pmu.cpp` (rdz_ttgo_sonde contributors): the I2C addresses that are probed
  (PMU 0x34, OLED 0x3C, M5 markers 0x51 and 0x10), the AXP192/AXP2101 chip id values and which
  PMU rail feeds the radio on a T-Beam 1.x. New code on the ESP-IDF I2C master driver; unlike the
  original it only switches the radio rail on when it is off and writes nothing else to the PMU.
- LittleFS: `joltwallet/littlefs` 1.20.x from the ESP Component Registry (Brian Pugh, MIT), which
  wraps littlefs (The littlefs authors and Arm Limited, BSD-3-Clause); both texts are in
  `Licenses/LICENSE-littlefs.txt`. Fetched at build time into
  `firmware/managed_components/` (not committed); versions pinned in
  `firmware/dependencies.lock.<chip>`.
- mDNS: `espressif/mdns` 1.16.x from the ESP Component Registry (Espressif Systems, Apache-2.0),
  fetched the same way.

## SondeHub import (`firmware/components/net`, nearby sondes)

New code under GPL-3.0-or-later that follows rdz_ttgo_sonde's SondeHub frequency import:

| File in the new tree | Follows | Original authors | What was taken |
|---|---|---|---|
| `firmware/components/net/src/nearby_core.cpp`, `include/cuf/net_nearby.hpp` | `RX_FSK/src/ShFreqImport.cpp`, `ShFreqImport.h` | Hansi Reiser DL9RDZ and rdz_ttgo_sonde contributors (GPL-2.0-or-later) | The query (`/sondes?lat=&lon=&distance=&last=`), reading the answer character by character as `"serial": {key: value}`, the fields used, `tx_frequency` before `frequency`, the mapping of SondeHub types to decoders. New parser (JSON strings, escapes and nesting are followed), no global state |
| `firmware/components/net/src/nearby_import.cpp` | `RX_FSK/src/conn-sondehub.cpp` (import parts), `ShFreqImport::shImportSendRequest()` | as above | When the import runs (after the uplink is up, then every interval) and the request headers. New task on `esp_http_client` over TLS; the position is rounded to 0.01 degrees before it is sent |

The type strings were checked on 2026-12-27 against radiosonde_auto_rx
(`auto_rx/autorx/sondehub.py`, Mark Jessop and contributors, GPL-3.0) and the SondeHub API
description (`swagger.yaml` of projecthorus/sondehub-infra); no code of either is included.
`firmware/test/sondehub_sample.hpp` is a trimmed answer of the SondeHub API (telemetry data
CC BY-SA 2.0, SondeHub contributors) with the uploader details replaced.

## GPS, outputs, orbit data and landing prediction

New code under GPL-3.0-or-later. What it follows:

| Component in `firmware/components/` | Follows | Authors | What was taken |
|---|---|---|---|
| `gnss` | `RX_FSK/src/posinfo.cpp`, `Startup.cpp`, `pmu.cpp`, `conn-mqtt.cpp` | rdz_ttgo_sonde contributors (GPL-2.0-or-later) | Pins, baud rate, the power rail of the T-Beam, keys of the `gps` topic |
| `feeds`, `core/src/feed_text.cpp` | `RX_FSK/src/conn-chasemapper.cpp`, `conn-sdcard.cpp`, `json.cpp` and the app server of `RX_FSK.ino` | rdz_ttgo_sonde contributors (GPL-2.0-or-later) | Port, service name and line format the rdzSonde app expects; keys of the Chasemapper packet |
| `orbits` | `RX_FSK/src/geteph.cpp`; RFC 1951 and 1952 | DL9RDZ | When the data is needed. New download and unpacking code |
| `prediction` | [Tawhiri](https://github.com/cuspaceflight/tawhiri) API documentation (Cambridge University Spaceflight), [Open-Meteo](https://open-meteo.com/en/docs) API documentation | as named | Names of parameters and answers. No code |

Data the receiver may load, none of it included here:

- GPS broadcast orbits: NOAA National Geodetic Survey, NOAA CORS Network, public domain.
- Wind forecast: [Open-Meteo.com](https://open-meteo.com/), CC BY 4.0, free for non-commercial use.

## RS41 extra fields and XDATA (`firmware/components/decoders/src/rs41`, `core/src/telemetry.cpp`)

The byte positions of the extra RS41 fields (status bytes 13 to 23, raw measurement counts,
GPS raw status, receiver channels, pDOP and speed accuracy, mainboard and pressure sensor
serial, burstkill status, the counters of calibration row 50) and the MQTT key names follow
earlier unpublished code by the CUFSonde author, which takes them from `rs41mod.c` of rs1729/RS (Zilog80, GPL-3.0-or-later).
The decoding code here is new; the XDATA text
rule (instrument number dropped, blocks joined with `#`) follows `rs41mod.c`.
