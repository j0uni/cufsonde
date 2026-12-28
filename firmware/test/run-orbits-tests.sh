#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Host test of the orbit data reader. The files are made here: text with a known pattern, bytes
# that do not compress, and a RINEX navigation file with made-up satellites.
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT HUP INT TERM
python3 - "$tmp" <<'PY'
import gzip, random, sys, zlib
r, out = random.Random(92), sys.argv[1]
def d(v):
    m, e = ('%.12E' % v).split('E')
    return ('%sD%+03d' % (m, int(e))).rjust(19)
nav = ' ' * 5 + '2.10           N: GPS NAV DATA\n' + ' ' * 60 + 'END OF HEADER\n'
for hour in range(0, 24, 2):
    for prn in range(1, 33):
        if prn == 4 or r.random() < .2: continue
        v = [r.uniform(-1, 1) * 10 ** r.randint(-9, 3) for _ in range(29)]
        v[21], v[24] = 2399, 0  # week, health
        nav += '%2d %02d %2d %2d %2d %2d%5.1f' % (prn, 26, 12, 28, hour, 0, 0) + ''.join(map(d, v[:3])) + '\n'
        for i in range(3, 29, 4): nav += '   ' + ''.join(map(d, v[i:i + 4])) + '\n'
files = {'empty': b'', 'small': b'one line\n', 'noise': bytes(r.randrange(256) for _ in range(70000)),
         'long': b''.join(b'%d %d\n' % (i, i * i) for i in range(20000)), 'zeros': bytes(100000), 'orbits.nav': nav.encode()}
for name, data in files.items():
    open(f'{out}/{name}', 'wb').write(data)
    for level, strategy in ((9, 0), (1, 0), (0, 0), (9, zlib.Z_FIXED), (9, zlib.Z_HUFFMAN_ONLY)):
        c = zlib.compressobj(level, zlib.DEFLATED, 31, 9, strategy)
        open(f'{out}/{name}.{level}{strategy}.gz', 'wb').write(c.compress(data) + c.flush())
with open(f'{out}/named.gz', 'wb') as f:   # with a file name in the header, as the server's files
    with gzip.GzipFile('brdc3620.26n', 'wb', fileobj=f) as g: g.write(files['orbits.nav'])
PY
c=firmware/components
${CXX:-c++} -std=c++20 -O1 -Wall -Wextra -Werror ${CUF_TEST_FLAGS:-} -I$c/orbits/include -I$c/decoders/include -Ifirmware/test \
  firmware/test/orbits_test.cpp $c/orbits/src/gunzip.cpp $c/decoders/src/gps/rinex.cpp -o "$tmp/test"
set -- "$tmp/named.gz" "$tmp/orbits.nav"
for f in "$tmp"/*.*.gz; do set -- "$@" "$f" "${f%.*.gz}"; done
"$tmp/test" "$@"
