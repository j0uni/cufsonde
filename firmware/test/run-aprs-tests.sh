#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Called by scripts/cuf-test.sh with the other firmware suites.
set -eu
cd "$(dirname "$0")/../.."
fw=firmware
comp=$fw/components/aprs
t=$fw/test
old=$t/rdz-reference
CXX=${CXX:-c++}
PY=${PYTHON:-python3}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT HUP INT TERM

extract=$t/tools/extract_old.py
"$PY" "$extract" "$old/Sonde.h" "$tmp/old_sonde_types.inc" 'range:^enum RxResult::^enum RxResult' \
   'range:^#define NSondeTypes::^#define TYPE_IS_METEO' 'range:^typedef struct st_sondedata::^} SondeData;' \
   'range:^typedef struct st_sondeinfo::^} SondeInfo;'
"$PY" "$extract" "$old/Sonde.cpp" "$tmp/old_aprs_rdz.inc" var:sondeTypeStr fn:realType
"$PY" "$extract" "$old/RS41.cpp" "$tmp/old_aprs_rs41.inc" 'range:^struct subframeBuffer::^};' fn:getSubtype
cp "$old/aprs.cpp" "$old/aprs.h" "$tmp/"

# Use the shim in place of Arduino and retain the original rdz formatter and subtype helpers.
old_flags="-std=gnu++17 -w -funsigned-char -ffp-contract=off -I$t/aprs_shim -I$t/shim -I$tmp -I$fw/components/core/include"
"$CXX" $old_flags ${CUF_APRS_SANITIZERS:-} -c "$tmp/aprs.cpp" -o "$tmp/rdz.o"
"$CXX" $old_flags ${CUF_APRS_SANITIZERS:-} -c "$t/aprs_old_glue.cpp" -o "$tmp/rdz-glue.o"
flags="-std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off -I$comp/include -I$fw/components/core/include"
"$CXX" $flags ${CUF_APRS_SANITIZERS:-} "$t/aprs_packet_test.cpp" "$comp/src/aprs_packet.cpp" \
    "$tmp/rdz.o" "$tmp/rdz-glue.o" -o "$tmp/packet-test"
"$tmp/packet-test"
"$CXX" $flags ${CUF_APRS_SANITIZERS:-} "$t/aprs_session_test.cpp" "$comp/src/aprs_session.cpp" -o "$tmp/session-test"
"$tmp/session-test"
node test/cuf_aprs_server_test.mjs
