#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Package finished CUFSonde 0.2 (ESP-IDF) builds for the browser USB installer.

Usage: scripts/fw-package.py <target>|all [--fs-dir DIR] [--tested FILE]

Reads firmware/build/<target>/ (made by scripts/fw-build.sh) and writes
flasher/releases/<target>/factory.bin (complete USB installation), firmware.bin (the
application alone, for an update over Wi-Fi), with --fs-dir webui.bin (the web pages alone,
for the same), release.json and flasher/releases/index.json.
Offsets, chip and flash settings come from that build's flasher_args.json and
partition table, never from a per-chip table here. Whether the package can receive at
all ("installable") comes from the sources that build compiled into its radio component;
the boards it has run on come from scripts/fw-tested.json. Never flashes hardware.
Run it with a Python that has esptool (the ESP-IDF environment has one).
"""
import argparse
import hashlib
import json
import pathlib
import re
import struct
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
# ESP Web Tools "chipFamily" spelling for the chips this firmware supports.
CHIP_FAMILY = {'esp32': 'ESP32', 'esp32s3': 'ESP32-S3'}
FLASH_SIZES = {'1MB': 1 << 20, '2MB': 2 << 20, '4MB': 4 << 20, '8MB': 8 << 20, '16MB': 16 << 20}
RADIOS = {'CONFIG_CUF_RADIO_SX127X': 'SX127x', 'CONFIG_CUF_RADIO_SX126X': 'SX126x'}
RADIO_COMPONENT = 'radio'    # firmware/components/radio: its driver sources are named after the chip
FS_PARTITION = 'storage'
FS_BLOCK = 4096


class PackageError(Exception):
    pass


def read_json(path):
    if not path.is_file():
        raise PackageError(f'missing {path} (run scripts/fw-build.sh first)')
    try:
        return json.loads(path.read_text())
    except ValueError as e:
        raise PackageError(f'invalid JSON in {path}: {e}')


def read_partitions(path):
    """Parse a binary ESP-IDF partition table into {name: (type, subtype, offset, size)}."""
    data = path.read_bytes()
    parts = {}
    for pos in range(0, len(data) - 31, 32):
        magic, ptype, subtype, offset, size, name, _flags = struct.unpack('<HBBII16sI', data[pos:pos + 32])
        if magic != 0x50AA:
            break
        parts[name.split(b'\0')[0].decode()] = (ptype, subtype, offset, size)
    if not parts:
        raise PackageError(f'no partitions found in {path}')
    return parts


def read_sdkconfig(path):
    if not path.is_file():
        raise PackageError(f'missing {path}')
    cfg = {}
    for line in path.read_text().splitlines():
        m = re.match(r'(CONFIG_\w+)=(.*)$', line)
        if m:
            cfg[m.group(1)] = m.group(2).strip('"')
    return cfg


def profile_description(profiles, target):
    """First comment line of firmware/targets/<target>.defaults: the board wording."""
    path = profiles / f'{target}.defaults'
    if path.is_file():
        for line in path.read_text().splitlines():
            if line.startswith('#'):
                return line.lstrip('# ').strip()
    return ''


def has_radio_driver(project, radio, target):
    """True when this build compiled a driver for its radio chip (a source named sx127x*/sx126x*)."""
    try:
        sources = project['build_component_info'][RADIO_COMPONENT]['sources']
    except (KeyError, TypeError):
        raise PackageError(f'{target}: project_description.json does not list the sources of the '
                           f'{RADIO_COMPONENT!r} component, so the radio driver cannot be checked')
    return any(pathlib.PurePath(s).name.lower().startswith(radio.lower()) for s in sources)


def read_tested(path, target):
    """Boards this target has run on: [{"board": ..., "result": ...}] from scripts/fw-tested.json."""
    if path is None or not path.is_file():
        return []
    try:
        rows = json.loads(path.read_text()).get(target, [])
        return [{'board': str(r['board']), 'result': str(r.get('result', ''))} for r in rows]
    except (ValueError, KeyError, TypeError, AttributeError) as e:
        raise PackageError(f'invalid {path}: {e!r}')


def make_littlefs(src, size, out):
    if not src.is_dir():
        raise PackageError(f'--fs-dir {src} is not a directory')
    files = sorted(p for p in src.rglob('*') if p.is_file())
    if not files:
        raise PackageError(f'--fs-dir {src} has no files')
    try:
        from littlefs import LittleFS, LittleFSError
    except ImportError:
        raise PackageError('--fs-dir needs the littlefs-python module in this Python (pip install littlefs-python)')
    fs = LittleFS(block_size=FS_BLOCK, block_count=size // FS_BLOCK)
    try:
        for path in files:
            rel = path.relative_to(src).as_posix()
            if '/' in rel:
                fs.makedirs(rel.rsplit('/', 1)[0], exist_ok=True)
            with fs.open(rel, 'wb') as f:
                f.write(path.read_bytes())
    except (LittleFSError, OSError) as e:
        raise PackageError(f'{src} does not fit the {size}-byte {FS_PARTITION} partition: {e}')
    out.write_bytes(bytes(fs.context.buffer))
    return len(files)


def pages_file(image):
    """webui.bin for POST /api/pages: the head described in cuf/local_update.hpp, then the
    LittleFS image up to its last used block (the receiver erases the rest)."""
    used = len(image.rstrip(b'\xff'))
    image = image[:-(-used // FS_BLOCK) * FS_BLOCK]
    return struct.pack('<4sIII32s16x', b'CUFW', 1, len(image), 0, hashlib.sha256(image).digest()) + image


def merge(chip, settings, parts, out):
    version = subprocess.run([sys.executable, '-c', 'import esptool; print(esptool.__version__)'],
                             capture_output=True, text=True)
    if version.returncode:
        raise PackageError(f'{sys.executable} has no esptool; use the ESP-IDF Python environment')
    old = int(version.stdout.split('.')[0]) < 5      # esptool 4 spells commands and options with '_'
    name = (lambda s: s[:2] + s[2:].replace('-', '_')) if old else (lambda s: s)
    cmd = [sys.executable, '-m', 'esptool', '--chip', chip, name('merge-bin'), '-o', str(out),
           name('--flash-mode'), settings['flash_mode'], name('--flash-size'), settings['flash_size'],
           name('--flash-freq'), settings['flash_freq']]
    for offset, path, _ in parts:
        cmd += [hex(offset), str(path)]
    done = subprocess.run(cmd, capture_output=True, text=True)
    if done.returncode or not out.is_file():
        raise PackageError(f'esptool merge-bin failed:\n{done.stdout}{done.stderr}')


def package(target, build_root, out_root, profiles, fs_dir, tested=None):
    build = build_root / target
    out_dir = out_root / target
    for stale in ('release.json', 'factory.bin', 'firmware.bin', 'webui.bin'):   # a failed run must not leave an older package looking current
        (out_dir / stale).unlink(missing_ok=True)
    args = read_json(build / 'flasher_args.json')
    project = read_json(build / 'project_description.json')
    cfg = read_sdkconfig(build / 'sdkconfig')
    try:
        chip = args['extra_esptool_args']['chip']
        settings = {k: args['flash_settings'][k] for k in ('flash_mode', 'flash_size', 'flash_freq')}
        named = {k: (int(args[k]['offset'], 0), args[k]['file']) for k in ('bootloader', 'partition-table', 'app')}
        files = {int(offset, 0): build / name for offset, name in args['flash_files'].items()}
        version = project['project_version']
    except (KeyError, TypeError, ValueError) as e:
        raise PackageError(f'{build}: unexpected flasher_args.json/project_description.json ({e!r})')
    if chip not in CHIP_FAMILY:
        raise PackageError(f'{target}: chip {chip!r} is not supported by the installer')
    if settings['flash_size'] not in FLASH_SIZES:
        raise PackageError(f'{target}: unknown flash size {settings["flash_size"]!r}')
    flash_size = FLASH_SIZES[settings['flash_size']]
    for key, (offset, name) in named.items():
        if files.get(offset) != build / name:
            raise PackageError(f'{target}: {key} at {offset:#x} is not in flash_files')
    for path in files.values():
        if not path.is_file() or path.stat().st_size == 0:
            raise PackageError(f'{target}: missing or empty {path}')

    table = read_partitions(build / named['partition-table'][1])
    app_offset = named['app'][0]
    app_slot = next((p for p in table.values() if p[0] == 0 and p[2] == app_offset), None)
    if app_slot is None:
        raise PackageError(f'{target}: no app partition at {app_offset:#x}')
    if FS_PARTITION not in table:
        raise PackageError(f'{target}: no {FS_PARTITION!r} partition in the partition table')
    fs_offset, fs_size = table[FS_PARTITION][2:]

    radio = next((label for key, label in RADIOS.items() if cfg.get(key) == 'y'), None)
    if radio is None:
        raise PackageError(f'{target}: no CONFIG_CUF_RADIO_* selected in sdkconfig')
    try:
        crystal = int(cfg['CONFIG_XTAL_FREQ'])
    except (KeyError, ValueError):
        raise PackageError(f'{target}: no CONFIG_XTAL_FREQ in sdkconfig')
    family = CHIP_FAMILY[chip]
    installable = has_radio_driver(project, radio, target)
    blocked = '' if installable else (f'This build has no driver for the {radio} radio yet, '
                                      'so it cannot receive anything.')
    tested_on = read_tested(tested, target)

    out_dir.mkdir(parents=True, exist_ok=True)
    tmp, fs_tmp = out_dir / 'factory.tmp', out_dir / 'littlefs.tmp'
    try:
        parts = [(offset, path, path.stat().st_size) for offset, path in files.items()]
        filesystem = {'partition': FS_PARTITION, 'offset': fs_offset, 'size': fs_size, 'included': False,
                      'note': 'No web UI packaged: the partition is left empty (erased).'}
        if fs_dir is not None:
            count = make_littlefs(fs_dir, fs_size, fs_tmp)
            parts.append((fs_offset, fs_tmp, fs_size))
            filesystem.update(included=True, note=f'LittleFS image with {count} files.')
        parts.sort()
        # Every part must end before the next one starts, inside its partition and inside the flash.
        limits = {app_offset: app_offset + app_slot[3]}
        for (offset, path, size), following in zip(parts, parts[1:] + [(flash_size, None, 0)]):
            end = min(following[0], limits.get(offset, flash_size))
            if offset + size > end:
                raise PackageError(f'{target}: {path.name} is {size} bytes at {offset:#x}, only {end - offset} fit')
        merge(chip, settings, parts, tmp)
        data = tmp.read_bytes()
        if len(data) > flash_size:
            raise PackageError(f'{target}: merged image is {len(data)} bytes, flash is {flash_size}')
        for offset, path, _ in parts:
            # merge-bin only rewrites the flash-settings bytes of the bootloader header.
            head = path.read_bytes()[:64]
            if offset != named['bootloader'][0] and data[offset:offset + len(head)] != head:
                raise PackageError(f'{target}: {path.name} is not at {offset:#x} in the merged image')
        tmp.replace(out_dir / 'factory.bin')
        app = files[app_offset].read_bytes()
        (out_dir / 'firmware.bin').write_bytes(app)
        pages = pages_file(fs_tmp.read_bytes()) if fs_dir is not None else b''
        if pages:
            (out_dir / 'webui.bin').write_bytes(pages)
    finally:
        tmp.unlink(missing_ok=True)
        fs_tmp.unlink(missing_ok=True)

    meta = {
        'format': 2,
        'variant': target,
        'chip': family,
        'version': version,
        'offset': 0,
        'size': len(data),
        'sha256': hashlib.sha256(data).hexdigest(),
        'update': {'file': 'firmware.bin', 'size': len(app), 'sha256': hashlib.sha256(app).hexdigest()},
        'label': f'{family} · {radio} · {crystal} MHz crystal',
        'description': profile_description(profiles, target),
        'radio': radio,
        'crystal_mhz': crystal,
        'installable': installable,
        'blocked': blocked,
        'tested_on': tested_on,
        'web_ui': filesystem['included'],
        'flash': settings,
        'parts': [{'name': path.name, 'offset': offset, 'size': size} for offset, path, size in parts
                  if path != fs_tmp],
        'filesystem': filesystem,
    }
    if pages:
        meta['pages'] = {'file': 'webui.bin', 'size': len(pages), 'sha256': hashlib.sha256(pages).hexdigest()}
    (out_dir / 'release.json').write_text(json.dumps(meta, indent=2) + '\n')
    return meta


def write_index(out_root):
    """List every complete package under out_root, so the page never hard-codes targets."""
    keys = ('variant', 'chip', 'label', 'description', 'radio', 'crystal_mhz', 'version',
            'installable', 'blocked', 'tested_on', 'web_ui')
    targets = []
    for path in sorted(out_root.glob('*/release.json')):
        meta = json.loads(path.read_text())
        if (meta.get('format') == 2 and meta.get('variant') == path.parent.name and all(k in meta for k in keys)
                and (path.parent / 'factory.bin').is_file()):
            targets.append({k: meta[k] for k in keys})
    (out_root / 'index.json').write_text(json.dumps({'format': 2, 'targets': targets}, indent=2) + '\n')
    return targets


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('target', help='a target built into firmware/build/, or "all"')
    p.add_argument('--fs-dir', type=pathlib.Path,
                   help=f'directory to pack as LittleFS into the {FS_PARTITION} partition (default: leave it empty)')
    p.add_argument('--tested', type=pathlib.Path, default=ROOT / 'scripts/fw-tested.json',
                   help='JSON file naming the boards each target has run on')
    p.add_argument('--build-root', type=pathlib.Path, default=ROOT / 'firmware/build')
    p.add_argument('--out', type=pathlib.Path, default=ROOT / 'flasher/releases')
    p.add_argument('--profiles', type=pathlib.Path, default=ROOT / 'firmware/targets')
    a = p.parse_args()
    try:
        if a.target == 'all':
            targets = sorted(f.stem for f in a.profiles.glob('*.defaults'))
            if not targets:
                raise PackageError(f'no target profiles in {a.profiles}')
        elif re.fullmatch(r'[a-z0-9][a-z0-9-]*', a.target):
            targets = [a.target]
        else:
            raise PackageError(f'bad target name {a.target!r}')
        for target in targets:
            meta = package(target, a.build_root, a.out, a.profiles, a.fs_dir, a.tested)
            print(f'{target}: {meta["chip"]} {meta["version"]} {meta["size"]} bytes sha256 {meta["sha256"]}'
                  f'{"" if meta["filesystem"]["included"] else " (no web UI filesystem)"}'
                  f'{"" if meta["installable"] else " (NOT installable: no radio driver)"}')
    except PackageError as e:
        sys.exit(f'fw-package: {e}')
    finally:
        if a.out.is_dir():
            listed = write_index(a.out)
            print(f'index.json: {", ".join(t["variant"] for t in listed) or "(empty)"}')


if __name__ == '__main__':
    main()
