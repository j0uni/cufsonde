#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests of the DFM decoder (firmware/components/decoders/src/dfm). The new decoder is
# compared with the old one: rdz-reference/DFM.cpp and DFM.h are compiled unmodified, as whole
# files, next to stand-in headers (dfm_shim/Sonde.h and Radio.h, shim/Arduino.h and
# logger.h; DecoderBase.h is the old one), and driven through DFM::setup()/DFM::receive().
# Nothing in rdz-reference/ is changed. Called from scripts/cuf-test.sh.
#
# Floating point contraction is off for old and new code alike, as in
# run-decoder-support-tests.sh, so that equal expressions give equal bits on any host.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
old=${CUF_OLD_SRC:-firmware/test/rdz-reference}
[ -f "$old/DFM.cpp" ] || { echo "DFM tests need the old sources in $old (set CUF_OLD_SRC)" >&2; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT HUP INT TERM
fw=firmware
comp=$fw/components
t=$fw/test
CXX=${CXX:-c++}
fp="-O2 -ffp-contract=off"
new_flags="-std=c++20 -Wall -Wextra -Werror $fp -I$comp/core/include -I$comp/radio/include -I$comp/decoders/include"
# the old code as the ESP32 compiles it (plain char is unsigned there)
old_flags="-std=gnu++17 -w -funsigned-char $fp"

mkdir -p "$tmp/old" "$tmp/new"
cp "$old/DFM.cpp" "$old/DFM.h" "$old/DecoderBase.h" "$tmp/old/"
cp "$t/dfm_shim/Sonde.h" "$t/dfm_shim/Radio.h" "$t/shim/Arduino.h" "$t/shim/logger.h" "$tmp/old/"
cmp -s "$old/DFM.cpp" "$tmp/old/DFM.cpp"
$CXX $old_flags -I"$tmp/old" -c "$tmp/old/DFM.cpp" -o "$tmp/old/DFM.o"

new_objs=
for f in dfm/dfm dsp/dfm rx_session; do
  o="$tmp/new/$(echo "$f" | tr / _).o"
  $CXX $new_flags -c "$comp/decoders/src/$f.cpp" -o "$o"
  new_objs="$new_objs $o"
done

# shellcheck disable=SC2086
$CXX $new_flags -I"$t" -I"$t/support" -isystem "$tmp/old" "$t/dfm_test.cpp" $new_objs "$tmp/old/DFM.o" -o "$tmp/dfm-test"
"$tmp/dfm-test"
