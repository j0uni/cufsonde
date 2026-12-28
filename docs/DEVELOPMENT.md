# Development notes

## Layout

| Path | Content |
|---|---|
| `firmware/` | The firmware: ESP-IDF 5.5, C++20, no Arduino core |
| `firmware/targets/` | One settings file for each build in the README's board table |
| `firmware/bench/` | Bring-up program for a board: radio check, 400 to 406 MHz sweep, RS41 test transmitter |
| `web/` | The receiver's web pages (Vite), with a mock receiver in `web/mock/` |
| `flasher/` | Install page and USB set-up page. No build step |
| `scripts/` | Build, package, sign and test |
| `test/`, `firmware/test/` | Tests that run on a computer |
| `firmware/test/rdz-reference/` | Old decoders from rdzTTGOsonde. The tests compare the new decoders with them. They are not built into the firmware ([README](../firmware/test/rdz-reference/README.md)) |

Comments that name a file in `RX_FSK/` mean the [rdzTTGOsonde](https://github.com/dl9rdz/rdz_ttgo_sonde) repository, at the commit given in [CREDITS.md](../CREDITS.md).

Components in `firmware/components/`:

| Component | Job |
|---|---|
| `core` | Types, scan and lock rules, telemetry JSON |
| `radio`, `board` | FSK radio interface, SX127x driver, pins of the boards |
| `decoders` | Sonde decoders, listed in `src/decoder_set.cpp` |
| `receiver` | Scan round, sweep, lock and spectrum |
| `config`, `net`, `http` | Settings, Wi-Fi, MQTT, SondeHub import, USB set-up, web server |
| `ui` | Status screens and buttons |
| `gnss` | The GPS of the board (NMEA) |
| `feeds` | rdzSonde Android app, Chasemapper, SD card. One task, started only when one of them is on. The card can be browsed without it |
| `orbits` | GPS orbits for the RS92: download, unpacking |
| `prediction` | Questions to an Open-Meteo or Tawhiri server, and reading the answers |
| `aprs` | Reports to radiosondy.info or another APRS server |
| `ota` | Update over Wi-Fi: files sent by hand, and signed releases from GitHub ([README](../firmware/components/ota/README.md)) |

`firmware/main/` joins them. Code that needs no ESP-IDF is kept apart, so that it can be tested on a computer.

## Finding sondes

What to listen to is one choice (`scan.mode`):

- **`list`** (default): the active channels of the stored list, in turn. With `scan.import.enabled` the receiver also asks SondeHub every 15 minutes for sondes nearby and listens to their frequencies. One already on the list (within 3 kHz, same kind of sonde) is not added twice. Asking sends the station position, rounded to 0.01 degrees. These frequencies are kept in memory only, at most 24, and dropped after 30 minutes, or two fetch intervals if longer, without being listed.
- **`sweep`**: the whole band, 400 to 406 MHz, 100 kHz at a time. The list and SondeHub are not used. A step hears only sondes within its receive filter, so frequencies between the steps need a smaller step.

Locking has one option, which works the same in both modes: "Do not lock on sondes above a set altitude" (`scan.follow` and `scan.altitude_m`).

- On (`descending`, default): the receiver locks only on a sonde that is below the altitude and coming down faster than 0.5 m/s. It lets go after 30 s without a signal, or when the sonde has been still for 30 s. Altitude 0 means never lock.
- Off (`first`): it locks on the first sonde decoded, at any altitude, until 30 s without a signal.

A frequency can also be locked by hand: from the web page (every frequency heard in the last 15 minutes has a button), with the button of the receiver or over MQTT. Such a lock ends after 15 minutes (`scan.manual_lock_min`), and scanning goes on.

## Choosing the board

With `board.type` `auto`, `esp32-sx127x-40` asks only the I2C bus on GPIO 21 and 22 before it drives any other pin. A clock chip means M5Stack Core2, a magnetometer Core Gray, a power chip without them T-Beam 1.x, and a display alone LoRa32 V2.1. If nothing answers, no pin is touched: Wi-Fi, the pages and USB set-up start, and the board is chosen there. The other builds have a fixed default.

A TFT and the radio on the same pins (Core, Core2, one wiring of the CYD) are two devices on one SPI bus. The display sends at most 3840 bytes at a time, about 0.8 ms, and then waits a tick; the receive buffer of the radio has room for about 40 ms.

A start that does not finish in 20 seconds is restarted. After three such starts in a row, or crashes during the start, the next one uses `auto`, so that a wrong setting can be corrected.

## Releases

The receiver looks for signed releases of `j0uni/cufsonde` on GitHub. Two workflows make them: **Stable firmware release** is started by hand from `main` with a version, and **Nightly firmware** runs every night when `main` has changed. Both run all tests first. They sign with the private key in the Actions secret `CUF_RELEASE_KEY`, and the receivers check the signature with `firmware/release-key.pub.pem`. Keep a copy of the private key in a safe place: without it no receiver in use can update itself again.

A fork needs its own key and address:

1. Run `scripts/release-key.sh <folder outside the repository>`.
2. Replace `firmware/release-key.pub.pem` with the new public key.
3. Put the private key into the Actions secret `CUF_RELEASE_KEY`.
4. Change the repository in `kBase` in `firmware/components/ota/src/ota_esp.cpp`.

A build without the public key says that it cannot update itself. Formats and checks: [ota README](../firmware/components/ota/README.md).

The page `flasher/locate.html` must be served over https at the address in `web/src/live.js`. After a change of its script or style, update the hashes in its Content-Security-Policy; a test checks them.

## Landing prediction

`web/src/predict.js` calculates the fall in the browser: the speed follows the density of the air, the drift follows the wind. The receiver keeps the wind a sonde has met (`winds` in the state), so a page opened late still has it. With a server chosen (`prediction` in the settings), the receiver asks it and hands on a short form of the answer; see [API.md](API.md#landing-prediction).

SondeHub's predictor is not offered. It refuses requests from other programs, and its owners ask others not to use it. The address is the user's choice, so that anyone can run a server of their own.

## Tests

```bash
npm --prefix web ci
pip install esptool littlefs-python
scripts/cuf-test.sh
```

This needs a C++20 compiler, Node 22 or newer, Python 3 and OpenSSL. The browser tests also need Playwright:

```bash
npm --prefix web run build
npm install --prefix web --no-save --package-lock=false playwright@1.61.1
web/node_modules/.bin/playwright install chromium
export PLAYWRIGHT_MODULE="$PWD/web/node_modules/playwright"
node test/cuf_webui_test.mjs
node test/cuf_installer_test.mjs
node test/cuf_usb_setup_test.mjs
```

`node scripts/readme-shots.mjs` takes the README pictures again.

## Tried on hardware

LilyGO T-Beam 1.x (`esp32-sx127x-40`):

- Starts, finds the radio and the display, opens its access point and serves the web pages.
- Decodes an RS41 frame sent by its own test transmitter. Build it with `idf.py -C firmware/bench -B firmware/build/bench build`.
- Sweeps the band, joins Wi-Fi and fetches the SondeHub list.
- Hears its GPS module (no position yet: tried indoors), and reads battery and temperatures from its AXP192. The time left is shown while it runs on the battery; how right it is has not been measured.
- Found and installed version 0.3.0 from GitHub by itself. The build before it had its weekly check moved to the start.
- Takes a firmware update over Wi-Fi. It refuses wrong and damaged files, and goes back to the previous firmware when the new one crashes or is reset during its first minute.

LilyGO LoRa32 V2.1:

- Installed from the install page; radio, Wi-Fi, web pages, MQTT and the sweep work.
- Received a real RS41 on 2026-12-28 at 13 km height and -108 dBm, found with the sweep. Position, height, frame number and time agreed with SondeHub.
- Is recognised by its display. The KML feed shows the sonde. The wind forecast of Open-Meteo was loaded for it.
- Takes firmware and web pages over Wi-Fi, also with live pages open.
- Took version 0.3.0 from GitHub with **Check now** and **Install now**: signature, firmware, trial minute, then the web pages.

Not tried yet:

- Real sondes of the other types.
- The other boards.
- The USB set-up page on a board.
- A phone's own position in Hunt and on the map, through the https helper page.
- Reports to radiosondy.info. The tests use a small server on the computer.
- Google Earth with the KML link.
- A position from the GPS of a board, the battery of a T-Beam 1.2 (AXP2101), the SD card, the rdzSonde app and Chasemapper.
- A position from a real RS92. The orbit data loads on a T-Beam and is renewed in place, also with web pages open. It takes about 33 kB of free memory for ten seconds or so. When there is less, the receiver keeps the orbits it has and tries again in three minutes.
- A Tawhiri server. The answers in the tests follow its documentation.

Known gaps: no driver for the SX1262, no SD card on other boards than the TTGO LoRa32 v2.1, and the display settings are stored but not used.

## Hardware notes

- Do not run the radio's SPI bus at 1 MHz. Its harmonics land on every whole MHz of the sonde band. The driver uses 8 MHz.
- Heltec WiFi LoRa 32 V1 has a 26 MHz crystal and V2 a 40 MHz one. With the wrong build the receiver does not start properly.
- The 26 MHz build resets a display on GPIO 16. On an ESP32-PICO-D4 (LoRa32 V2.1) that pin belongs to the flash, so do not install that build there.
- A T-Beam 0.7 and a CYD have nothing that tells them apart. Choose them under Setup, Settings, Board.
- If a build stops with "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE is off", delete `firmware/build/<target>/sdkconfig`.
