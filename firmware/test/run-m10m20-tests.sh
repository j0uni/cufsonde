#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests of the M10/M20 decoder (firmware/components/decoders/src/m10m20). The new
# decoder is compared with the old one on synthesised frames: processM10data(),
# decodeframeM10() and decodeframeM20() of rdz-reference/M10M20.cpp are cut out unmodified by
# tools/extract_old.py and compiled into the test between stand-ins for radio and sonde
# record. Nothing in rdz-reference/ is changed. Called from scripts/cuf-test.sh.
#
# As in run-decoder-support-tests.sh: floating point contraction is off for old and new code
# alike, and plain char is unsigned for the old code as on the ESP32.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
old=${CUF_OLD_SRC:-firmware/test/rdz-reference}
[ -f "$old/M10M20.cpp" ] || { echo "M10/M20 tests need the old sources in $old (set CUF_OLD_SRC)" >&2; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT HUP INT TERM
fw=firmware
t=$fw/test
CXX=${CXX:-c++}
PY=${PYTHON:-python3}
flags="-std=c++20 -Wall -Wextra -Werror -O2 -ffp-contract=off -I$fw/components/core/include -I$fw/components/radio/include -I$fw/components/decoders/include"

mkdir -p "$tmp/gen"
# new code with the strict flags and the host's own char type
objs=
for f in m10m20/m10m20 rx_session; do
  o="$tmp/$(basename "$f").o"
  $CXX $flags -c "$fw/components/decoders/src/$f.cpp" -o "$o"
  objs="$objs $o"
done

# the old decoder, verbatim: statics, frame constants, checksum, tables and getters, the two
# frame decoders and the bit loop
$PY "$t/tools/extract_old.py" "$old/M10M20.cpp" "$tmp/gen/old_m10m20_decoder.inc" \
   'range:^static byte data1::^static int headerDetected' \
   'range:^#define M10_FRAMELEN::^#define M20_CRCPOSB' \
   fn:update_checkM10M20 fn:crc_M10M20 fn:checkM10M20crc \
   'range:^typedef uint32_t SET256::^#define RAD' \
   fn:decodeframeM10 var:rxdata var:rxsearching var:isM20 fn:processM10data fn:decodeframeM20

$CXX $flags -funsigned-char -I"$t" -I"$t/support" -isystem "$tmp/gen" "$t/m10m20_test.cpp" $objs -o "$tmp/m10m20-test"
"$tmp/m10m20-test"
