#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests of the RS92 decoder (firmware/components/decoders/src/rs92). The old GPS and
# Reed-Solomon code (rs92gps.cpp, nav_gps_vel.cpp, rsc.cpp, rsc_decode.cpp) is compiled
# unmodified with the stand-in headers of firmware/test/shim and linked in; RS92.cpp cannot
# be built as a whole on a host, so its frame assembly, Reed-Solomon call and the copy into
# the sonde record are cut out verbatim by tools/extract_old.py (rs92_old.hpp). The test
# reuses the synthetic constellation, RINEX and RS92 frame generator of cuf_gps_test.cpp by
# including that file. Nothing in rdz-reference/ is changed. Called from scripts/cuf-test.sh.
#
# Flags as in run-decoder-support-tests.sh: no floating point contraction anywhere, the old
# code with unsigned plain char as on the ESP32.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
old=${CUF_OLD_SRC:-firmware/test/rdz-reference}
[ -f "$old/RS92.cpp" ] || { echo "RS92 tests need the old sources in $old (set CUF_OLD_SRC)" >&2; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT HUP INT TERM
fwc=firmware/components
t=firmware/test
CXX=${CXX:-c++}
PY=${PYTHON:-python3}
fp="-O2 -ffp-contract=off"
flags="-std=c++20 -Wall -Wextra -Werror $fp -I$fwc/core/include -I$fwc/radio/include -I$fwc/decoders/include"
old_flags="-std=gnu++17 -w -funsigned-char $fp"

mkdir -p "$tmp/new" "$tmp/gen" "$tmp/old/src"
objs=
for f in rs92/rs92 dsp/reed_solomon dsp/vaisala gps/nav_gps_vel gps/rinex gps/rs92gps rx_session; do
  o="$tmp/new/$(echo "$f" | tr / _).o"
  # shellcheck disable=SC2086
  $CXX $flags -c "$fwc/decoders/src/$f.cpp" -o "$o"
  objs="$objs $o"
done

# old code that builds as whole files (same preparation as run-decoder-support-tests.sh,
# including the two start values given to the copy of the old RINEX reader)
cp "$old/rsc.cpp" "$old/rsc_decode.cpp" "$old/nav_gps_vel.cpp" "$old/nav_gps_vel.h" \
   "$old/rs92gps.cpp" "$old/rs92gps.h" "$old/geteph.h" "$tmp/old/src/"
cp "$t/shim/logger.h" "$t/shim/Sonde.h" "$tmp/old/src/"
cp "$t/shim/rdz_features.h" "$tmp/old/features.h"
grep -q "^    unsigned ui;$" "$tmp/old/src/nav_gps_vel.cpp"
grep -q "^    double dbl;$" "$tmp/old/src/nav_gps_vel.cpp"
sed -i.bak -e 's/^    unsigned ui;$/    unsigned ui = 0;/' \
    -e 's/^    double dbl;$/    double dbl = 0.0;/' "$tmp/old/src/nav_gps_vel.cpp"
for f in rsc rsc_decode nav_gps_vel rs92gps; do
  # shellcheck disable=SC2086
  $CXX $old_flags -I"$t/shim" -c "$tmp/old/src/$f.cpp" -o "$tmp/old/$f.o"
  objs="$objs $tmp/old/$f.o"
done

# old code that does not: verbatim excerpts of RS92.cpp
$PY "$t/tools/extract_old.py" "$old/RS92.cpp" "$tmp/gen/old_rs92_dec.inc" \
   'range:^static byte data1::^static int headerDetected' fn:reedsolomon92 fn:decodeframe92 \
   'range:^uint32_t rxdata;::^bool rxsearching' fn:process8N1data fn:waitRXcomplete

# shellcheck disable=SC2086
$CXX $flags -funsigned-char -I"$t" -I"$t/support" -isystem "$tmp/gen" -isystem "$tmp/old/src" -isystem "$t/shim" \
  "$t/rs92_test.cpp" $objs -o "$tmp/rs92-test"
"$tmp/rs92-test"
