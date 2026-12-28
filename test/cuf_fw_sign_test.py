#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sign with throw-away keys and run the firmware verification code on both images."""
import hashlib
import json
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
SIGN = ROOT / 'scripts/fw-sign.py'
VERIFIER = sys.argv[1] if len(sys.argv) > 1 else None
TARGET = 'esp32-sx127x-40'
SLOT = 0x180000
VERSION = '0.3.0'
checks = 0


def check(cond, what):
    global checks
    checks += 1
    if not cond:
        sys.exit(f'cuf_fw_sign_test: FAILED: {what}')


def run(*cmd):
    return subprocess.run([str(c) for c in cmd], capture_output=True, text=True)


def ec_key(path, curve='prime256v1'):
    done = run('openssl', 'ecparam', '-name', curve, '-genkey', '-noout', '-out', path)
    check(done.returncode == 0, f'openssl ecparam: {done.stderr}')
    pub = path.with_name(path.stem + '-pub.pem')
    check(run('openssl', 'pkey', '-in', path, '-pubout', '-out', pub).returncode == 0, 'openssl public key')
    return pub


def image(tag=f'CUF-OTA2 {TARGET} prod 8\n', magic=0xE9):
    body = bytearray(70000)
    body[0] = magic
    struct.pack_into('<I', body, 32, 0xABCD5432)
    body[48:48 + len(VERSION)] = VERSION.encode()
    body[80:88] = b'cufsonde'
    body[288:292] = b'CUFT'
    body[292:292 + len(TARGET)] = TARGET.encode()
    body[1000:1000 + len(tag)] = tag.encode()
    return bytes(body)


def pages():
    fs = b'x' * 4096
    return struct.pack('<4sIII32s16x', b'CUFW', 1, len(fs), 0, hashlib.sha256(fs).digest()) + fs


def asset(directory, name):
    return directory / f'{TARGET}-{name}'


def verify_openssl(pubkey, directory):
    return run('openssl', 'dgst', '-sha256', '-verify', pubkey, '-signature',
               asset(directory, 'manifest.sig'), asset(directory, 'manifest.txt')).returncode == 0


def device(pub, release, target=TARGET, channel='prod', running=7, slot=SLOT):
    done = run(VERIFIER, pub, release, TARGET, target, channel, running, slot)
    check(done.returncode == 0, f'ota-verify failed to run: {done.stderr}')
    return tuple(map(int, done.stdout.split()))


with tempfile.TemporaryDirectory() as td:
    tmp = pathlib.Path(td)
    key, other = tmp / 'release-key.pem', tmp / 'other-key.pem'
    pub, other_pub = ec_key(key), ec_key(other)
    app = tmp / 'cufsonde.bin'
    data, web = image(), pages()
    app.write_bytes(data)
    webfile = tmp / 'webui.bin'
    webfile.write_bytes(web)
    out = tmp / 'release'

    def sign(source, where, *args, signing_key=key, public=pub, web_path=webfile):
        cmd = [sys.executable, SIGN, source, '--key', signing_key, '--out', where]
        if public is not None:
            cmd += ['--pubkey', public]
        if web_path is not None:
            cmd += ['--pages', web_path]
        return run(*cmd, *args)

    def rejected(name, reason, source=app, args=(), **kwargs):
        destination = tmp / name
        done = sign(source, destination, *args, **kwargs)
        check(done.returncode != 0 and reason in done.stderr, f'{name}: {done.stderr}')
        check(not asset(destination, 'manifest.txt').exists(), f'{name} left no manifest')

    def variant(name, content):
        path = tmp / name
        path.write_bytes(content)
        return path

    done = sign(app, out)
    check(done.returncode == 0, done.stderr)
    manifest, sig = (asset(out, name) for name in ('manifest.txt', 'manifest.sig'))
    check(asset(out, 'firmware.bin').read_bytes() == data, 'firmware bytes')
    check(asset(out, 'webui.bin').read_bytes() == web, 'pages bytes')
    expected = (f'CUF2 {TARGET} prod 8 {VERSION} {len(data)} {hashlib.sha256(data).hexdigest()} '
                f'{len(web)} {hashlib.sha256(web).hexdigest()}\n').encode()
    check(manifest.read_bytes() == expected, 'manifest line')
    check(sorted(p.name for p in out.iterdir()) == [
        f'{TARGET}-{name}' for name in ('firmware.bin', 'manifest.sig', 'manifest.txt', 'webui.bin')
    ], 'exactly four named files')
    check(verify_openssl(pub, out), 'OpenSSL accepts the release')
    check(not verify_openssl(other_pub, out), 'wrong public key')
    rejected('untagged', 'no release tag', variant('untagged.bin', image(tag='')))
    rejected('zero', 'CONFIG_CUF_OTA_SEQUENCE', variant('zero.bin', image(tag=f'CUF-OTA2 {TARGET} prod 0\n')))
    rejected('two-tags', 'more than one', variant('two.bin', data + f'CUF-OTA2 {TARGET} prod 9\n'.encode()))
    rejected('wrong-magic', 'not an ESP application', variant('wrong.bin', image(magic=0)))
    rejected('too-big', 'app slot holds', args=('--slot-size', len(data) - 1))
    rejected('wrong-public-key', 'not the private key', public=other_pub)
    for curve in ('secp384r1', 'secp256k1'):
        off_curve = tmp / f'{curve}.pem'
        ec_key(off_curve, curve)
        rejected(curve, 'not an ECDSA P-256', signing_key=off_curve)
    rejected('repo-key', 'inside the repository', signing_key=ROOT / 'no-key.pem')
    rejected('missing-key', 'no private key file', signing_key=tmp / 'missing.pem')
    rejected('damaged-pages', 'bad header or filesystem digest', web_path=variant('bad-web.bin', web[:-1] + b'y'))
    rejected('missing-pages', 'No such file', web_path=tmp / 'missing-web.bin')
    check(sign(app, out, public=None).returncode == 0, 'offline signing with derived public key')
    check(sign(tmp / 'untagged.bin', out).returncode != 0 and manifest.exists(), 'validation before signing keeps prior release')

    pkg = tmp / 'pkg'
    pkg.mkdir()
    factory = b'\x11' * 0x10000 + data
    (pkg / 'factory.bin').write_bytes(factory)
    (pkg / 'webui.bin').write_bytes(web)
    (pkg / 'release.json').write_text(json.dumps({
        'format': 2, 'variant': TARGET, 'sha256': hashlib.sha256(factory).hexdigest(),
        'parts': [{'name': 'cufsonde.bin', 'offset': 0x10000, 'size': len(data)}],
    }))
    result = tmp / 'from-package'
    done = sign(pkg, result, web_path=None)
    check(done.returncode == 0, done.stderr)
    check(asset(result, 'firmware.bin').read_bytes() == data, 'app cut out of factory.bin')
    check(asset(result, 'manifest.txt').read_bytes() == expected, 'same package manifest')
    (pkg / 'factory.bin').write_bytes(factory[:-1] + b'y')
    rejected('bad-package', 'does not match its release.json', pkg, web_path=None)

    def tamper(name, file, edit):
        dest = tmp / name
        shutil.copytree(out, dest)
        path = asset(dest, file)
        path.write_bytes(edit(path.read_bytes()))
        return dest

    bumped = tamper('bumped', 'manifest.txt', lambda b: b.replace(b' prod 8 ', b' prod 9 '))
    check(not verify_openssl(pub, bumped), 'OpenSSL rejects an edited manifest')

    if VERIFIER:
        check(device(pub, out) == (0, len(data), len(web)), 'device accepts both signed files')
        check(device(pub, result, slot=len(data)) == (0, len(data), len(web)), 'app exactly fits')
        check(device(pub, bumped) == (5, 0, 0), 'changed manifest')
        check(device(other_pub, out) == (5, 0, 0), 'wrong key')
        resigned = tamper('resigned', 'manifest.sig', lambda b: b)
        done = run('openssl', 'dgst', '-sha256', '-sign', other, '-out', asset(resigned, 'manifest.sig'),
                   asset(resigned, 'manifest.txt'))
        check(done.returncode == 0 and device(pub, resigned) == (5, 0, 0), 'different signer')
        for label, fn in [
            ('sig-cut', lambda b: b[:-1]), ('sig-long', lambda b: b + bytes(73)),
            ('sig-flip', lambda b: b[:-1] + bytes([b[-1] ^ 1])), ('sig-empty', lambda b: b''),
        ]:
            broken = tamper(label, 'manifest.sig', fn)
            error, fw, page_size = device(pub, broken)
            check(error in (5, 6) and fw == page_size == 0, label)
        for file in ('firmware.bin', 'webui.bin'):
            wrong = tamper(file + '-changed', file, lambda b: b[:4100] + bytes([b[4100] ^ 1]) + b[4101:])
            short = tamper(file + '-short', file, lambda b: b[:-1])
            firmware = len(data) if file == 'webui.bin' else 0
            check(device(pub, wrong) == (10, firmware, 0), 'bad digest: ' + file)
            check(device(pub, short) == (9, firmware, 0), 'short download: ' + file)
        check(device(pub, out, running=8) == (0, 0, 0), 'running sequence')
        check(device(pub, out, running=9) == (0, 0, 0), 'older sequence')
        check(device(pub, out, target='esp32s3-sx1262') == (7, 0, 0), 'wrong target')
        check(device(pub, out, channel='dev') == (7, 0, 0), 'wrong channel')
        check(device(pub, out, slot=len(data) - 1) == (8, 0, 0), 'slot one byte too small')
        for curve in ('secp224r1', 'secp256k1', 'rsa'):
            bad_key = tmp / f'device-{curve}.pem'
            if curve == 'rsa':
                check(run('openssl', 'genpkey', '-algorithm', 'RSA', '-pkeyopt', 'rsa_keygen_bits:2048',
                          '-out', bad_key).returncode == 0, 'create throw-away RSA key')
                bad_pub = bad_key.with_name('rsa-pub.pem')
                check(run('openssl', 'pkey', '-in', bad_key, '-pubout', '-out', bad_pub).returncode == 0, 'RSA public key')
                rejected('rsa-sign', 'not an ECDSA P-256', signing_key=bad_key)
            else:
                bad_pub = ec_key(bad_key, curve)
            forged = tamper(curve + '-forged', 'manifest.sig', lambda b: b)
            check(run('openssl', 'dgst', '-sha256', '-sign', bad_key, '-out', asset(forged, 'manifest.sig'),
                      asset(forged, 'manifest.txt')).returncode == 0, curve + ' signing')
            check(verify_openssl(bad_pub, forged), curve + ' signature itself is valid')
            check(device(bad_pub, forged)[1:] == (0, 0), curve + ' pin rejected')

print(f'CUFSonde signing: {checks} checks passed with OpenSSL' +
      (' and the firmware mbedTLS verifier' if VERIFIER else ' (no firmware mbedTLS verifier found)'))
