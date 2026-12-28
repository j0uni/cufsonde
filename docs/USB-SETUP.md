# CUFSonde USB set-up protocols (CUF2 and CUF1)

Status: implemented in `firmware/components/net/` (`provision_cuf2.cpp`,
`provision_core.cpp`, `provision.cpp`) and in the set-up page `flasher/configure.html`.
Verified by host tests and by a browser test against the firmware's own protocol code
(`firmware/test/app_cuf2_test.cpp`, `test/cuf_usb_setup_test.mjs`). CUF2 has run
on a T-Beam 1.x with a serial script; the set-up page itself has not been tried on a board. See
"Not verified on hardware" at the end.

The receiver takes set-up commands on its console serial line: the UART behind the USB bridge
chip on ESP32 boards, the USB Serial/JTAG port on ESP32-S3 builds that use it as console.
115200 baud, 8N1. The commands are never accepted from HTTP or MQTT.

## Common rules

- One command per line, ended by LF or CR LF. Empty lines are ignored. A line that does not
  start with `!CUF` is not answered.
- Every reply is one line that starts with `CUF2 ` or `CUF1 `. The console also carries the
  receiver's log, so a client must skip every other line, and should take a reply from the
  first `CUF2 ` or `CUF1 ` on a line (colour codes may precede it).
- The receiver writes each reply line with one `write()` to the console driver, which holds
  its output lock for that call: a log line of another task comes before or after a reply,
  not inside it. Output that bypasses the driver (boot ROM, a panic) can still break a line;
  that is what the length and checksum of CUF2 are for.
- **No token.** USB set-up does not ask for the HTTP write token (`http.token`). Whoever can
  reach the port can also erase and reflash the board, so a token would protect nothing.

## CUF2: the whole settings document

CUF2 reads and writes the settings document of `GET`/`PUT /api/config`
([API.md](API.md#get-apiconfig)): same keys, same validation, same merge, same code
(`App::apply_config` → `storePatch` in `firmware/main/config_apply.cpp`). A change is stored
and applied at once; only the values marked "restart" in the API table wait for a restart.

| Command | Reply |
|---|---|
| `!CUF2?` | `CUF2 READY max=<bytes>` |
| `!CUF2 GET` | `CUF2 CONFIG <length> <crc32> <json>` |
| `!CUF2 PUT <length> <crc32> <json>` | `CUF2 OK restart=0` or `CUF2 OK restart=1`, or `CUF2 ERR <code> ...` |
| `!CUF REBOOT` | `CUF1 REBOOT`, then the receiver restarts (unchanged from CUF1) |

Fields are separated by exactly one space. `<json>` is everything after the third space to
the end of the line.

- `<json>`: one JSON object as UTF-8 on one line (no raw line breaks; JSON escapes them).
- `<length>`: decimal number of bytes of `<json>`, 1 to 6 digits.
- `<crc32>`: CRC-32 of those bytes as 8 hex digits. The CRC of zlib, PNG and Ethernet
  (reflected polynomial 0xEDB88320, initial value and final XOR 0xFFFFFFFF); `123456789`
  gives `cbf43926`, `{}` gives `a3a6bf43`. The receiver writes lower case and reads either.
- `max` of `READY` is the largest `<length>` a `PUT` may have, 6,144 bytes in this firmware.
  The compact settings document has a separate 5,376-byte storage cap. JSON escaping can
  bring otherwise valid settings over that cap. The receiver refuses the save and keeps the
  previous settings. See [settings storage](API.md#get-apiconfig).

### GET

`<json>` is exactly the body of `GET /api/config`: the settings with every secret removed.
Wi-Fi passwords, the MQTT password, the APRS passcode and the HTTP write token stay on the
receiver. The document reports `password_set`, `passcode_set` and `token_set` flags.
The reply always includes `board.pins`.

A client must check `<length>` and `<crc32>` and ask again when either is wrong. The set-up
page tries three times.

### PUT

`<json>` is a partial settings document, merged as `PUT /api/config` does: objects merge key
by key, `channels` and `wifi.networks` are replaced as a whole, unknown keys are ignored.
Secrets: a string sets one, `""` clears it, an absent key keeps the stored one (in
`wifi.networks` the stored entry with the same `ssid`). `password_set`, `passcode_set` and `token_set` are
ignored, so the document from `GET` can be sent back as it is.

A `PUT` changes only what its document says. In particular it does **not** clear the HTTP
write token, which a CUF1 set-up does. To remove a lost token over USB send
`{"http":{"token":""}}`.

`CUF2 OK restart=1`: stored, and at least one changed value is read only at boot.
`restart=0`: stored and all in use, or nothing differed (then nothing is written to flash).
Writing the same document twice is harmless, so a client may repeat a `PUT` that got no
answer; the second answer then says `restart=0` even if the first write needed a restart.

| Reply | Meaning | Client |
|---|---|---|
| `CUF2 ERR syntax` | Unknown `!CUF2` command, or the head of a `PUT` is malformed | Fault of the client |
| `CUF2 ERR too-large` | `<length>` over `max`, or the line was longer than the receiver reads (`max` + 32 bytes) | Send less at once |
| `CUF2 ERR length` | The number of bytes after the checksum is not `<length>`: the line was damaged in transit | Send again |
| `CUF2 ERR crc` | The checksum does not match: damaged in transit | Send again |
| `CUF2 ERR json` | Not one well-formed JSON document | Fault of the client |
| `CUF2 ERR field <path> <reason>` | A value is not acceptable. `<path>` is the settings path of the first bad value as the HTTP API reports it (`mqtt.port`, `channels[2].freq_hz`, `wifi.networks[1].password`; also `station`, `mqtt`, `radio.bandwidth.dfm`, `settings`, `version` for rules about several values); it has no spaces. `<reason>` is the rest of the line, English text | Show at the field |
| `CUF2 ERR storage` | The settings could not be written to flash | Send again |
| `CUF2 ERR busy` | The receiver is still starting (a few seconds after power-on); `GET` works already | Wait 1 to 2 s, send again |

Nothing is stored or applied after any `ERR`. List indexes in `<path>` count the entries of
the list that was sent.

Example session (`>` sent, `<` received, log lines left out):

```
> !CUF2?
< CUF2 READY max=6144
> !CUF2 GET
< CUF2 CONFIG 759 f25f957e {"version":1,"station":{"name":"cufsonde","lat":null, ... (759 bytes: factory settings)
> !CUF2 PUT 2 a3a6bf43 {}
< CUF2 OK restart=0
> !CUF2 PUT 2 00000000 {}
< CUF2 ERR crc
```

### Limits in the firmware

- Line reader: 6176 bytes (`max` + 32). A longer line is cut, answered with
  `CUF2 ERR too-large` when it started with `!CUF2`, and the next line is read normally. The
  line buffer is on the heap, grows in 1 kB steps, is zeroed after every line (it may hold
  passwords) and is released after a long line.
- Driver receive buffer: 4096 bytes on the UART and on USB Serial/JTAG. The console task
  empties it at least every 100 ms, in which 115200 baud brings 1.2 kB.
- Console task `cuf_prov`: stack 8192 bytes (6144 before CUF2), priority 3. A `PUT` runs the
  same merge, validation and NVS write as the HTTP server task does with 8192. The stack left
  is logged after every `PUT` (`provision: USB set-up task stack left ... B`).
- A `CONFIG` reply holds the console output lock while it is sent. A task that logs in
  that time waits.

## CUF1: staged set-up of Wi-Fi, station and MQTT

An older, simpler protocol that the receiver still answers.

| Command | Reply |
|---|---|
| `!CUF?` | `CUF1 READY new`, `CUF1 READY pending` or `CUF1 READY applied` |
| `!CUF1\|<hex>\|<hex>...` | `CUF1 STAGED`, `CUF1 ERR invalid fields` or `CUF1 ERR storage` |
| `!CUF REBOOT` | `CUF1 REBOOT`, then restart |

Fields of `!CUF1`, each the lower-case hex of its bytes: ssid, Wi-Fi password, station name,
lat, lon, alt, broker host, port, user, MQTT password, topic prefix, enabled (`0`/`1`), then
up to eight pairs of backup ssid and password
(`firmware/components/core/include/cuf/provision.hpp`). The request is stored and applied at
the next boot: station, position and MQTT are replaced, the given networks go first in the
list, and **the HTTP write token is cleared**. Lines over 3072 bytes are not answered.
Settings cannot be read back.

A staged CUF1 request and CUF2 are independent: the staged request is applied at the next
boot on top of whatever CUF2 wrote before.

## Telling the firmware versions apart

| Firmware | `!CUF?` | `!CUF2?` |
|---|---|---|
| CUFSonde 0.2 or later with CUF2 | `CUF1 READY ...` | `CUF2 READY max=6144` |
| CUFSonde builds before CUF2 | `CUF1 READY ...` | `CUF1 ERR invalid fields` |
| Other firmware | no `CUF` line | no `CUF` line |

The set-up page sends `!CUF?`, then `!CUF2?`. With CUF2 it shows every setting, read from the
receiver; otherwise it shows the CUF1 form, labelled as the set-up for older firmware.

## Trying it by hand

With any serial terminal at 115200 baud that sends a line end (LF) after each line. Opening
the port restarts most ESP32 boards (the bridge chip's DTR/RTS lines); wait for the boot log
to end.

```
!CUF2?
!CUF2 GET
!CUF2 PUT 2 a3a6bf43 {}
!CUF2 PUT 28 028cd5e3 {"scan":{"altitude_m":1400}}
!CUF2 GET
!CUF2 PUT 28 00000000 {"scan":{"altitude_m":1400}}
!CUF2 PUT 23 34edf5f2 {"mqtt":{"port":70000}}
!CUF2 PUT 21 a83418e7 {"http":{"token":""}}
!CUF?
!CUF REBOOT
```

Expected, in order: `CUF2 READY max=6144`; a `CUF2 CONFIG` line (759 bytes, checksum
`f25f957e`, on factory settings); `CUF2 OK restart=0` (nothing differs); `CUF2 OK restart=0`
(stored and in use); a `CUF2 CONFIG` line with `"altitude_m":1400`; `CUF2 ERR crc`;
`CUF2 ERR field mqtt.port out of range`; `CUF2 OK restart=0` (removes a web write token);
`CUF1 READY new`; `CUF1 REBOOT` and the boot log. After the restart `!CUF2 GET` still shows
1400. During the first seconds after a start a `PUT` is answered `CUF2 ERR busy`. Checksums for other documents:
`python3 -c "import sys,zlib; d=sys.argv[1].encode(); print('!CUF2 PUT %d %08x %s' % (len(d), zlib.crc32(d), sys.argv[1]))" '{"station":{"name":"oh3-rx"}}'`.

## Not verified on hardware

- A 6 kB `PUT` line on a real UART at 115200 baud while the receiver decodes: no bytes lost
  between the 128-byte hardware FIFO, the 4 kB driver buffer and the console task. The UART
  interrupt is held off while flash is written; a `PUT` that overlaps another task's flash
  write may lose bytes and is then answered `ERR length` or `ERR crc`.
- That a 4 kB `CONFIG` line arrives unbroken while the receiver logs.
- USB Serial/JTAG as console (ESP32-S3 target): long lines in both directions, and the port
  disappearing at restart.
- Stack left on `cuf_prov` after a `PUT` (the log line above), and free heap during one.
- The board restarting when the browser opens the port, and how long until `!CUF2?` is
  answered.
