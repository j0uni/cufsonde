# CUFSonde

Radiosonde receiver firmware for ESP32 LoRa boards. It listens to weather sondes on 400 to 406 MHz, stays on one that is coming down, and leads you to it with a phone. The receiver serves the pages itself, so they work without Internet.

![Three phone views of CUFSonde on an orienteering map background: the list of heard sondes, the hunt view with distance and direction, and the map with the sonde's trail](docs/images/hero.png)

> **Experimental, version 0.3.** The firmware runs on a T-Beam 1.x and a LoRa32 V2.1. The LoRa32 has received one real sonde, an RS41, and its data agreed with SondeHub. The other sonde types and boards are not tried yet. The landing estimate ran for that sonde, but it was not compared with the real landing. Updates over Wi-Fi from your own computer work on both boards. The satellite orbits that an RS92 needs load on the T-Beam, but no RS92 has been received. The Android app, Chasemapper, the SD card, the reports to radiosondy.info and the automatic update from GitHub are new and tested only on a computer. The pictures show synthetic data.

## What it does

- **Finds sondes.** Goes through your frequency list, and adds the sondes SondeHub sees nearby if you want. Or it sweeps the whole band instead.
- **Stays on the right one.** Locks on a sonde that is coming down below a height you choose (1500 m at first), or without that limit on the first one it hears. Goes back to scanning when the signal is gone.
- **Shows the sonde in full.** A page for each sonde has its movement, weather, reception and hardware. For an RS41 also the signal of each GPS satellite the sonde hears.
- **Leads you there.** Hunt shows the distance, the true direction and the trail of the sonde. A last known position is always shown with its age.
- **Estimates the landing.** From the wind the sonde has met, so it works without Internet. You can add a wind forecast from Open-Meteo, or enter the address of your own Tawhiri server.
- **Knows where you are.** From a GPS on the board, as on the T-Beam, from the rdzSonde Android app, or from your phone with **Use phone GPS** in Hunt and on the map. The maps follow you and draw your last minute.
- **Shows what the radio is doing.** Every page has a band with the frequency, the lock and a lamp that flashes when the receiver sends something.
- **Sends data on.** Telemetry goes to an MQTT broker, each receiver under its own topic, and your own position on a topic of its own if you want. Frames can also go to [radiosondy.info](https://radiosondy.info/) with your call sign, to the rdzSonde Android app, to Chasemapper and to an SD card, whose files open in the browser. Google Earth can follow the sondes with a live KML link. With several saved Wi-Fi networks, the receiver changes to another one if the broker cannot be reached.
- **Watches its own battery.** A T-Beam 1.x or M5Stack Core2 shows the charge on the display, and the web page adds what it uses and about how long it still lasts. These go to MQTT too, with the temperature of the processor.
- **Updates itself.** Looks for a signed release every 7 days, or as often as you choose, and installs it when no sonde is heard. You can follow the nightly builds instead, check by hand, turn it off, or send the files yourself. If the new firmware does not stay up for a minute, the previous one comes back.

![Three more phone views: the details of one sonde with its satellites, the spectrum with the strongest signal marked, and the hunt view in dark colours](docs/images/more.png)

The same pages on a computer:

![The map page on a wide screen with north lines, distance rings around the receiver, and a sonde with its trail](docs/images/desktop.png)

The map draws only north lines and distance rings, so it needs nothing from outside. OpenStreetMap can be chosen when there is Internet.

## What is different from rdzTTGOsonde

[rdzTTGOsonde](https://github.com/dl9rdz/rdz_ttgo_sonde) taught these boards to hear sondes, and CUFSonde started from it. rdzTTGOsonde is a receiving station that feeds many services. CUFSonde is made for the person who goes out to fetch the sonde, so it was rebuilt around that trip.

| On the trip | rdzTTGOsonde | CUFSonde |
|---|---|---|
| **Several sondes in the air** | Stays on the frequency where it hears one, until the signal is lost or you press the button | Can pass by those still high up and lock on the one that is coming down |
| **A sonde on an unknown frequency** | Shows it in the spectrum, and you add it to the list | Can also sweep the whole band and decode what it finds |
| **Locking by hand** | Switch to receiving, then step through the channel list with the button | One button for each frequency heard in the last 15 minutes. The lock ends by itself, so a forgotten one does not cost you the next sonde |
| **No mobile coverage** | The map page loads its map code and tiles from the Internet | Every page comes from the receiver, and the map still shows north, distance rings and the trail |
| **Where will it land?** | Asks a prediction server when the phone has Internet | Works it out on the spot from the wind the sonde has met. A forecast or your own server makes it better, and if that fails, the estimate stays |
| **Which way did I just go?** | Shows your place on the map | Shows your place and draws your last minute, so you see your heading without a compass |
| **The last kilometre** | Live map, distance and direction in its footer | A Hunt page with the distance and direction in large type, and the age of the last position always in view |
| **Is this position good?** | Number of satellites | Also the accuracy, and for an RS41 the signal of each GPS satellite |
| **Will the battery last?** | Battery voltage and current | Also the charge in percent and an estimate of the time left |
| **Updating** | You start it, and the receiver downloads the new version from a server | The receiver can do it by itself. It checks the signature, waits until no sonde is heard, and goes back to the old version if the new one does not stay up |

### New under the hood

- Written again in C++20 directly on ESP-IDF, without the Arduino layer. The parts that need no hardware are tested on a computer.
- The decoders were ported, not guessed. The tests run them side by side with the rdzTTGOsonde originals, in more than four million checks.
- A documented [HTTP API](docs/API.md) with live events, so your own programs get the same data as the web pages.
- An unknown value is shown as unknown, never as zero.
- If the MQTT broker cannot be reached, the receiver tries your other saved Wi-Fi networks.

### Where rdzTTGOsonde does more

- **Uploads** to SondeHub, with your own position as a chase car if you want, and to SondeSeeker. Its APRS can also send your own position.
- **Display:** you can design your own screens and choose what the button does on each.

CUFSonde has neither. Its telemetry can still reach other services through MQTT or Chasemapper.

Compared with rdzTTGOsonde `dev20261226` on 2026-12-28.

## Sondes

| Maker | Types |
|---|---|
| Vaisala | RS41, RS92 |
| Graw | DFM |
| Meteomodem | M10, M20 |
| Meteo-Radiy | MP3H |

RS92 sends no ready position. The receiver works it out with satellite orbit data, which it loads from NOAA while it listens for an RS92. That needs Internet.

## Boards

The radio must be the 433 MHz version. A board for 868 or 915 MHz does not hear sondes properly.

| Build | Boards | State |
|---|---|---|
| `esp32-sx127x-40` | LilyGO T-Beam 0.7 to 1.2 and LoRa32 V2.1 (T3 V1.6), with an SX1278 | T-Beam 1.x and LoRa32 V2.1 run |
| the same | M5Stack Core Gray, Core2 and the CYD E32R28T, with a separate SX127x module | Compiled, not tried |
| the same | Your own ESP32 board with a 40 MHz crystal and an SX127x | Enter the pins in Settings |
| `esp32-heltec-v2` | Heltec WiFi LoRa 32 V2 | Compiled, not tried |
| `esp32-sx127x-26` | Heltec WiFi LoRa 32 V1 and TTGO LoRa32 V1 (26 MHz crystal) | Compiled, not tried |
| `esp32s3-sx1262` | Heltec V3, LilyGO T-Beam Supreme and others with an ESP32-S3 and SX1262 | Does not receive yet: the radio driver is missing |

The receiver recognises a T-Beam 1.x, a LoRa32 V2.1 with a display, a Core Gray and a Core2. Choose any other under Setup, Settings, Board, or on the USB set-up page. If the choice is wrong, the pages still open, so you can correct it.

## Install

Open <https://cuf.fi/cufsonde/> in Chrome or Edge on a computer, choose your board from the pictures and install over USB. The installation erases the board, so back up anything you want to keep.

**First start:** join the Wi-Fi network `CUFSonde` (password `CUFSonde-setup`) and open <http://192.168.4.1>. Add your own networks under Setup, and change the access point's password.

**Later updates** come by themselves once there are releases: see Setup, Firmware and restart. To send files by hand, set a write token under Setup, Settings. Then send `firmware.bin` from the same page, and after it `webui.bin`, which brings the web pages up to date.

### Build it yourself

You need [ESP-IDF 5.5](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32/get-started/), Node 22 or newer, and `littlefs-python` in the ESP-IDF Python environment.

```bash
git clone https://github.com/j0uni/cufsonde.git
cd cufsonde
. <esp-idf>/export.sh
pip install littlefs-python
npm --prefix web ci
npm --prefix web run build
scripts/fw-build.sh all
python scripts/fw-package.py all --fs-dir firmware/www
python3 -m http.server 8765 --directory flasher
```

Then use the same install page from your own computer: <http://localhost:8765>.

## Try it without a receiver

```bash
npm --prefix web ci
npm --prefix web run dev
```

This opens the web pages with a simulated receiver and two simulated sondes.

## More

- [HTTP API, live events and MQTT packets](docs/API.md)
- [USB set-up protocol](docs/USB-SETUP.md)
- [Development notes](docs/DEVELOPMENT.md): code layout, tests, and what has been tried on hardware
- [Security](SECURITY.md): the receiver serves plain HTTP, so keep it off the Internet

Tests: `scripts/cuf-test.sh`. Bug reports and pull requests are welcome.

## Credits and licence

CUFSonde began as a fork of [rdzTTGOsonde](https://github.com/dl9rdz/rdz_ttgo_sonde) by Hansi Reiser (DL9RDZ) and contributors, and it still builds on their work. It is not an official rdzTTGOsonde release. Its old decoders are in `firmware/test/rdz-reference/`. They are not part of the firmware: the tests compare the new decoders with them. See also its [original README](docs/UPSTREAM-README.md).

Copyright (C) 2026 j0uni and contributors. CUFSonde as a whole and its new code are under the [GNU GPL, version 3](LICENSE) or later. Files taken from other projects keep their authors and licences: see [CREDITS.md](CREDITS.md) and [Licenses](Licenses/).
