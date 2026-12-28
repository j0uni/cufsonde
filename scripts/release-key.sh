#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Creates a release key pair in a new private directory outside the repository.
set -eu
[ "$#" -eq 1 ] || { echo "Usage: $0 <existing directory outside the repository>" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd -P)
outside=$(cd "$1" && pwd -P)
python3 - "$root" "$outside" <<'PY'
import pathlib
import subprocess
import sys

repo, out = map(pathlib.Path, sys.argv[1:])
trees = subprocess.check_output(['git', '-C', str(repo), 'worktree', 'list', '--porcelain', '-z'])
for entry in trees.decode().split('\0'):
    if entry.startswith('worktree '):
        tree = pathlib.Path(entry.removeprefix('worktree ')).resolve()
        if out == tree or tree in out.parents:
            sys.exit('Choose a directory outside every checkout of this repository.')
PY
umask 077
dir=$(mktemp -d "$outside/cuf-release.XXXXXXXX")
private="$dir/release-key.pem"
public="$dir/release-key.pub.pem"
openssl ecparam -name prime256v1 -genkey -noout -out "$private"
chmod 600 "$private"
openssl pkey -in "$private" -pubout -out "$public"
printf '1. Copy %s to %s/firmware/release-key.pub.pem and commit the public file.\n' "$public" "$root"
printf '2. In GitHub Actions settings, set the CUF_RELEASE_KEY secret to the contents of %s. Keep that file private.\n' "$private"
