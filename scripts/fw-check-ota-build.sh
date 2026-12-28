#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Build and check an OTA fixture in a temporary directory. Never flash this build.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
target=${1:-esp32-sx127x-40}
[ -f "$root/firmware/targets/$target.defaults" ] || { echo "unknown target $target" >&2; exit 2; }
command -v idf.py >/dev/null || { echo "idf.py not found: run '. <esp-idf>/export.sh' first" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
fail() { echo "fw-check-ota-build: $*" >&2; exit 1; }

umask 077
openssl ecparam -name prime256v1 -genkey -noout -out "$tmp/key.pem"
openssl pkey -in "$tmp/key.pem" -pubout -out "$tmp/pub.pem"
printf 'CONFIG_CUF_OTA_SEQUENCE=41\nCONFIG_CUF_OTA_NIGHTLY=y\n' >"$tmp/ota.defaults"

if ! CUF_EXTRA_DEFAULTS="$tmp/ota.defaults" CUF_BUILD_ROOT="$tmp/build" \
    CUF_RELEASE_VERSION=nightly.41 CUF_OTA_TEST_PUBKEY="$tmp/pub.pem" \
    "$root/scripts/fw-build.sh" "$target" >"$tmp/build.log" 2>&1; then
    tail -70 "$tmp/build.log" >&2
    fail "could not build the signed update fixture"
fi
build="$tmp/build/$target"
cfg="$build/sdkconfig"
bin="$build/cufsonde.bin"
for want in CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y CONFIG_ESP_HTTP_CLIENT_ENABLE_HTTPS=y \
    CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y CONFIG_CUF_OTA_SEQUENCE=41 CONFIG_CUF_OTA_NIGHTLY=y; do
    grep -qxF "$want" "$cfg" || fail "sdkconfig lacks $want"
done
for never in CONFIG_ESP_TLS_INSECURE=y CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY=y; do
    if grep -qxF "$never" "$cfg"; then fail "sdkconfig has $never"; fi
done
if grep -n 'warning:' "$tmp/build.log" >&2; then fail "compiler warnings"; fi
grep -aqF "CUF-OTA2 $target dev 41" "$bin" || fail "no release tag in the image"
grep -aqF "$(sed -n 2p "$tmp/pub.pem")" "$bin" || fail "public key is missing from the image"
for symbol in esp_ota_set_boot_partition esp_ota_mark_app_valid_cancel_rollback esp_http_client_open mbedtls_pk_verify; do
    grep -q "$symbol" "$build/cufsonde.map" || fail "$symbol is not linked"
done
if grep -aqF "$(sed -n 2p "$tmp/key.pem")" "$bin"; then fail "private key in the image"; fi

python3 - "$tmp/webui.bin" <<'PY'
import hashlib
import pathlib
import struct
import sys

body = bytes(4096)
pathlib.Path(sys.argv[1]).write_bytes(
    struct.pack('<4sIII32s16x', b'CUFW', 1, len(body), 0, hashlib.sha256(body).digest()) + body
)
PY
python3 "$root/scripts/fw-sign.py" "$build" --key "$tmp/key.pem" --pubkey "$tmp/pub.pem" \
    --pages "$tmp/webui.bin" --out "$tmp/release"
size=$(wc -c <"$bin" | tr -d ' ')
slot=$(sed -n 's/^ota_0,.*, *\(0x[0-9A-Fa-f]*\) *$/\1/p' "$root/firmware/partitions.csv")
[ -n "$slot" ] && [ "$size" -le "$((slot))" ] || fail "image is $size bytes, slot is ${slot:-unknown}"

if command -v c++ >/dev/null && flags=$("$root/scripts/host-mbedtls.sh" 2>/dev/null); then
    c=$root/firmware/components/ota
    # shellcheck disable=SC2046
    c++ -std=c++20 -Wall -Wextra -Werror -I"$c/include" -I"$c/src" $(echo "$flags" | sed -n 1p) \
        "$root/firmware/test/ota_verify_test.cpp" "$c/src/ota_policy.cpp" "$c/src/ota_update.cpp" \
        "$c/src/ota_verify.cpp" $(echo "$flags" | sed -n 2p) -o "$tmp/ota-verify"
    got=$("$tmp/ota-verify" "$tmp/pub.pem" "$tmp/release" "$target" "$target" dev 40 "$slot")
    [ "$got" = "0 $size 4160" ] || fail "firmware verifier did not accept both files: $got"
fi
echo "Signed OTA fixture $target: $size of $((slot)) bytes, 0 warnings"
