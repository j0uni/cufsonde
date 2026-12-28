#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
export GH_REPO="$GITHUB_REPOSITORY"
cd signed-release

manifests=(*-manifest.txt)
payload=()
for manifest in "${manifests[@]}"; do
    target=${manifest%-manifest.txt}
    for ending in firmware.bin webui.bin manifest.sig; do
        file="$target-$ending"
        test -f "$file"
        payload+=("$file")
    done
    test -f "$manifest"
done

# A network failure must not look like a new release. Keep stderr for diagnostics.
error_log=$(mktemp)
trap 'rm -f -- "$error_log"' EXIT
release_exists() {
    local tag=$1
    if gh api "repos/$GITHUB_REPOSITORY/releases/tags/$tag" >release-state.json 2>"$error_log"; then
        return 0
    fi
    if grep -q 'HTTP 404' "$error_log"; then return 1; fi
    cat "$error_log" >&2
    exit 1
}

case "$CUF_CHANNEL" in
    dev)
        tag=nightly
        if ! release_exists "$tag"; then
            gh release create "$tag" --target "$GITHUB_SHA" --prerelease --latest=false \
                --title 'Nightly' --notes 'Nightly builds can be broken.'
        fi

        # Pages are shared across targets when their bytes match. Publish their archive before
        # any manifest that points to it. Keep the nightly alias small and replaceable.
        for manifest in "${manifests[@]}"; do
            read -r _ _ _ _ _ _ _ _ digest <"$manifest"
            [[ "$digest" =~ ^[0-9a-f]{64}$ ]]
            archive="nightly-pages-$digest"
            if ! release_exists "$archive"; then
                file="${manifest%-manifest.txt}-webui.bin"
                cp "$file" webui.bin
                gh release create "$archive" webui.bin --target "$GITHUB_SHA" --prerelease --latest=false \
                    --title 'Archived nightly web pages' --notes 'Used by receivers finishing a nightly update.'
            elif ! jq -e 'any(.assets[]; .name == "webui.bin" and .state == "uploaded")' release-state.json >/dev/null; then
                file="${manifest%-manifest.txt}-webui.bin"
                cp "$file" webui.bin
                gh release upload "$archive" webui.bin --clobber
            fi
        done

        # Remove every old manifest before overwriting any of the files it names. Clients that
        # already fetched it still verify its signature and both digests before activating.
        if release_exists "$tag"; then
            while IFS= read -r old; do
                gh release delete-asset "$tag" "$old" --yes
            done < <(jq -r '.assets[].name | select(endswith("-manifest.txt"))' release-state.json)
        fi
        gh release upload "$tag" "${payload[@]}" --clobber
        gh release upload "$tag" "${manifests[@]}"
        gh api "repos/$GITHUB_REPOSITORY/git/refs/tags/$tag" -X PATCH -f sha="$GITHUB_SHA" -F force=true >/dev/null
        printf 'Nightly build %s. Nightly builds can be broken.\n\n<!-- cuf-nightly-commit:%s -->\n' \
            "$CUF_VERSION" "$GITHUB_SHA" >nightly-notes.md
        gh release edit "$tag" --notes-file nightly-notes.md
        ;;
    prod)
        tag="v$CUF_VERSION"
        if release_exists "$tag"; then
            echo "Release $tag already exists." >&2
            exit 1
        fi
        if gh api "repos/$GITHUB_REPOSITORY/git/ref/tags/$tag" >/dev/null 2>"$error_log"; then
            echo "Git tag $tag already exists." >&2
            exit 1
        elif ! grep -q 'HTTP 404' "$error_log"; then
            cat "$error_log" >&2
            exit 1
        fi
        gh release create "$tag" --target "$GITHUB_SHA" --title "$tag" --generate-notes --draft
        gh release upload "$tag" "${payload[@]}"
        gh release upload "$tag" "${manifests[@]}"
        gh release edit "$tag" --draft=false --latest
        ;;
    *) exit 2 ;;
esac
