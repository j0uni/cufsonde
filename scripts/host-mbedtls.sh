#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Finds an mbedTLS for host tests that compile firmware code using it (the signed-update
# verifier). Prints the compiler flags on the first line and the linker flags on the second,
# or exits 1 when there is none.
#   1. ESP-IDF's own mbedTLS sources ($IDF_PATH), built once into firmware/build/host-mbedtls:
#      the same version the firmware links.
#   2. An installed library (system or Homebrew).
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
cc=${CC:-cc}

if [ -n "${IDF_PATH:-}" ] && [ -d "$IDF_PATH/components/mbedtls/mbedtls/library" ]; then
  src="$IDF_PATH/components/mbedtls/mbedtls"
  out="$root/firmware/build/host-mbedtls"
  stamp="$(grep -h 'define MBEDTLS_VERSION_STRING ' "$src/include/mbedtls/build_info.h") $src $($cc --version | head -1)"
  if [ ! -f "$out/libmbedcrypto.a" ] || [ "$(cat "$out/stamp" 2>/dev/null)" != "$stamp" ]; then
    rm -rf "$out"; mkdir -p "$out/obj"
    # mbedTLS's default configuration, not the firmware's sdkconfig one: same algorithms in software.
    (cd "$out/obj" && ls "$src"/library/*.c | xargs -P 4 -n 8 "$cc" -O1 -w -I"$src/include" -I"$src/library" -c) >&2
    ar rcs "$out/libmbedcrypto.a" "$out"/obj/*.o >&2
    rm -rf "$out/obj"
    printf '%s\n' "$stamp" > "$out/stamp"
  fi
  printf '%s\n%s\n' "-I$src/include" "$out/libmbedcrypto.a"
  exit 0
fi

try() {
  printf '#include <mbedtls/pk.h>\n#include <mbedtls/md.h>\nint main(void){mbedtls_pk_context c;mbedtls_pk_init(&c);return mbedtls_md_info_from_type(MBEDTLS_MD_SHA256)==0;}\n' |
    $cc -x c - $1 $2 -o /dev/null 2>/dev/null
}
if try "" "-lmbedcrypto"; then
  printf '\n%s\n' "-lmbedcrypto"; exit 0
fi
if command -v brew >/dev/null 2>&1 && p=$(brew --prefix mbedtls 2>/dev/null) && [ -d "$p/include/mbedtls" ] &&
   try "-I$p/include" "-L$p/lib -lmbedcrypto"; then
  printf '%s\n%s\n' "-I$p/include" "-L$p/lib -lmbedcrypto"; exit 0
fi
exit 1
