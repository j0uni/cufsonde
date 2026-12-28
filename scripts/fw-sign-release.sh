#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
umask 077
: "${CUF_RELEASE_KEY:?Set the CUF_RELEASE_KEY Actions secret}"
key=$(mktemp "${RUNNER_TEMP:-/tmp}/cuf-signing-key.XXXXXXXX")
trap 'rm -f -- "$key"' EXIT
printf '%s\n' "$CUF_RELEASE_KEY" >"$key"
unset CUF_RELEASE_KEY
pub=firmware/release-key.pub.pem
git ls-files --error-unmatch "$pub" >/dev/null
test -f "$pub"

count=0
for meta in release-packages/*/release.json; do
    if [[ $(jq -er '.installable | tostring' "$meta") == true ]]; then
        package=${meta%/release.json}
        target=${package##*/}
        python3 scripts/fw-sign.py "$package" --key "$key" --pubkey "$pub" --out signed-release
        manifest="signed-release/$target-manifest.txt"
        read -r magic variant channel sequence version sizes <"$manifest"
        [[ "$magic" == CUF2 && "$variant" == "$target" && "$channel" == "$CUF_CHANNEL" &&
           "$sequence" =~ ^[1-9][0-9]*$ && "$version" == "$CUF_VERSION" && -n "$sizes" ]]
        openssl dgst -sha256 -verify "$pub" -signature "signed-release/$target-manifest.sig" "$manifest"
        count=$((count + 1))
    fi
done
[[ "$count" -gt 0 ]]
