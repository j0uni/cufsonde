#!/bin/sh
# Build one CUFSonde firmware target with ESP-IDF 5.5. Never flashes.
# Usage: scripts/fw-build.sh <target>|all   (targets are the files in firmware/targets)
#
# Optional (signed updates: firmware/components/ota/README.md):
#   CUF_EXTRA_DEFAULTS=<file>  one more sdkconfig fragment, applied after the target profile
#   CUF_RELEASE_VERSION=<text>  version in the ESP application description
#   CUF_BUILD_ROOT=<dir>       build into <dir>/<target> instead of firmware/build/<target>
# A build with an extra fragment must have its own CUF_BUILD_ROOT: an existing sdkconfig keeps
# its values, and an ordinary build must not turn into a provisioned one or back.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
fw="$root/firmware"
extra=${CUF_EXTRA_DEFAULTS:-}
if [ -n "$extra" ]; then
  [ -f "$extra" ] || { echo "CUF_EXTRA_DEFAULTS: no file $extra" >&2; exit 2; }
  [ -n "${CUF_BUILD_ROOT:-}" ] || { echo "CUF_EXTRA_DEFAULTS needs CUF_BUILD_ROOT, e.g. firmware/build-ota" >&2; exit 2; }
  extra=";$(cd "$(dirname "$extra")" && pwd)/$(basename "$extra")"
fi
build_root=${CUF_BUILD_ROOT:-$fw/build}
case $build_root in /*) ;; *) build_root="$PWD/$build_root" ;; esac
[ $# -eq 1 ] || { echo "usage: $0 <target>|all" >&2; ls "$fw/targets" | sed 's/\.defaults$//' >&2; exit 2; }
command -v idf.py >/dev/null || { echo "idf.py not found: run '. <esp-idf>/export.sh' first" >&2; exit 2; }

build_one() {
  t=$1
  prof="$fw/targets/$t.defaults"
  [ -f "$prof" ] || { echo "unknown target $t" >&2; exit 2; }
  chip=$(sed -n 's/^CONFIG_IDF_TARGET="\(.*\)"$/\1/p' "$prof")
  out="$build_root/$t"
  mkdir -p "$out"
  printf 'CONFIG_CUF_TARGET_NAME="%s"\n' "$t" > "$out/target-name.defaults"
  idf.py -C "$fw" -B "$out" \
    -DIDF_TARGET="$chip" \
    "-DCUF_OTA_TEST_PUBKEY=${CUF_OTA_TEST_PUBKEY:-}" \
    "-DPROJECT_VER=${CUF_RELEASE_VERSION:-0.2.0-dev}" \
    -DSDKCONFIG="$out/sdkconfig" \
    -DSDKCONFIG_DEFAULTS="$fw/sdkconfig.defaults;$prof;$out/target-name.defaults$extra" \
    build
}

if [ "$1" = all ]; then
  for f in "$fw"/targets/*.defaults; do build_one "$(basename "$f" .defaults)"; done
else
  build_one "$1"
fi
