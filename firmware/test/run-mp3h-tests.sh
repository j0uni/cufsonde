#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests of the MP3-H1 decoder (firmware/components/decoders/src/mp3h). The old decoder
# rdz-reference/MP3H.cpp cannot be compiled as a whole on a host (radio set-up, Arduino), so
# its functions from the FIFO loop down to the position maths are cut out verbatim by
# tools/extract_old.py and compiled with the stand-ins of mp3h_old.hpp. Nothing in rdz-reference/
# is changed. Called from scripts/cuf-test.sh.
#
# Floating point contraction is off for old and new code alike and the old excerpts are
# compiled with unsigned plain char as on the ESP32 (see run-decoder-support-tests.sh).
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
old=${CUF_OLD_SRC:-firmware/test/rdz-reference}
[ -f "$old/MP3H.cpp" ] || { echo "MP3-H1 tests need the old sources in $old (set CUF_OLD_SRC)" >&2; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT HUP INT TERM
fwc=firmware/components
t=firmware/test
CXX=${CXX:-c++}
PY=${PYTHON:-python3}
flags="-std=c++20 -Wall -Wextra -Werror -O2 -ffp-contract=off -I$fwc/core/include -I$fwc/radio/include -I$fwc/decoders/include"

mkdir -p "$tmp/gen"
objs=
for f in mp3h/mp3h dsp/geodesy rx_session; do
  o="$tmp/$(echo "$f" | tr / _).o"
  # shellcheck disable=SC2086
  $CXX $flags -c "$fwc/decoders/src/$f.cpp" -o "$o"
  objs="$objs $o"
done

x="$PY $t/tools/extract_old.py"
$x "$old/RS41.cpp" "$tmp/gen/old_mp3h_geo.inc" 'range:^#define X2C_DIVR::^#define X2C_DIVL' fn:atang2 fn:wgs84r
$x "$old/DFM.cpp" "$tmp/gen/old_mp3h_mon.inc" var:MON
$x "$old/MP3H.cpp" "$tmp/gen/old_mp3h_dec.inc" 'range:^static struct st_mp3hstate::^static int headerDetected' \
   'range:^#define MP3H_FRAMELEN::^#define crc16poly' fn:checkMP3CRC fn:printRaw \
   'range:^#ifndef PI::^#define i2\(d\)' fn:calcgps fn:getgpstime fn:getmp3htime fn:hex fn:resetmp3h \
   fn:decodeframeMP3H 'range:^static uint32_t rxdata;::^static bool rxsearching' fn:processMP3Hdata \
   'range:^#define MAXFRAMES::^#define MAXFRAMES' fn:receive

# shellcheck disable=SC2086
$CXX $flags -funsigned-char -I"$t" -I"$t/support" -isystem "$tmp/gen" "$t/mp3h_test.cpp" $objs -o "$tmp/mp3h-test"
"$tmp/mp3h-test"
