#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sign an ESP application and webui.bin for CUFSonde automatic updates.

Use a package directory, a build directory, a built target name or an app .bin.
With a package the pages are found beside factory.bin. Otherwise pass --pages.
The release identity comes from the signed app, including its ESP version text.
The signing key stays outside the repository.
"""
import argparse
import hashlib
import json
import pathlib
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
TAG = re.compile(rb'CUF-OTA2 ([A-Za-z0-9][A-Za-z0-9-]{0,30}) (prod|dev) (0|[1-9][0-9]{0,9})\n')
# DER SubjectPublicKeyInfo of an uncompressed P-256 point: this header, then 65 bytes.
P256_SPKI = bytes.fromhex('3059301306072a8648ce3d020106082a8648ce3d030107034200')
MAX_SEQUENCE = 2147483647
IMAGE_MAGIC = 0xE9


class SignError(Exception):
    pass


def openssl(*args, data=None):
    try:
        return subprocess.run(['openssl', *args], input=data, capture_output=True)
    except FileNotFoundError:
        raise SignError('openssl not found')


def default_slot_size():
    """Smallest OTA app slot of firmware/partitions.csv."""
    sizes = []
    for line in (ROOT / 'firmware/partitions.csv').read_text().splitlines():
        cols = [c.strip() for c in line.split('#')[0].split(',')]
        if len(cols) >= 5 and cols[1] == 'app' and cols[2].startswith('ota_'):
            sizes.append(int(cols[4], 0))
    if not sizes:
        raise SignError('no OTA app slot in firmware/partitions.csv; give --slot-size')
    return min(sizes)


def find_tag(data):
    found = set(TAG.findall(data))
    if not found:
        return None
    if len(found) > 1:
        raise SignError('image has more than one different release tag')
    variant, channel, sequence = found.pop()
    return variant.decode(), channel.decode(), int(sequence)


def load_image(source):
    """Return (bytes of the app image, where it came from)."""
    path = pathlib.Path(source)
    if not path.exists() and re.fullmatch(r'[a-z0-9][a-z0-9-]*', source):
        path = ROOT / 'firmware/build' / source
    if path.is_file():
        return path.read_bytes(), path
    if (path / 'release.json').is_file():      # package from scripts/fw-package.py
        meta = json.loads((path / 'release.json').read_text())
        whole = (path / 'factory.bin').read_bytes()
        if hashlib.sha256(whole).hexdigest() != meta.get('sha256'):
            raise SignError(f'{path}/factory.bin does not match its release.json')
        for part in meta.get('parts', []):
            data = whole[part['offset']:part['offset'] + part['size']]
            if len(data) == part['size'] and TAG.search(data):
                return data, f"{path}/factory.bin ({part['name']})"
        raise SignError(f'{path}: no part of factory.bin has a release tag '
                        '(build with the release public key and release settings)')
    if (path / 'project_description.json').is_file():   # build directory
        app = path / json.loads((path / 'project_description.json').read_text())['app_bin']
        if not app.is_file():
            raise SignError(f'missing {app} (run scripts/fw-build.sh first)')
        return app.read_bytes(), app
    raise SignError(f'{source}: not an image file, build directory, package directory or built target')


def public_key_of(key):
    """PEM public key of a private key file; refuses anything but ECDSA P-256."""
    done = openssl('pkey', '-in', str(key), '-pubout')
    if done.returncode:
        raise SignError(f'cannot read private key {key}: {done.stderr.decode().strip()}')
    return done.stdout


def spki(pem, what):
    done = openssl('pkey', '-pubin', '-outform', 'DER', data=pem)
    if done.returncode or not done.stdout.startswith(P256_SPKI) or len(done.stdout) != len(P256_SPKI) + 65:
        raise SignError(f'{what} is not an ECDSA P-256 (prime256v1) key in named-curve form '
                        '(make it with: openssl ecparam -name prime256v1 -genkey -noout -out KEY.pem)')
    return done.stdout


def sign(source, key, out, pubkey=None, slot_size=None, pages_path=None):
    key = pathlib.Path(key).resolve()
    if ROOT in key.parents:
        raise SignError(f'{key} is inside the repository; keep the signing key somewhere else')
    if not key.is_file():
        raise SignError(f'no private key file {key}')
    data, origin = load_image(source)
    tag = find_tag(data)
    if tag is None:
        raise SignError(f'{origin} has no release tag: it was not built with the release public key '
                        'and release settings, so no device would take it')
    variant, channel, sequence = tag
    if not 0 < sequence <= MAX_SEQUENCE:
        raise SignError(f'release sequence {sequence} in the image: set CONFIG_CUF_OTA_SEQUENCE to 1 or more')
    if len(data) < 352 or data[0] != IMAGE_MAGIC or data[32:36] != bytes.fromhex('3254cdab'):
        raise SignError(f'{origin} is not an ESP application image')
    version = data[48:80].split(b'\0', 1)[0]
    if not re.fullmatch(rb'[A-Za-z0-9][A-Za-z0-9.+_-]{0,30}', version):
        raise SignError(f'{origin} has an invalid firmware version')
    if data[288:292] != b'CUFT' or data[292:324].split(b'\0', 1)[0] != variant.encode():
        raise SignError(f'{origin} has a target mark that differs from its release identity')
    pages = pathlib.Path(pages_path or pathlib.Path(source) / 'webui.bin').read_bytes()
    if (len(pages) <= 64 or pages[:8] != b'CUFW\x01\0\0\0' or
            int.from_bytes(pages[8:12], 'little') != len(pages) - 64 or (len(pages) - 64) % 4096 or
            pages[16:48] != hashlib.sha256(pages[64:]).digest()):
        raise SignError('webui.bin has a bad header or filesystem digest')
    limit = slot_size if slot_size is not None else default_slot_size()
    if not 0 < len(data) <= limit:
        raise SignError(f'image is {len(data)} bytes, the app slot holds {limit}')

    if len(pages) > min(default_slot_size(), 0xF0000 + 64):
        raise SignError('webui.bin is too large for the receiver')

    signer = public_key_of(key)
    signer_spki = spki(signer, f'{key}')
    if pubkey is not None:
        if spki(pathlib.Path(pubkey).read_bytes(), f'{pubkey}') != signer_spki:
            raise SignError(f'{key} is not the private key of the pinned public key {pubkey}')

    manifest = (f'CUF2 {variant} {channel} {sequence} {version.decode()} '
                f'{len(data)} {hashlib.sha256(data).hexdigest()} '
                f'{len(pages)} {hashlib.sha256(pages).hexdigest()}\n').encode()
    if len(manifest) > 255:
        raise SignError('manifest line too long')
    out = pathlib.Path(out)
    out.mkdir(parents=True, exist_ok=True)
    names = [out / f'{variant}-{name}' for name in ('manifest.txt', 'manifest.sig', 'firmware.bin', 'webui.bin')]
    for name in names:      # a failed run must not leave an older release looking current
        name.unlink(missing_ok=True)
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)
        (tmp / 'manifest.txt').write_bytes(manifest)
        (tmp / 'public.pem').write_bytes(pathlib.Path(pubkey).read_bytes() if pubkey else signer)
        done = openssl('dgst', '-sha256', '-sign', str(key), '-out', str(tmp / 'manifest.sig'), str(tmp / 'manifest.txt'))
        if done.returncode:
            raise SignError(f'signing failed: {done.stderr.decode().strip()}')
        signature = (tmp / 'manifest.sig').read_bytes()
        check = openssl('dgst', '-sha256', '-verify', str(tmp / 'public.pem'), '-signature',
                        str(tmp / 'manifest.sig'), str(tmp / 'manifest.txt'))
        if check.returncode or not 8 <= len(signature) <= 72 or signature[0] != 0x30:
            raise SignError('the signature just made does not verify as DER ECDSA P-256')
    manifest_path, sig_path, fw_path, pages_path = names
    fw_path.write_bytes(data)
    pages_path.write_bytes(pages)
    sig_path.write_bytes(signature)
    manifest_path.write_bytes(manifest)
    return manifest.decode()


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('image', help='target name, build directory, fw-package.py directory, or app .bin')
    p.add_argument('--key', required=True, type=pathlib.Path, help='existing ECDSA P-256 private key (PEM), outside the repository')
    p.add_argument('--out', required=True, type=pathlib.Path, help='directory for target-prefixed release files')
    p.add_argument('--pages', type=pathlib.Path, help='webui.bin, from the package directory by default')
    p.add_argument('--pubkey', type=pathlib.Path, help='public key pinned in the firmware; signing stops if --key is not its pair')
    p.add_argument('--slot-size', type=lambda s: int(s, 0), help='app slot size in bytes (default: firmware/partitions.csv)')
    a = p.parse_args()
    try:
        line = sign(a.image, a.key, a.out, a.pubkey, a.slot_size, a.pages)
    except (SignError, OSError, ValueError, KeyError) as e:
        sys.exit(f'fw-sign: {e}')
    print(f'{a.out}: {line.strip()}')
    if a.pubkey is None:
        print('fw-sign: no --pubkey given: not checked against the key pinned in the firmware', file=sys.stderr)


if __name__ == '__main__':
    main()
