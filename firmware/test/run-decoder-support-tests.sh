#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests of the decoder support code (firmware/components/decoders/src/dsp, src/gps).
# They compare the CUFSonde 0.2 ports with the code they came from: old sources are
# compiled unmodified (copied next to the stand-in headers of firmware/test/shim) or, where
# a whole file cannot be built on a host, as verbatim excerpts cut out by
# tools/extract_old.py. Nothing in rdz-reference/ is changed. Called from scripts/cuf-test.sh.
#
# Floating point contraction is switched off for old and new code alike, so that equal
# source expressions give equal bits whatever the host CPU is. The ESP32 targets have no
# double precision FPU and cannot contract these expressions either.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
old=${CUF_OLD_SRC:-firmware/test/rdz-reference}
[ -f "$old/rsc_decode.cpp" ] || { echo "decoder support tests need the old sources in $old (set CUF_OLD_SRC)" >&2; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT HUP INT TERM
comp=firmware/components/decoders
t=firmware/test
CXX=${CXX:-c++}
PY=${PYTHON:-python3}
fp="-O2 -ffp-contract=off"
new_flags="-std=c++20 -Wall -Wextra -Werror $fp -I$comp/include"
# The old code is written for the ESP32, where plain char is unsigned, and depends on it
# (crcrs() of RS41.cpp compares a byte with a (char) cast; read_RNXpephs() looks for EOF in
# a char). It is therefore compiled the way the target compiles it. The new code is built
# with the host default (signed char on x86 and Apple arm64) and has to give the same
# results, which shows it does not depend on the signedness of char.
old_flags="-std=gnu++17 -w -funsigned-char $fp"

# new code, each file once, with the strict flags
mkdir -p "$tmp/new" "$tmp/gen" "$tmp/old/src"
new_objs=
for f in dsp/reed_solomon dsp/vaisala dsp/dfm dsp/geodesy gps/nav_gps_vel gps/rinex gps/rs92gps; do
  o="$tmp/new/$(echo "$f" | tr / _).o"
  $CXX $new_flags -c "$comp/src/$f.cpp" -o "$o"
  new_objs="$new_objs $o"
done

# old code that builds as whole files: copies next to the stand-in headers
cp "$old/rsc.cpp" "$old/rsc_decode.cpp" "$old/nav_gps_vel.cpp" "$old/nav_gps_vel.h" \
   "$old/rs92gps.cpp" "$old/rs92gps.h" "$old/geteph.h" "$tmp/old/src/"
cp "$t/shim/logger.h" "$t/shim/Sonde.h" "$tmp/old/src/"
cp "$t/shim/rdz_features.h" "$tmp/old/features.h"
# The old RINEX reader declares "unsigned ui;" and "double dbl;" without values, so a
# first PRN or number field that does not parse uses stack garbage. The new parser starts
# both from 0; give the old copy the same start values so that malformed input compares
# deterministically. Nothing else in the copy is changed.
grep -q "^    unsigned ui;$" "$tmp/old/src/nav_gps_vel.cpp"
grep -q "^    double dbl;$" "$tmp/old/src/nav_gps_vel.cpp"
sed -i.bak -e 's/^    unsigned ui;$/    unsigned ui = 0;/' \
    -e 's/^    double dbl;$/    double dbl = 0.0;/' "$tmp/old/src/nav_gps_vel.cpp"

for f in rsc rsc_decode nav_gps_vel rs92gps; do
  $CXX $old_flags -I"$t/shim" -c "$tmp/old/src/$f.cpp" -o "$tmp/old/$f.o"
done
# the same rs92gps.cpp with its velocity option switched on (one token changed in the copy)
sed 's/option_vel = 0,/option_vel = 4,/' "$old/rs92gps.cpp" > "$tmp/old/src/rs92gps_vel.cpp"
! cmp -s "$old/rs92gps.cpp" "$tmp/old/src/rs92gps_vel.cpp"
$CXX $old_flags -I"$t/shim" -c "$tmp/old/src/rs92gps_vel.cpp" -o "$tmp/old/rs92gps_vel.o"

# old code that does not: verbatim excerpts
x="$PY $t/tools/extract_old.py"
$x "$old/RS41.cpp" "$tmp/gen/old_rs41_rs.inc" fn:reedsolomon41
$x "$old/RS92.cpp" "$tmp/gen/old_rs92_rs.inc" fn:reedsolomon92
$x "$old/RS41.cpp" "$tmp/gen/old_rs41.inc" 'range:^#define X2C_DIVR::^#define X2C_DIVL' var:CRCTAB fn:X2C_LSH \
   fn:atang2 fn:Gencrctab fn:bits2val fn:crcrs fn:getint32 fn:getint24 fn:getcard16 fn:getint16 fn:wgs84r \
   fn:posrs41 fn:rs41date fn:bitsToBytes var:lookup fn:reverse var:scramble
$x "$old/M10M20.cpp" "$tmp/gen/old_m10m20.inc" fn:update_checkM10M20 fn:crc_M10M20 fn:checkM10M20crc \
   fn:getint32 fn:getint24 fn:getint24_r fn:getint16 fn:getint16_r
$x "$old/MP3H.cpp" "$tmp/gen/old_mp3h.inc" 'range:^#define MP3H_FRAMELEN::^#define crc16poly' fn:checkMP3CRC \
   'range:^#ifndef PI::^#define i2\(d\)' fn:calcgps fn:getgpstime
$x "$old/DFM.cpp" "$tmp/gen/old_dfm.inc" 'range:^#define bitpick::^#define bitpick' fn:deinterleave fn:bits2val \
   fn:check fn:hamming fn:bitsToBytes
$x "$old/DFM.h" "$tmp/gen/old_dfm_h.inc" 'range:uint8_t H\[4\]\[8\]::uint8_t He\[8\]'

run() {  # name, extra objects...
  name=$1; shift
  $CXX $new_flags -funsigned-char -I"$t" -isystem "$tmp/gen" -isystem "$tmp/old/src" -isystem "$t/shim" "$t/cuf_${name}_test.cpp" $new_objs "$@" -o "$tmp/$name-test"
  "$tmp/$name-test"
}
run dsp_rs "$tmp/old/rsc.o" "$tmp/old/rsc_decode.o"
run dsp_frame
run dsp_geo_time
run() {  # name, extra objects...  (GPS test: same source, two old builds)
  name=$1; out=$2; shift 2
  $CXX $new_flags -funsigned-char -I"$t" -isystem "$tmp/gen" -isystem "$tmp/old/src" -isystem "$t/shim" "$t/cuf_${name}_test.cpp" $new_objs "$@" -o "$tmp/$out-test"
  "$tmp/$out-test"
}
run gps gps "$tmp/old/nav_gps_vel.o" "$tmp/old/rs92gps.o"
run gps gps-vel -DCUF_OLD_VEL "$tmp/old/nav_gps_vel.o" "$tmp/old/rs92gps_vel.o"
