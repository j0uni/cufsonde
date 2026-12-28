#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests of the RS41 decoder (firmware/components/decoders/src/rs41). The old decoder
# rdz-reference/RS41.cpp is compiled unmodified, next to stand-in headers (firmware/test/shim,
# firmware/test/rs41_shim) and the old data types cut out verbatim by tools/extract_old.py,
# and both decoders are run on the same synthesised radio bytes. Nothing in rdz-reference/ is
# changed. Called from scripts/cuf-test.sh.
#
# Floating point contraction is off for old and new code alike, so that equal source
# expressions give equal bits whatever the host CPU is.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
old=${CUF_OLD_SRC:-firmware/test/rdz-reference}
[ -f "$old/RS41.cpp" ] || { echo "RS41 tests need the old sources in $old (set CUF_OLD_SRC)" >&2; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT HUP INT TERM
fw=firmware
comp=$fw/components/decoders
t=$fw/test
CXX=${CXX:-c++}
PY=${PYTHON:-python3}
fp="-O2 -ffp-contract=off"
new_flags="-std=c++20 -Wall -Wextra -Werror $fp -I$fw/components/core/include -I$fw/components/radio/include -I$comp/include -I$t/support"
# The old code is written for the ESP32, where plain char is unsigned, and is compiled that
# way; the new code is built with the host default.
old_flags="-std=gnu++17 -w -funsigned-char $fp"

mkdir -p "$tmp/new" "$tmp/gen" "$tmp/old"
new_objs=
for f in rs41/rs41 dsp/reed_solomon dsp/vaisala dsp/geodesy rx_session; do
  o="$tmp/new/$(echo "$f" | tr / _).o"
  $CXX $new_flags -c "$comp/src/$f.cpp" -o "$o"
  new_objs="$new_objs $o"
done

# old decoder: unmodified copies; Sonde.h and logger.h are stand-ins, Arduino.h too
cp "$old/RS41.cpp" "$old/RS41.h" "$old/DecoderBase.h" "$old/Radio.h" "$old/rsc.cpp" "$old/rsc.h" \
   "$old/rsc_decode.cpp" "$tmp/old/"
x="$PY $t/tools/extract_old.py"
$x "$old/Sonde.h" "$tmp/gen/old_sonde_types.inc" 'range:^enum RxResult::^enum RxResult' \
   'range:^enum SondeType::^enum SondeType' 'range:^typedef struct st_sondedata::^} SondeData;' \
   'range:^typedef struct st_sondeinfo::^} SondeInfo;'
$x "$old/Sonde.cpp" "$tmp/gen/old_sonde_clear.inc" fn:clearAllData
old_inc="-I$tmp/old -I$t/rs41_shim -I$t/shim -I$tmp/gen -I$t"
old_objs=
for f in RS41 rsc rsc_decode; do
  $CXX $old_flags $old_inc -c "$tmp/old/$f.cpp" -o "$tmp/old/$f.o"
  old_objs="$old_objs $tmp/old/$f.o"
done
$CXX $old_flags $old_inc -c "$t/rs41_old_glue.cpp" -o "$tmp/old/glue.o"

$CXX $new_flags -I"$t" "$t/rs41_test.cpp" $new_objs $old_objs "$tmp/old/glue.o" -o "$tmp/rs41-test"
"$tmp/rs41-test"
