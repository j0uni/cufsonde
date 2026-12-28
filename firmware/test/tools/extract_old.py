#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Copy named pieces of a file in rdz-reference/, unmodified, into an include file.

The host tests compare the CUFSonde 0.2 ports with the code they were ported from. Most old
decoder files cannot be compiled on the host as a whole (Arduino, radio, global sonde
record), so the tests compile only the functions and tables they compare against, cut out
verbatim by this tool. Nothing in rdz-reference/ is changed.

usage: extract_old.py SOURCE OUTPUT ITEM...
  fn:NAME            the definition of function NAME (also Class::NAME)
  var:NAME           the definition of variable/array NAME up to the closing ';'
  range:START::END   the lines from the first match of regex START through the first
                     later line matching regex END
"""
import re
import sys


def find_fn(lines, name):
    pat = re.compile(r'^[A-Za-z_][\w\s\*&:<>]*?\b(?:\w+::)?' + re.escape(name) + r'\s*\(')
    for i, line in enumerate(lines):
        if not pat.match(line):
            continue
        # a definition reaches '{' before ';'
        depth = 0
        started = False
        j = i
        state = None  # None, 'block', 'str', 'chr'
        while j < len(lines):
            text = lines[j]
            k = 0
            while k < len(text):
                c = text[k]
                two = text[k:k + 2]
                if state == 'block':
                    if two == '*/':
                        state = None
                        k += 1
                elif state in ('str', 'chr'):
                    if c == '\\':
                        k += 1
                    elif (state == 'str' and c == '"') or (state == 'chr' and c == "'"):
                        state = None
                elif two == '//':
                    break
                elif two == '/*':
                    state = 'block'
                    k += 1
                elif c == '"':
                    state = 'str'
                elif c == "'":
                    state = 'chr'
                elif c == ';' and not started:
                    j = None  # prototype
                    break
                elif c == '{':
                    depth += 1
                    started = True
                elif c == '}':
                    depth -= 1
                    if started and depth == 0:
                        return i, j
                k += 1
            if j is None:
                break
            j += 1
    raise SystemExit(f'extract_old: function {name} not found')


def find_var(lines, name):
    pat = re.compile(r'^[A-Za-z_][\w\s\*]*\b' + re.escape(name) + r'\s*(\[[^\]]*\]\s*)*(=|;)')
    for i, line in enumerate(lines):
        if pat.match(line):
            j = i
            while ';' not in lines[j]:
                j += 1
            return i, j
    raise SystemExit(f'extract_old: variable {name} not found')


def find_range(lines, start, end):
    s = re.compile(start)
    e = re.compile(end)
    for i, line in enumerate(lines):
        if s.search(line):
            for j in range(i, len(lines)):
                if e.search(lines[j]):
                    return i, j
            break
    raise SystemExit(f'extract_old: range {start} .. {end} not found')


def main():
    if len(sys.argv) < 4:
        raise SystemExit(__doc__)
    src, out, items = sys.argv[1], sys.argv[2], sys.argv[3:]
    with open(src, encoding='utf-8', errors='surrogateescape') as f:
        lines = f.read().split('\n')
    chunks = [f'// Verbatim excerpts of {src}, made by firmware/test/tools/extract_old.py. Do not edit.\n']
    for item in items:
        kind, _, arg = item.partition(':')
        if kind == 'fn':
            i, j = find_fn(lines, arg)
        elif kind == 'var':
            i, j = find_var(lines, arg)
        elif kind == 'range':
            start, _, end = arg.partition('::')
            i, j = find_range(lines, start, end)
        else:
            raise SystemExit(f'extract_old: bad item {item}')
        chunks.append(f'// --- {item}: lines {i + 1}..{j + 1}\n' + '\n'.join(lines[i:j + 1]) + '\n')
    with open(out, 'w', encoding='utf-8', errors='surrogateescape') as f:
        f.write('\n'.join(chunks))


if __name__ == '__main__':
    main()
