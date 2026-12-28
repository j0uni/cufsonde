# CUFSonde 0.2 HTTP API

Status: contract for the firmware (`firmware/components/http/` serves it,
`firmware/main/` implements it), the web UI (`web/`) and the development mock (`web/mock/`).
It has run on a LilyGO T-Beam 1.x and is checked against the mock and by host tests
(`firmware/test/app_state_test.cpp`, `app_config_test.cpp`, `app_command_test.cpp`,
`test/cuf_mock_api_test.mjs`, `test/cuf_webui_test.mjs`).

The receiver serves one origin: the JSON API under `/api/` and the web UI files under `/`.
Plain HTTP, port 80, on the receiver's own access point or the local network it has joined.

## Conventions

- JSON, UTF-8, `Content-Type: application/json`. Keys are camelCase, with one exception: the
  configuration document (`GET`/`PUT /api/config`) is the settings document the receiver
  stores and keeps that document's snake_case keys. Sonde telemetry keys are
  the MQTT packet keys of rdzTTGOsonde's `json.cpp`, with `rs41*` added (`lat`, `lon`, `alt`, `vs`, `hs`, `dir`,
  `temp`, `humidity`, `pressure`, `type`, `id`, `ser`, `frame`, `vframe`, `time`, `sats`,
  `freq`, `rssi`, `afc`, `launchKT`, `burstKT`, `countKT`, `crefKT`, `launchsite`, `res`,
  `batt`, `rs41*`) with the same units.
- **Unknown is `null`, never `0`.** A value the receiver does not have (no GNSS fix, sonde has
  not sent humidity, frame without position) is `null`. A client must treat a missing key the
  same as `null`. `0` always means a measured or configured zero.
- Units: frequency MHz, RSSI dBm (negative), AFC Hz, altitude m above mean sea level as the
  sonde reports it, speeds m/s (`vs` positive up), direction degrees true (0–360), temperature
  °C, humidity %RH, pressure hPa, voltage V, durations and ages seconds, `time` UTC Unix
  seconds.
- All API responses carry `Cache-Control: no-store`.
- Errors: HTTP status plus `{"error":{"code":"<code>","message":"<text>","field":"<path>"}}`
  (`field` only for validation errors; for the configuration it is the path of the first bad
  value in the settings document, for example `mqtt.port` or `channels[2].freq_hz`).

| Status | `code` | When |
|---|---|---|
| 400 | `bad_json` | Body is not one well-formed JSON object |
| 401 | `token_required` | Write token configured and missing or wrong (`WWW-Authenticate: Bearer`) |
| 400 | `no_body` | Firmware upload without a body or its length |
| 403 | `token_not_set` | Firmware or web page upload to a receiver that has no write token |
| 403 | `cross_origin` | `Origin` does not match `Host`, or `Host` is not a local name |
| 404 | `not_found` | Unknown `/api/...` path, or a known path with another method |
| 413 | `too_large` | Body over the limit (config 8192 bytes, control 512 bytes, firmware the app slot, 1572864 bytes) |
| 408 | `timeout` | Body not received in time |
| 415 | `content_type` | Write without `Content-Type: application/json` (firmware: `application/octet-stream`) |
| 422 | `invalid` | Well-formed but not acceptable (unknown command, value out of range) |
| 501 | `not_supported` | This build cannot check for or install an automatic update |
| 503 | `busy` | Receiver cannot take the request now (no radio, command queue full, settings storage failed), or too many event streams |

## GET /api/state

Complete snapshot. Also the payload of the `state` event.

```json
{
  "seq": 418,
  "device": {"name": "CUFSonde", "version": "0.2.0-dev", "target": "esp32-sx127x-40",
             "build": "0efda808", "trial": false,
             "radio": "SX127x", "radioOk": true, "board": "TTGO LoRa32 v2.1_1.6",
             "decoders": ["RS41", "DFM"], "station": "oh3xyz-1", "uptime": 5231,
             "bootId": "5f3a9c01"},
  "receiver": {"mode": "scan", "channel": 2, "freq": 403.5, "type": "RS41",
               "lock": "none", "lockSer": null, "lockLeft": null, "scanAltitude": 1500,
               "follow": "descending",
               "finding": {"mode": "list", "import": true, "found": 1,
                           "importResult": "ok", "importCount": 3, "importAge": 29}},
  "position": {"source": "gnss", "lat": 60.49, "lon": 23.8, "alt": 112.0,
               "sats": 9, "hs": 0.0, "dir": null, "hdop": 0.9, "age": 0, "gps": "fix"},
  "battery": {"present": true, "external": false, "charging": false,
              "percent": 78, "volts": 3.95, "ma": -128, "minutesLeft": 1330},
  "temperature": {"cpu": 51.7, "power": 38.2},
  "network": {"wifi": {"mode": "sta", "ssid": "bench", "ip": "192.168.1.40", "rssi": -61},
              "mqtt": {"state": "connected"}},
  "prediction": {"type": "tawhiri", "ser": "X0123456", "error": null, "age": 12,
                 "seconds": 1260, "burst": false,
                 "path": [[60.52, 23.8], [60.53, 23.83], [60.55, 23.9]]},
  "feeds": {"app": "waiting", "chasemapper": "off", "sd": null, "sdFree": null,
            "orbits": "ok", "orbitSats": 31, "orbitAge": 640, "aprs": "off"},
  "update": {"supported": false, "channel": "prod", "auto": true, "state": "idle",
             "available": null, "progress": null, "error": null, "checkedAge": null, "nextCheck": null,
             "intervalDays": 7, "noRelease": false, "pagesPending": false},
  "auth": {"tokenRequired": false},
  "found": [{"freq": 401.5, "type": "RS41", "ser": "W4350987"}],
  "sondes": [ { "...": "Sonde object, see below" } ]
}
```

| Field | Type | Meaning |
|---|---|---|
| `seq` | integer | Increases with every published change since boot |
| `device.uptime` | integer s | Since boot |
| `device.bootId` | string | Changes on every boot; a client that sees it change reloads its state |
| `device.reset` | `"power_on"`, `"button"`, `"software"`, `"crash"`, `"watchdog"`, `"brownout"`, `"other"` | Why the receiver started the last time. After an update that went back, it tells what stopped the new firmware |
| `device.build` | 8 hex digits | Start of the SHA-256 of the firmware's ELF file; tells two builds of the same version apart |
| `device.trial` | boolean | `true` after an update until the new firmware is confirmed (see `POST /api/firmware`) |
| `device.station` | string or null | Configured station name |
| `device.radio`, `device.radioOk` | string, boolean | Radio chip of the build, and whether it answered at boot. `false`: the receiver runs without radio (web UI, settings and MQTT status still work) |
| `device.board` | string or null | Board profile in use. Null: no board was recognised, so the radio and display were not started; choose `board.type`. ` (automatic recovery)` at the end: three starts in a row failed with the chosen board, and this one uses `auto` |
| `device.decoders` | array of type names | Channel types this firmware build can decode (`M10` and `M20` are listed when the combined decoder exists). Channels of other types are kept in the list but skipped |
| `receiver.mode` | `"scan"`, `"receive"`, `"spectrum"`, `"idle"` | What the radio is doing. `idle`: nothing to receive (no radio, no frequency to listen to, or no decoder for any active channel) |
| `receiver.channel` | integer ≥ 1 or null | Index in the frequency list; null when tuned by frequency or idle |
| `receiver.freq`, `receiver.type` | MHz, type name, or null | Current tuning |
| `receiver.lock` | `"none"`, `"auto"`, `"manual"` | `auto` = staying on a sonde by itself (`LOCK` on the display), `manual` = tuned by a user (`MAN`) |
| `receiver.lockSer` | string or null | Serial of the sonde that caused an automatic lock (its id when the type has no serial) |
| `receiver.lockLeft` | integer s or null | Time until a manual lock ends (`scan.manual_lock_min`), at the moment the JSON was made; null when there is none or it has no end |
| `receiver.scanAltitude` | integer m | `scan.altitude_m`, used when `follow` is `descending`; `0` = never stays by itself |
| `receiver.follow` | `"first"`, `"descending"` | `scan.follow`: which sonde the receiver stays on |
| `receiver.finding.mode` | `"list"`, `"sweep"` | `scan.mode`: what the receiver listens to |
| `receiver.finding.import` | boolean | SondeHub frequencies are added to the list (`scan.import.enabled`, only in mode `list`) |
| `receiver.finding.found` | integer | Number of entries in `found` |
| `receiver.finding.importResult` | string or null | Latest SondeHub fetch: `ok`, `no network`, `no station position`, `http error`, `bad answer`; null = not tried |
| `receiver.finding.importCount`, `.importAge` | integer, seconds; null | Sondes the latest fetch listed, and how long ago it was |
| `battery` | object or null | Null: the board has no power controller that measures a battery (a T-Beam 1.x and an M5Stack Core2 have), or it does not answer |
| `battery.present`, `.external`, `.charging` | boolean | A battery is connected; USB gives power; the battery is being charged |
| `battery.percent` | integer or null | Estimated charge. From the voltage on an AXP192, from the gauge of the chip on an AXP2101 |
| `battery.volts`, `.ma` | number or null | Voltage, and current: into the battery positive, out of it negative. An AXP2101 does not measure the current |
| `battery.minutesLeft` | integer or null | Estimated, only while running on the battery. From `station.battery_mah` and the current. Without the capacity, or without a current, from how fast the charge falls: known after it has dropped 5 %, counted from 5 minutes after unplugging |
| `temperature.cpu` | °C or null | Inside the processor, which is warmer than the air. The ESP32 (not the S3) has an uncalibrated sensor: good for changes, but it can be ten degrees off or more; the latest value of the last 5 minutes, else null |
| `temperature.power` | °C or null | Inside the power controller of a T-Beam 1.x or Core2 |
| `position.source` | `"gnss"`, `"app"`, `"fixed"`, `"none"` | Uses the board GPS once it has given a position, even if it loses the fix. Otherwise uses the Android app position if received within the last 60 seconds, then the position in settings |
| `position.lat/lon/alt` | number or null | Null when `source` is `"none"` |
| `position.sats/hs/dir/hdop` | number or null | GPS readings. With source `"app"`, speed and direction are given when supplied by the app. A GPS that is still searching can report a satellite count |
| `position.age` | integer s or null | Age of the GPS or app position |
| `position.gps` | `"no_data"`, `"searching"`, `"fix"` or null | State of the GPS of the board; null: it has none, or it is off (`station.gps`) |
| `network.wifi.mode` | `"sta"`, `"ap"`, `"off"` | |
| `network.wifi.ssid/ip/rssi` | string/string/dBm or null | |
| `network.mqtt.state` | `"disabled"`, `"connecting"`, `"connected"`, `"auth_failed"`, `"unreachable"` | `connected` means broker CONNACK |
| `prediction.type` | `"off"`, `"sonde"`, `"open_meteo"`, `"tawhiri"` | `prediction.type` of the settings. The rest is about the latest answer of a server |
| `prediction.ser` | string or null | The sonde it was asked about; null: no answer yet, or no server in use |
| `prediction.error` | string or null | `no answer`, `HTTP <status>`, `bad answer` |
| `prediction.age` | integer s or null | Since the server was asked |
| `prediction.path`, `.seconds`, `.burst` | array of `[lat, lon]`, integer, boolean | Tawhiri only: the way to the landing, at most 41 points, the last is the landing; how long it takes from where it was asked; `burst`: the sonde was still going up, and a burst at 30 km was assumed |
| `prediction.winds`, `.ground` | array of `[height m, east m/s, north m/s]`, m | Open-Meteo only: where the air moves to, by height above sea level; height of the ground there |
| `feeds.app` | `"off"`, `"waiting"`, `"connected"`, `"failed"` | rdzSonde Android app |
| `feeds.chasemapper` | `"off"`, `"on"`, `"no_address"` | `on` says that frames are sent, not that anyone gets them |
| `feeds.aprs` | `"off"`, `"waiting"`, `"connected"`, `"rejected"`, `"failed"` | `connected`: the server accepted the login. `waiting`: no network, or connecting. `rejected`: the server refused the call sign or passcode; tried again after an hour. `failed`: no connection; tried again after 30 seconds to 10 minutes |
| `feeds.sd`, `feeds.sdFree` | `"off"`, `"no_card"`, `"ok"`, `"failed"`; MB or null | SD card log; null: this board has no slot that is supported |
| `feeds.orbits`, `.orbitSats`, `.orbitAge` | `"off"`, `"waiting"`, `"ok"`, `"failed"`; integer; s | Orbit data for the RS92. `off` also while no RS92 is listened for |
| `update.supported`, `.channel`, `.auto`, `.intervalDays` | boolean, `"prod"` or `"dev"`, boolean, integer | Whether this build can update itself (it was built with a release key), and the settings |
| `update.state` | `"idle"`, `"checking"`, `"available"`, `"downloading"`, `"installing"`, `"waiting"`, `"failed"` | `waiting`: for a sonde to go quiet, for Wi-Fi, or for the trial of the new firmware or its web pages |
| `update.available`, `.progress`, `.error` | version text, percent, error text; each may be null | Version offered for installation, progress and error |
| `update.checkedAge`, `.nextCheck` | integer s or null | Since the last check and until the next one, in steps of 30 s. A failed automatic check or download is tried again after an hour |
| `update.noRelease`, `.pagesPending` | boolean | The channel has no release yet; the web pages of the new firmware are still to be loaded |
| `auth.tokenRequired` | boolean | Whether writes need the bearer token |
| `found` | array | Frequencies from SondeHub that the receiver listens to besides the stored list: `freq` MHz, `type`, `ser` (string or null). One that is already on the list is left out. Not stored; dropped when SondeHub has not listed it for 30 minutes, or for two fetch intervals if that is longer. Empty in mode `sweep`. Sent in `state` events, not in `receiver` events |
| `sondes` | array | Latest frame of each sonde heard since boot, at most 16, newest first |

`receiver.channel` is null while the receiver is on a sweep step: a sweep frequency is not a
list entry. `freq` and `type` say where it is.

Sonde type names: `RS41`, `RS92`, `DFM`, `M10`, `M20`, `M10M20` (channel setting: detect
either), `MP3H`. The `type` of a decoded sonde may be a subtype string as in the MQTT packet
(`RS41-SGP`, `DFM17`).

### Sonde object

Same object in `state.sondes[]` and in the `sonde` event.

| Key | Type | Meaning |
|---|---|---|
| `ser` | string | Serial (the id for a type without serial); the identity of the object. Never empty: a frame that names no sonde yet is not listed |
| `id` | string or null | APRS-style id as in the MQTT packet |
| `type` | string | See above |
| `ch` | integer or null | Channel it was heard on; null when tuned by frequency |
| `freq` | MHz | Receive frequency |
| `age` | number s | Seconds since the last frame of this sonde was received, at the moment the JSON was made |
| `time` | integer or null | UTC time of the frame as sent by the sonde |
| `frame`, `vframe` | integer or null | Frame counters |
| `res` | integer | Receive status of the last frame slot as in MQTT: 0 ok, 1 timeout, 2 error, 4 no position. 1 and 2 are reported for receive windows on the sonde's channel for 60 s after its last frame |
| `rssi` | dBm or null | |
| `afc` | Hz or null | |
| `lat`, `lon` | degrees or null | Last valid horizontal position of this sonde; null until one was decoded |
| `alt` | m or null | Last valid altitude |
| `posAge` | number s or null | Seconds since `lat`/`lon` were decoded. Larger than `age` + 5 means the latest frames carried no position |
| `vs`, `hs`, `dir` | m/s, m/s, degrees, or null | From the frame that gave the position |
| `climb` | m/s or null | Going up: mean speed of the last minutes, for the landing estimate. Null when not going up or not known yet |
| `sats` | integer or null | |
| `temp`, `humidity`, `pressure` | number or null | |
| `batt` | V or null | |
| `launchsite` | string or null | From the frequency list |
| `launchKT`, `burstKT`, `countKT`, `crefKT` | integer or null | RS41 timers; null when not sent (the MQTT packet uses -1/0xFFFF here) |
| `rs41CalibrationRows`, `rs41Firmware`, `rs41Board`, `rs41CpuC`, `rs41RadioC`, `rs41TxMHz` | as MQTT | Only present for RS41 once known |
| `humidityTemp` | °C or null | Temperature of the humidity sensor (RS41) |
| `gnss` | object or null | The sonde's own satellite receiver in the latest frame (RS41): `pdop`; `speedAcc` m/s; `levels`, the kind of level below; `satellites`, at most 12 of `{prn, level, quality}` |
| `rs41` | object or null | `txPower` (level as sent), `referenceTemp` °C, `errorFlags`, `launchHeight` m, `burstKill` 0/1, `mainboard`, `pressureSensor` (serials), `xdata`. Each only when received |

| `winds` | array of `[height m, east m/s, north m/s]` | Only in the state, on the first sonde: the wind it has drifted with, one row for each 500 m it has been through, up to 36 km. The pages estimate the landing from it |

`gnss`, `rs41` and `humidityTemp` are in every `sonde` event. In the state they are only on the
first sonde of the list, the one heard last; on the others the keys are missing, which means
"not told here", not "unknown".

`gnss.levels` is `dbhz` for the classic frame: `level` is the signal in dB-Hz (21 to 51, null when
none) and `quality` the u-blox measurement quality 0 to 7, usable from 4 up. It is `status` for
the newer frame: `level` is a 4-bit status 0 to 15, `quality` is null, and only GPS satellites are
listed, so there can be fewer than `sats`.

`age` and `posAge` have one decimal; `freq` three.

## GET /api/events — live stream (Server-Sent Events)

`Content-Type: text/event-stream`. Each event has `event:`, `id:` (the `seq`) and one `data:`
line of JSON.

| Event | Data | Sent |
|---|---|---|
| `state` | `/api/state` document | First event after connect; again when `device`, `battery`, `network`, `prediction`, `feeds`, `auth`, the settings or the found channels change |
| `receiver` | `receiver` object of the state | Tuning, mode or lock changed (about once a second while scanning) |
| `ping` | `{}` | Nothing else was sent for 5 s |
| `sonde` | Sonde object | Each received frame slot of a sonde (about once per second while it is heard) |
| `position` | `position` object of the state | Receiver position changed (at most once per second) |
| `spectrum` | `/api/spectrum` document | Each finished sweep while `receiver.mode` is `spectrum` |

So a client that hears nothing for more than 5 s and a margin has lost the receiver: a receiver
without power does not close its connections. The web UI waits 13 s and connects again. Events
are not built while no stream is open. There is no replay: after a reconnect the client
gets a fresh `state` and continues; `Last-Event-ID` is ignored. At most 4 streams are served;
a fifth gets 503 `busy` with `Retry-After: 5`. A client that does not read is disconnected
when more than 16 kB are waiting for it, or earlier when memory is short. Events are also left out
when memory is short; a fresh `state` follows.

Decision: SSE, not WebSocket. The stream is one-way (commands are ordinary `POST`s with a
status code), `EventSource` reconnects by itself, the wire format is plain HTTP that
`esp_http_server` can write from its own task with non-blocking sends, and no WebSocket
framing, handshake or `CONFIG_HTTPD_WS_SUPPORT` is needed. Cost: one of the server's sockets
per open tab, and no custom request headers (so the stream is readable without the token, like
`/api/state`).

## GET /api/config

The settings document with secrets removed. Requires the token when one is set.

There is one settings schema. This document is what `cuf::config::to_json()`
(`firmware/components/config/`) writes. The HTTP API and USB set-up (protocol CUF2)
share the same settings code. They always return `board.pins`. NVS includes the pins only
when `board.type` is `custom`. See [USB set-up](USB-SETUP.md).

```json
{
  "version": 1,
  "board": {"type": "auto", "pins": {"radio_sck": -1, "radio_miso": -1, "radio_mosi": -1,
             "radio_cs": -1, "radio_reset": -1, "oled_sda": -1, "oled_scl": -1,
             "oled_reset": -1, "button": -1, "gps_rx": -1}},
  "station": {"name": "oh3xyz-1", "lat": 60.490000, "lon": 23.800000, "alt": 112.0,
              "gps": true, "battery_mah": 0},
  "wifi": {"ap": {"ssid": "CUFSonde", "password_set": true},
           "networks": [{"ssid": "bench", "password_set": true}]},
  "mqtt": {"enabled": true, "host": "broker.example", "port": 1883, "user": "rx",
           "password_set": true, "prefix": "sond/oh3xyz-1/", "report_interval_s": 60,
           "position_interval_s": 0},
  "outputs": {"rdz_app": false, "chasemapper": {"enabled": false, "host": "", "port": 55672},
              "sd_card": false,
              "aprs": {"enabled": false, "host": "radiosondy.info", "port": 14580,
                       "callsign": "", "passcode_set": false}},
  "prediction": {"type": "sonde", "url": ""},
  "scan": {"altitude_m": 1500, "manual_lock_min": 15, "rs92_orbits": true,
           "mode": "list", "follow": "descending",
           "import": {"enabled": false, "distance_km": 150, "max_age_h": 2, "interval_min": 15},
           "sweep": {"start_khz": 400000, "end_khz": 406000, "step_khz": 100,
                     "types": ["RS41"]}},
  "radio": {"freq_offset_hz": 0,
            "bandwidth": {"rs41": {"rx_hz": 6300, "afc_hz": 12500},
                          "rs92": {"rx_hz": 12500, "afc_hz": 12500},
                          "dfm": {"rx_hz": 10400, "afc_hz": 20800},
                          "m10m20": {"rx_hz": 12500, "afc_hz": 20800},
                          "mp3h": {"rx_hz": 12500, "afc_hz": 12500}}},
  "channels": [{"freq_hz": 403500000, "type": "RS41", "active": true, "name": "Jokioinen"}],
  "display": {"saver_mode": 0, "saver_s": 0, "contrast": -1, "tft_orient": 1},
  "spectrum": {"start_mhz": 400, "channel_khz": 10, "noise_floor_dbm": -125, "marker": true},
  "history": {"mode": 0},
  "http": {"token_set": false},
  "update": {"channel": "prod", "auto": true, "interval_days": 7}
}
```

| Path | Type, range | Meaning | Takes effect |
|---|---|---|---|
| `version` | integer | Schema version, 1. A document of a newer version is refused | – |
| `board.type` | `auto` (default), `tbeam`, `tbeam_07`, `lora32_v21`, `m5_core`, `m5_core2`, `cyd`, `custom` | The board. `auto` finds a T-Beam 1.x, a LoRa32 V2.1 with its display, an M5Stack Core Gray and a Core2; the others must be chosen. Only for builds with an SX127x radio | restart |
| `board.pins.*` | `-1` (unused, default), GPIO 0 to 39 except flash pins 6 to 11 | For `custom` only. Set `radio_sck`, `radio_miso`, `radio_mosi` and `radio_cs`. Each GPIO can be used once. GPIO 34 to 39 can only be used for `radio_miso`, `button` or `gps_rx` | restart |
| `station.name` | 1–14 letters, digits, `-` (not first or last); default `cufsonde-` and four digits of the board address | Station name: host name and MQTT client id | restart |
| `station.lat`, `station.lon` | number or null, both or neither | Fixed receiver position | at once |
| `station.alt` | number −500…9000 m or null | | at once |
| `station.gps` | boolean, default `true` | Use the GPS of the board, when it has one | restart |
| `station.battery_mah` | 0–50000, default 0 | Capacity of the battery, for the time left; 0 = not known | at once |
| `wifi.ap.ssid` | 1–32 bytes | Receiver's own access point | restart |
| `wifi.networks[]` | ≤ 9 entries, `ssid` unique | Networks to join | restart |
| `mqtt.enabled` | boolean; `true` needs `host` and `prefix` | | restart |
| `mqtt.host` | ≤ 63 letters, digits, `.`, `-` | Broker host name or IPv4 address | restart |
| `mqtt.port` | integer 1–65535 | | restart |
| `mqtt.user` | ≤ 63 bytes | Also the `user` key of the telemetry | restart |
| `mqtt.prefix` | ≤ 63 bytes, ends with `/`, no `+` or `#`, no braces but `{station}` | Topic prefix. `{station}` stands for the station name. Default `cufsonde/{station}/`, so that receivers do not share topics | restart |
| `mqtt.report_interval_s` | integer 1–86400 | Interval of the `uptime` report | at once |
| `mqtt.position_interval_s` | integer 0–3600, default 0 | Interval of the `gps` report, which tells where the receiver is. 0: not sent | at once |
| `outputs.rdz_app` | boolean, default `false` | Serve the rdzSonde Android app on TCP port 14570, and use the position it sends | restart |
| `outputs.chasemapper.enabled`, `.host`, `.port` | boolean; ≤ 63 letters, digits, `.`, `-`; 1–65535, default 55672 | Send each decoded frame to Chasemapper over UDP. `enabled` needs `host` | restart |
| `outputs.sd_card` | boolean, default `false` | Log to the SD card | restart |
| `outputs.aprs.enabled` | boolean, default `false` | Send sonde reports to an APRS server. Needs a server, call sign and passcode | restart |
| `outputs.aprs.host`, `.port` | Host name or IPv4 address, up to 63 characters, and port 1 to 65535 | Defaults to `radiosondy.info` and 14580 | restart |
| `outputs.aprs.callsign`, `.passcode` | Call sign of 3 to 9 letters or digits including an optional hyphen and SSID from 0 to 15. Passcode of 1 to 5 digits. Both default to empty | The call sign is stored in upper case. The passcode is write-only | restart |
| `prediction.type` | `off`, `sonde` (default), `open_meteo`, `tawhiri` | Where the landing estimate comes from, see [Landing prediction](#landing-prediction) | at once |
| `prediction.url` | ≤ 127 characters, `http://` or `https://`, no `?`, `@`, `#` or spaces | Address of the server. Needed for `tawhiri`; empty with `open_meteo`: the public server | at once |
| `scan.altitude_m` | integer 0–40000 | Height for `scan.follow` `descending`; 0: never stay on a sonde by itself | at once |
| `scan.manual_lock_min` | integer 0–1440, default 15 | Minutes after which a frequency chosen by hand is let go and scanning goes on, whether a sonde is heard there or not. Choosing again starts the time anew. 0: never | at once |
| `scan.rs92_orbits` | boolean, default `true` | Load GPS orbits from NOAA while an RS92 is listened for | at once |
| `scan.follow` | `first`, `descending` (default) | Which sonde the receiver locks on, in both modes. `first`: the first one it decodes, at any height, until 30 s of silence. `descending`: one below `altitude_m` that comes down faster than 0.5 m/s, until 30 s of silence or 30 s without movement | at once |
| `scan.mode` | `list` (default), `sweep` | What the receiver listens to. `list`: the active stored channels, and the SondeHub frequencies if `scan.import.enabled`. `sweep`: every step of a band for each of `scan.sweep.types`; the list and SondeHub are not used, but channels can still be selected by hand | at once |
| `scan.sweep.start_khz`, `.end_khz` | integer 400000–406000, end above start | The band, end included | at once |
| `scan.sweep.step_khz` | integer 10–1000, at most 1000 steps | Step. Only sondes within the receive filter of a step are heard | at once |
| `scan.sweep.types` | array of 1–4 type names, each once | Types listened for at every step | at once |
| `scan.import.enabled` | boolean | In mode `list`: fetch the sondes flying nearby from SondeHub and listen to their frequencies too. A frequency already on the list is not added twice. Sends the station position rounded to 0.01° | at once |
| `scan.import.distance_km` | integer 1–700 | Radius | at once |
| `scan.import.max_age_h` | integer 1–48 | How recently anyone must have heard the sonde | at once |
| `scan.import.interval_min` | integer 5–1440 | Time between fetches | at once |
| `radio.freq_offset_hz` | integer −100000…100000 | Receive frequency correction | restart |
| `radio.bandwidth.<family>.rx_hz`, `.afc_hz` | integer 2600–250000 | Receiver and AFC filter width per decoder family | restart |
| `channels[]` | ≤ 24 entries | Frequency list; channel number = position + 1 | at once |
| `channels[].freq_hz` | integer 395000000–410000000 | Required | |
| `channels[].type` | type name | Default `RS41` | |
| `channels[].active` | boolean | Default `true` | |
| `channels[].name` | ≤ 16 bytes | Launch site or free text (`launchsite` in telemetry) | |
| `display.*` | `saver_mode` 0–2, `saver_s` 0–3600, `contrast` −1…255, `tft_orient` 0–3 | Stored; the 0.2 display code does not use them yet | restart |
| `spectrum.start_mhz` | integer 395–410 | First frequency of the sweep | at once |
| `spectrum.channel_khz` | integer 1–100 | Measurement step; below 3 kHz the sweep covers only the lower part of the band | at once |
| `spectrum.noise_floor_dbm` | integer −150…0 | Bottom of the spectrum plot on the display | at once |
| `spectrum.marker`, `history.mode` | boolean, 0–2 | Stored; not used by 0.2 yet | – |
| `update.channel`, `.auto`, `.interval_days` | `prod` (default) or `dev`, boolean (default `true`), integer 1 to 30 (default 7) | Stable releases or nightly builds, whether they are installed without asking, and the days between checks. Nightly builds are checked for every day | at once |
| `*.password_set`, `http.token_set`, `outputs.aprs.passcode_set` | boolean, read only | Whether a secret is stored | – |

Settings stored by an older firmware (`scan.list`, `scan.sweep.enabled`, `scan.skip_high`, `scan.norx_timeout_s`) are
translated when they are read: mode `sweep` only if the sweep was on and the list off, otherwise
`list`; `skip_high` false becomes `follow` `first`; `norx_timeout_s` 0 or −1 (never) becomes `manual_lock_min` 0. The old keys are ignored in a request.

Stored version 1 settings that lack `board`, `outputs.aprs` or `update` use the defaults above.

The compact settings document has a hard limit of 5,376 bytes. The largest settings without
JSON escapes fit in 5,193 bytes. The 20 kB NVS partition has four usable 4 kB pages with
16,128 bytes of entries. Two settings copies at the cap use 10,752 bytes. With a staged
CUF1 line of 2,425 bytes and 1,904 bytes of PHY calibration, that comes to 15,081 bytes
before NVS overhead. Quotes and backslashes can push otherwise valid settings over the cap.
If the encoded settings exceed the cap, the request returns 422 with field `settings`.
If the write runs out of space in NVS, it returns 503. In both cases the previous settings
stay in use.

Wi-Fi passwords, the MQTT password, the APRS passcode and the HTTP write token are write-only.
The build fixes the MQTT remote-control key separately from the settings API.

## PUT /api/config

Body: a partial settings document, at most 8192 bytes, merged into the stored one (objects
merge key by key, `channels` and `wifi.networks` are replaced as a whole, scalars replace).
Only the sections being changed need to be sent; `{"channels":[...]}` is a complete
frequency-list save. Keys the firmware does not know are ignored, so a document read from a
newer or older firmware can be written back.

Writing secrets, the only place they appear:

- `wifi.ap.password`, `wifi.networks[].password`, `mqtt.password`, `http.token` and `outputs.aprs.passcode`. A string sets
  the secret, `""` clears it, key absent keeps the stored one (`null` is refused). In
  `wifi.networks`, which is replaced as a whole, "keep" applies to the stored entry with the
  same `ssid`.
- Wi-Fi passwords are 8–63 bytes or empty (open network). `http.token` is 12–64 printable
  ASCII characters without spaces, or empty.
- `password_set`, `token_set` and `passcode_set` in a request are ignored, so the document from `GET` can be
  edited and sent back as it is.

Response 200: `{"ok": true, "restartRequired": false, "config": { ...redacted document... }}`.
The whole document is validated, then stored in one NVS write, then the parts marked "at once"
in the table are handed to the running receiver (a new frequency list or scan setting is
taken over when the current receive window ends). `restartRequired` is true when the request
changed a value marked "restart"; an unchanged value never asks for a restart. Nothing is
stored or applied when the response is not 200. A 422 names the first bad field; 503 `busy`
means the settings storage failed.

## POST /api/control

Body at most 512 bytes. Unknown keys are rejected.

| Body | Effect |
|---|---|
| `{"cmd":"scan"}` | Go round the frequencies of `scan.mode`, and stay on a sonde as `scan.follow` says |
| `{"cmd":"receive"}` | Stay in receive mode; if already receiving a channel, step to the next active channel (the short button press) |
| `{"cmd":"receive","channel":2}` | Receive channel 2 of the frequency list (manual: no automatic retune) |
| `{"cmd":"receive","freq":403.5,"type":"RS41"}` | Receive this frequency, also when it is not in the list. `freq` 400.000–406.000 MHz, `type` a type name; both required together, not combined with `channel` |
| `{"cmd":"spectrum"}` | Sweep the band; results in `/api/spectrum` and `spectrum` events |
| `{"cmd":"reboot"}` | Restart the receiver after the response is sent |
| `{"cmd":"update_check"}` | Look for an update now. 501 `not_supported` when the build has no release key, 503 `busy` during an update |
| `{"cmd":"update_install"}` | Install the version in `update.available`. 422 `invalid` when there is none |

Response 200 `{"ok": true}` means the command was accepted, not that the radio is already
tuned; the following `state` event shows the result. 422 `invalid` for a channel that does not
exist, a malformed command, or a channel or `type` this firmware build has no decoder for
(`device.decoders`). 503 `busy` when the receiver cannot take commands: its queue is full, or
the radio did not answer at boot (`device.radioOk` false).

`scan`, `receive` and `spectrum` are also the commands of the authenticated MQTT control topic
and of the buttons; all three sources go through one routine in the firmware
(`firmware/main/command_route.cpp`). The spectrum sweep returns to scanning by itself after
10 s, as the old firmware did.

## POST /api/firmware

Local firmware update over Wi-Fi. The body is the application image itself: `firmware.bin` of
a package (`scripts/fw-package.py`), which is `firmware/build/<target>/cufsonde.bin`. Not the
complete installer image `factory.bin`. Setup → Firmware and restart in the web UI has a form for it; with curl:

```bash
curl --data-binary @firmware.bin -H "Content-Type: application/octet-stream" -H "Authorization: Bearer $CUF_TOKEN" http://192.168.4.1/api/firmware
```

- **Always needs the write token.** While `http.token` is not set the answer is 403
  `token_not_set`, although other writes are then open.
- The start of the file is checked before anything is written: a CUFSonde image, for this chip
  and this target (`esp32-sx127x-26` and `-40` are told apart). Older versions are accepted.
- It is written to the app slot not in use. Only when all of it has arrived and its checksum is
  right does the receiver switch to it. After any error, a lost connection or a power cut
  during the transfer the running firmware stays as it was.
- 200: `{"ok": true, "version": "0.2.1", "build": "ab12cd34"}`; the receiver then restarts.
  422 `invalid`: wrong or damaged file. 503 `busy`: flash error, or the running firmware is
  still on trial.
- **Trial:** the new firmware is kept once it has run 60 s and is reachable (HTTP server
  running, joined to a network or own access point up). If it restarts before that, for any
  reason, the previous firmware comes back; if it is not reachable within 5 minutes it restarts
  itself. `device.trial` shows the state. Going back needs the bootloader that a complete
  USB installation brings.
- Reception, the SondeHub import and the other background downloads pause during the transfer, and
  open event streams are closed; the server answers no other request. After a refused or broken
  file all of it goes on, after a good one the receiver restarts.
- Settings are kept. The web UI files are not updated; send them with `POST /api/pages`.

## POST /api/pages

Update of the web UI files over Wi-Fi. The body is `webui.bin` of a package made with
`--fs-dir`. The same form in the web UI takes it; with curl:

```bash
curl --data-binary @webui.bin -H "Content-Type: application/octet-stream" -H "Authorization: Bearer $CUF_TOKEN" http://192.168.4.1/api/pages
```

- Send it after `POST /api/firmware`, when `device.trial` is false again. Before that: 503 `busy`.
- Token, errors and the pause in reception are as for the firmware. No restart.
- The file is first collected in the app slot not in use and checked there. Only then are the
  old pages replaced, which takes some seconds. A lost connection or a damaged file leaves them
  as they were. A power cut during those seconds leaves a receiver without pages; the API still
  works, so the file can be sent again with curl.
- The slot then no longer holds the previous firmware.
- 200: `{"ok": true, "build": "ab12cd34"}`, the first 8 hex digits of the SHA-256 of the files' image.
- The file does not depend on the receiver type. Layout: `firmware/components/ota/include/cuf/local_update.hpp`.

## GET /api/files?path=/

Lists a folder of the SD card, in the order of the card.

```json
{"entries": [{"name": "2401", "size": 0, "folder": true, "time": null},
             {"name": "mypos.csv", "size": 128, "folder": false, "time": 1766900000}], "more": false}
```

`size` in bytes, `time` Unix seconds or null. At most 200 entries; `more` says that there are others.

## GET /api/files/<path>

Downloads one file. Use the names of the listing, each part percent-encoded. Nothing on the card can be changed over HTTP.

Both need the write token when one is set, and have the origin and host checks of `GET /api/config`. 400: bad path. 404: no card, no such file, or a hidden file or folder. Paths have at most 512 bytes. They work with `outputs.sd_card` off too.

## GET /live.kml and GET /dynamic.kml

`live.kml` is a link for Google Earth, which then loads `dynamic.kml` from the receiver every 10 seconds: each sonde with a position, its type, height and the age of the position, up to 16 points of its trail, the receiver, and the landing point if a Tawhiri server has given one.

## GET /api/spectrum

Last finished sweep, or **204 No Content** when there is none since boot.

```json
{"start": 400.0, "step": 0.01, "rssi": [-121.5, -120.0, -97.5], "noiseFloor": -122.0,
 "peak": {"freq": 403.5, "rssi": -78.0}, "age": 1.2}
```

`rssi[i]` is the level in dBm at `start + i*step` MHz (the middle of a 50 kHz column in the
firmware); an element is `null` where the sweep has no reading. `noiseFloor` is the median of
the levels, `peak` the strongest single measurement; both are null when not computed. `age` is
seconds since the sweep ended.

## Static files

Any other `GET` serves the web UI from the directory the application mounted (the `storage`
LittleFS partition, built into `firmware/www/` by `npm --prefix web run build`).

- Path `/` is `/index.html`. A path containing `..`, a backslash, a NUL or a control character
  is 400.
- For path `P` the server sends `P.gz` with `Content-Encoding: gzip` when it exists, otherwise
  `P`. The build stores compressible files only as `.gz`; every browser that can run the UI
  accepts gzip, so `Accept-Encoding` is not negotiated.
- Files under `/assets/` have a content hash in their name and get
  `Cache-Control: public, max-age=31536000, immutable`. Everything else, including
  `index.html`, gets `Cache-Control: no-cache`.
- A path that matches no file and has no file extension gets `index.html` (single-page
  fallback). A missing path with an extension is 404. `/api/...` never falls back.
- When the `storage` partition is empty or cannot be mounted (receiver flashed without the web
  UI image), every page request is 404 with a text saying that the web UI files are not
  installed; the API works as usual.
- Every response has `X-Content-Type-Options: nosniff`. HTML additionally has
  `Content-Security-Policy: default-src 'self'; img-src 'self' data: https:; style-src 'self'
  'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'`: scripts, styles and API calls
  only from the receiver itself. The pages send no referrer. `img-src https:` exists only for the online basemap a user may
  switch on in the Map view; the default layer requests nothing.

## Security position

What rdzTTGOsonde does (its `httpd.cpp` and `user.txt`): plain HTTP; by
default the first line of `user.txt` gave everyone full access without login; optionally a
login page with a challenge hash and a session cookie protected configuration changes; the
Wi-Fi configuration endpoint returned stored passwords to the browser.

What 0.2 does:

- Plain HTTP on the access point or LAN. Nothing is encrypted. Anyone on the same network can
  read state and events, as before. Do not expose port 80 to the Internet.
- Secrets are write-only (stricter than before).
- Every write (`PUT /api/config`, `POST /api/control`) must have
  `Content-Type: application/json`, an `Origin` header that, when present, names the same host
  and port as `Host`, and a `Host` that is an IP address, a single-label name, or a name under
  `.local`, `.lan`, `.home`, `.home.arpa`, `.internal`, `.localdomain` or `.fritz.box`. The
  server never answers CORS preflights. Together this stops a web page on another site from
  changing the receiver through the user's browser (cross-site request forgery and DNS
  rebinding); the old firmware relied on a `SameSite` cookie only when login was enabled. The
  same checks apply to `GET /api/config`.
- The automatic update installs only files signed with the release key that is built into the firmware.
- The image upload is protected by the token only; the file is not signed. The token travels
  in clear text, so whoever can capture it can also replace the firmware. Update on the
  receiver's own access point or a trusted network.
- Optional write token, the equivalent of the old optional login: when `http.token` is set,
  writes and `GET /api/config` need `Authorization: Bearer <token>`; without it 401. Default is
  no token, the same open default as the old `user.txt`. The token is compared in constant
  time. It travels in clear text on every write, so on an untrusted network it can be sniffed
  and replayed; the old challenge hash hid the password but its session cookie could be
  replayed the same way. It is a guard against other users of a shared LAN changing settings
  by accident or casually, not against an attacker who can capture traffic. The web UI keeps
  the token in `sessionStorage` (gone when the tab closes).
- USB set-up ([USB-SETUP.md](USB-SETUP.md)) needs no token: whoever can reach the USB port
  can also reflash the board. It is the way back in when the token is lost: write
  `{"http":{"token":""}}` with CUF2 (the set-up page has a tick box for it). A CUF2 write
  changes only what its document names; the older staged CUF1 set-up always clears
  `http.token` when it is applied.
- With `outputs.rdz_app` on, anyone on the network can connect to TCP port 14570 and read the
  decoded frames, and can send a position that the receiver takes for its own while its GPS has none. The port takes no commands.
- `GET /api/state`, the events and `dynamic.kml` are open to everyone on the network, also with a token set. SD card files need the token.
- The APRS passcode goes to the server unencrypted, as APRS works.
- Request bodies are bounded and read with a timeout; malformed JSON is rejected before the
  application sees it.

## Landing prediction

`prediction.type` says who works it out. The pages show the result as an estimate, with what it is based on.

| Type | Who asks what | What is sent |
|---|---|---|
| `sonde` | Nobody. The page works out the fall from the speed of the sonde and the density of the air, and the drift from the wind it has met (`winds`). Below the lowest height it has been at, the last known wind is used | Nothing |
| `open_meteo` | As above, with a wind forecast for the heights the sonde has not been at. `GET <url>?latitude=…&longitude=…&hourly=…`, once an hour, or when the sonde has drifted about 30 km. The public server is asked for the GFS model, which has winds up to about 29 km. Any server with the [Open-Meteo API](https://open-meteo.com/en/docs) | Place of the sonde, rounded to 0.1° |
| `tawhiri` | The server works out everything. `GET <url>?profile=standard_profile&launch_latitude=…`, once a minute. Any server with the [Tawhiri API](https://github.com/cuspaceflight/tawhiri), version 1 | Place, height and speed of the sonde |

- An address without a path gets the usual one: `/v1/forecast` or `/api/v1/`. Redirects are not followed.
- The receiver asks, not the page. Tawhiri does not let pages of another address read its answers, and the pages keep their rule of talking to the receiver only.
- It asks only while a page is open, and about the sonde whose position came last, within the last minute.
- When a server fails, the pages use the wind the sonde has met and say so.
- To run your own Tawhiri, see <https://github.com/projecthorus/tawhiri-docker-compose>. It needs about 30 GB of disk space.
- Use only a server whose owner allows it. The public Open-Meteo server is free for non-commercial use. The predictor of SondeHub refuses programs other than SondeHub's own.

## Other outputs

**rdzSonde Android app** (`outputs.rdz_app`): TCP port 14570, one client, one line of JSON for each frame, in the form rdzTTGOsonde sends it. The receiver announces itself with mDNS (`_jsonrdz._tcp`). The app may send its own position back, one JSON object at a time: `lat` and `lon` in degrees, and if known `alt` m, `speed` m/s and `course` degrees. It is used for 60 seconds, when the board has no GPS position of its own; see `position.source`. The SondeHub import uses it too. The port takes nothing else.

**Chasemapper** (`outputs.chasemapper`): one UDP packet for each frame with a position, of the type `PAYLOAD_SUMMARY`. In Chasemapper choose the "Horus UDP" source.

**APRS** (`outputs.aprs`). An object report over plain TCP for each sonde with a position, a serial number and a correct checksum, at most every 20 seconds for each. The default server is radiosondy.info. Everyone can see the reports and your call sign. The position of the receiver is not sent. The reports have the form of rdzTTGOsonde, with its APRS destination `APRRDZ` and its name at the end of the comment; the login names CUFSonde.

**SD card** (`outputs.sd_card`): `/YYMM/<serial>.csv` for each sonde and, with a GPS, `/mypos.csv` for the receiver. Only on the TTGO LoRa32 v2.1. The card must be formatted as FAT; the receiver never formats it.

## MQTT: uptime

Topic `<prefix>uptime`, retained, every `mqtt.report_interval_s` seconds: `uptime` s, `user`, `time`, `rxlat`, `rxlon`, `SW`, `VER` as rdzTTGOsonde sends them. On a board that measures its battery also `batt` V, `batt_percent`, `batt_ma` and `batt_min_left`, with the meaning of `battery` in the state. `cpu_temp` and `power_temp` are the temperatures of the state. Each is sent only when known.

## MQTT: position of the receiver

Topic `<prefix>gps`, every `mqtt.position_interval_s` seconds. QoS 0, not retained. The keys are those rdzTTGOsonde uses for this topic: `lat`, `lon`, `alt` m, `course` degrees, `speed` m/s, `sat`, `hdop`, `valid` (1 with a fix), `gpstime`, `systime`, and also `source` (`gnss`, `app`, `fixed`, `none`), `age` s of the GPS or app position and `user`. Unknown values are null.

## MQTT packet: RS41 extra keys

The telemetry packet (topic `<prefix>packet`) keeps the rdz keys above. For
an RS41 it also carries the keys below, in snake case. A key is present only when the frame (or the calibration rows received so far) gave it. The
web API has a selection of them in the `gnss` and `rs41` objects of a sonde.

| Key | From | Meaning |
|---|---|---|
| `time_ms` | GPS time | Milliseconds of the frame time (`time` is whole seconds) |
| `humidity_sensor_temp_c` | measurement block | Temperature of the humidity sensor |
| `flight_mode`, `crypto_mode`, `reference_temp_c`, `error_flags`, `heater_pwm`, `tx_power`, `highest_subframe`, `status_subframe` | status block 0x79, bytes 13 to 23 | Raw status fields |
| `raw_temp_main/ref1/ref2`, `raw_humidity_main/ref1/ref2`, `raw_temp_humi_main/ref1/ref2` | measurement block 0x7A/0x7F | 24-bit raw counts |
| `raw_pressure_main/ref1/ref2`, `ptu_raw` | measurement block 0x7A | Only on sondes with a pressure sensor |
| `gps_min_pr`, `gps_raw_status`, `gps_status_hi2`, `gps_agc_6bit`, `gps_jam`, `gps_agc` | GPS raw block 0x7D | Smallest pseudorange and the packed status byte; `gps_jam`/`gps_agc` are the two parts of that byte, their meaning is not confirmed |
| `gps_pdop_tenths`, `gps_speed_acc_tenths_mps` | position block 0x7B | |
| `satellite_info` | GPS info block 0x7C | Array of `{prn, quality, mes_qi, cno}` for the used receiver channels |
| `satellite_info` | satellite block 0x83 (newer GNSS frames) | Same array for GPS satellites 1 to 32 that have a status, at most twelve: `quality` is the 4-bit status, `mes_qi` 0, `cno` the display value `status * 3 + 15` (not a measured C/N0). Other systems in the block (numbers 33 to 168) are left out |
| `mainboard_serial`, `pressure_sensor_serial`, `burstkill_status` | calibration rows | Once the rows are received |
| `launch_height_m`, `frames_until_kill`, `discarded_gps_packets`, `gps_packets_missing`, `software_resets`, `power_level` | calibration row 50 | |
| `xdata` | XDATA block 0x7E | Text of the block without its instrument number; several blocks joined with `#`; a block that is not plain text as `raw:` + hex of the whole block; at most 95 characters |

The largest packet is about 2.6 kB; the packet buffer and the MQTT
output buffer are 3072 bytes.

## Development mock

`npm --prefix web run dev` serves the UI with `web/mock/mock-api.mjs` implementing this
document with synthetic data: a descending RS41 that moves, a second sonde with unknown values,
a receiver with a fixed position, automatic lock and unlock, spectrum sweeps.
`VITE_DEVICE=http://192.168.4.1 npm --prefix web run dev` proxies `/api` to a real receiver
instead.
