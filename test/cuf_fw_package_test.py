# SPDX-License-Identifier: GPL-3.0-or-later
"""Test scripts/fw-package.py on synthetic ESP-IDF build directories. Touches no device.

  python3 test/cuf_fw_package_test.py            synthetic ESP32 and ESP32-S3 layouts
  python3 test/cuf_fw_package_test.py --real [target...]
                                                 also check the packages in flasher/releases (after
                                                 scripts/fw-build.sh + scripts/fw-package.py); default all
Needs a Python with esptool: $CUF_ESPTOOL_PYTHON, this interpreter, PlatformIO's or ESP-IDF's.
"""
import glob, hashlib, json, os, pathlib, struct, subprocess, sys, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
script = root / 'scripts/fw-package.py'
home = pathlib.Path.home()


def find_python(module):
    candidates = [os.environ.get('CUF_ESPTOOL_PYTHON'), sys.executable, str(home / '.platformio/penv/bin/python'),
                  *sorted(glob.glob(str(home / '.espressif/python_env/*/bin/python')))]
    for exe in candidates:
        if exe and pathlib.Path(exe).exists() and subprocess.run([exe, '-c', f'import {module}'], capture_output=True).returncode == 0:
            return exe
    return None


python = find_python('esptool')
assert python, 'no Python with esptool found (pip install esptool, or set CUF_ESPTOOL_PYTHON)'
fs_python = find_python('esptool, littlefs')   # optional: only for the --fs-dir part

APP, STORAGE = 0x10000, 0x30000                # small fixture layout; the script must read it, not assume it
TABLE = [('nvs', 1, 2, 0x9000, 0x5000), ('otadata', 1, 0, 0xe000, 0x2000), ('ota_0', 0, 0x10, APP, 0x10000),
         ('ota_1', 0, 0x11, 0x20000, 0x10000), ('storage', 1, 0x83, STORAGE, 0x20000)]


def image(chip_id, text):
    header = bytearray(24); header[0] = 0xE9; struct.pack_into('<H', header, 12, chip_id)
    return bytes(header) + text


def make_build(base, target, chip, boot_offset, chip_id, freq, cfg, table=TABLE, drivers=()):
    b = base / 'build' / target
    (b / 'bootloader').mkdir(parents=True); (b / 'partition_table').mkdir()
    files = {'bootloader/bootloader.bin': image(chip_id, b'synthetic bootloader ' + target.encode()),
             'partition_table/partition-table.bin': b''.join(
                 struct.pack('<HBBII16sI', 0x50AA, t, s, off, size, name.encode(), 0) for name, t, s, off, size in table
             ).ljust(0xC00, b'\xff'),
             'ota_data_initial.bin': b'\xff' * 0x2000,
             'cufsonde.bin': image(chip_id, b'synthetic app (NOT RF firmware) ' + target.encode())}
    for name, data in files.items():
        (b / name).write_bytes(data)
    entry = lambda off, name: {'offset': hex(off), 'file': name, 'encrypted': 'false'}
    (b / 'flasher_args.json').write_text(json.dumps({
        'flash_settings': {'flash_mode': 'dio', 'flash_size': '4MB', 'flash_freq': freq},
        'flash_files': {hex(boot_offset): 'bootloader/bootloader.bin', hex(APP): 'cufsonde.bin',
                        '0x8000': 'partition_table/partition-table.bin', '0xe000': 'ota_data_initial.bin'},
        'bootloader': entry(boot_offset, 'bootloader/bootloader.bin'), 'app': entry(APP, 'cufsonde.bin'),
        'partition-table': entry(0x8000, 'partition_table/partition-table.bin'),
        'otadata': entry(0xe000, 'ota_data_initial.bin'),
        'extra_esptool_args': {'after': 'hard_reset', 'before': 'default_reset', 'stub': True, 'chip': chip}}))
    (b / 'project_description.json').write_text(json.dumps({
        'project_name': 'cufsonde', 'project_version': '9.8.7-test',
        # As ESP-IDF writes it: the sources compiled into each component of this build.
        'build_component_info': {'radio': {'sources': [f'/src/components/radio/src/{n}' for n in ('radio_factory.cpp', *drivers)]}}}))
    (b / 'sdkconfig').write_text(f'CONFIG_IDF_TARGET="{chip}"\n# CONFIG_XTAL_FREQ_AUTO is not set\n{cfg}\n')
    (base / 'targets').mkdir(exist_ok=True)
    (base / 'targets' / f'{target}.defaults').write_text(f'# Fixture board for {target}.\n# second line\nCONFIG_X=y\n')
    return b, files


def run(base, *args, exe=None):
    return subprocess.run([exe or python, str(script), *args, '--build-root', str(base / 'build'),
                           '--out', str(base / 'out'), '--profiles', str(base / 'targets'),
                           '--tested', str(base / 'tested.json')], capture_output=True, text=True)


def fails(base, target, text, *args, exe=None):
    done = run(base, target, *args, exe=exe)
    assert done.returncode != 0 and text in done.stderr, (text, done.stdout, done.stderr)
    assert not (base / 'out' / target / 'release.json').exists() and not (base / 'out' / target / 'factory.bin').exists(), text
    listed = base / 'out/index.json'
    assert not listed.exists() or target not in [t['variant'] for t in json.loads(listed.read_text())['targets']], text
    assert not list((base / 'out').glob('*/*.tmp')), text


def check(base, target, files, chip, boot_offset, radio, crystal, freq):
    d = base / 'out' / target
    meta, data = json.loads((d / 'release.json').read_text()), (d / 'factory.bin').read_bytes()
    assert {k: meta[k] for k in ('format', 'variant', 'chip', 'version', 'offset', 'radio', 'crystal_mhz')} == {
        'format': 2, 'variant': target, 'chip': chip, 'version': '9.8.7-test', 'offset': 0, 'radio': radio,
        'crystal_mhz': crystal}, meta
    assert meta['label'] == f'{chip} · {radio} · {crystal} MHz crystal' and meta['description'] == f'Fixture board for {target}.'
    assert meta['size'] == len(data) <= 4 << 20 and meta['sha256'] == hashlib.sha256(data).hexdigest()
    app = (d / 'firmware.bin').read_bytes()
    assert app == files['cufsonde.bin'] and meta['update'] == {
        'file': 'firmware.bin', 'size': len(app), 'sha256': hashlib.sha256(app).hexdigest()}
    assert meta['flash'] == {'flash_mode': 'dio', 'flash_size': '4MB', 'flash_freq': freq}
    offsets = {'bootloader/bootloader.bin': boot_offset, 'partition_table/partition-table.bin': 0x8000,
               'ota_data_initial.bin': 0xe000, 'cufsonde.bin': APP}
    for name, off in offsets.items():
        want = files[name]
        # esptool may rewrite the flash-settings bytes (2..3) of the bootloader header only.
        got = data[off:off + len(want)]
        assert got[:2] == want[:2] and got[4:] == want[4:], (target, name)
        assert name == 'bootloader/bootloader.bin' or got == want, (target, name)
    assert data[:boot_offset] == b'\xff' * boot_offset and data[boot_offset] == 0xE9 and data[APP] == 0xE9
    assert sorted((p['name'], p['offset']) for p in meta['parts']) == sorted(
        (pathlib.Path(n).name, o) for n, o in offsets.items())
    assert {k: meta['filesystem'][k] for k in ('partition', 'offset', 'size')} == {
        'partition': 'storage', 'offset': STORAGE, 'size': 0x20000}
    return meta, data


with tempfile.TemporaryDirectory() as td:
    base = pathlib.Path(td)
    a, a_files = make_build(base, 'fix-esp32', 'esp32', 0x1000, 0x0000, '40m', 'CONFIG_XTAL_FREQ=26\nCONFIG_CUF_RADIO_SX127X=y',
                              drivers=('sx127x_core.cpp', 'sx127x.cpp'))
    (base / 'tested.json').write_text(json.dumps({'fix-esp32': [{'board': 'Fixture board', 'result': 'starts'}]}))
    s, s_files = make_build(base, 'fix-s3', 'esp32s3', 0x0, 0x0009, '80m', 'CONFIG_XTAL_FREQ=40\nCONFIG_CUF_RADIO_SX126X=y')

    # Both layouts, packaged by "all" (targets come from the profiles directory).
    done = run(base, 'all'); assert done.returncode == 0, done.stderr
    meta, data = check(base, 'fix-esp32', a_files, 'ESP32', 0x1000, 'SX127x', 26, '40m')
    assert meta['filesystem']['included'] is False and len(data) == APP + len(a_files['cufsonde.bin'])
    meta, data = check(base, 'fix-s3', s_files, 'ESP32-S3', 0x0, 'SX126x', 40, '80m')
    assert meta['filesystem']['included'] is False and 'empty' in meta['filesystem']['note']
    index = json.loads((base / 'out/index.json').read_text())
    assert index['format'] == 2 and [(t['variant'], t['chip'], t['radio'], t['crystal_mhz'], t['version']) for t in index['targets']] == [
        ('fix-esp32', 'ESP32', 'SX127x', 26, '9.8.7-test'), ('fix-s3', 'ESP32-S3', 'SX126x', 40, '9.8.7-test')]
    assert all(t['label'] and t['description'] for t in index['targets'])
    # Installable only when the build compiled a driver for its radio; the reason is plain text for the page.
    esp, s3 = index['targets']
    assert esp['installable'] is True and esp['blocked'] == '' and esp['web_ui'] is False
    assert esp['tested_on'] == [{'board': 'Fixture board', 'result': 'starts'}] and s3['tested_on'] == []
    assert s3['installable'] is False and 'SX126x' in s3['blocked'] and 'cannot receive' in s3['blocked']
    for t in index['targets']:
        meta = json.loads((base / 'out' / t['variant'] / 'release.json').read_text())
        assert all(meta[k] == t[k] for k in ('installable', 'blocked', 'tested_on', 'web_ui')), t
    desc = s / 'project_description.json'; good = desc.read_text()
    desc.write_text(good.replace('radio_factory.cpp"', 'radio_factory.cpp", "/src/components/radio/src/sx126x.cpp"'))
    assert run(base, 'fix-s3').returncode == 0
    assert json.loads((base / 'out/fix-s3/release.json').read_text())['installable'] is True   # the day a driver is built in
    desc.write_text(json.dumps({'project_name': 'cufsonde', 'project_version': '9.8.7-test'}))
    fails(base, 'fix-s3', 'radio driver cannot be checked')
    (base / 'tested.json').write_text('[1]'); desc.write_text(good); fails(base, 'fix-s3', 'invalid')
    (base / 'tested.json').write_text(json.dumps({'fix-esp32': [{'board': 'Fixture board', 'result': 'starts'}]}))
    assert run(base, 'fix-s3').returncode == 0

    # Web UI filesystem at the storage partition offset read from the partition table.
    ui = base / 'ui'; (ui / 'assets').mkdir(parents=True)
    (ui / 'index.html').write_bytes(b'<!doctype html>fixture'); (ui / 'assets/app.js').write_bytes(b'x' * 5000)
    if fs_python:
        done = run(base, 'fix-s3', '--fs-dir', str(ui), exe=fs_python); assert done.returncode == 0, done.stderr
        meta, data = check(base, 'fix-s3', s_files, 'ESP32-S3', 0x0, 'SX126x', 40, '80m')
        assert meta['filesystem']['included'] is True and meta['web_ui'] is True and len(data) == STORAGE + 0x20000
        (base / 'fs.bin').write_bytes(data[STORAGE:])
        back = subprocess.run([fs_python, '-c', 'import sys,littlefs\n'
                               'fs=littlefs.LittleFS(block_size=4096,block_count=32,mount=False)\n'
                               'fs.context.buffer[:]=open(sys.argv[1],"rb").read();fs.mount()\n'
                               'sys.stdout.write(fs.open("index.html","rb").read().decode()+str(len(fs.open("assets/app.js","rb").read())))',
                               str(base / 'fs.bin')], capture_output=True, text=True)
        assert back.stdout == '<!doctype html>fixture5000', back
        # webui.bin: head, then the same image without its empty end.
        pages = (base / 'out/fix-s3/webui.bin').read_bytes(); fs_image = pages[64:]
        assert meta['pages'] == {'file': 'webui.bin', 'size': len(pages), 'sha256': hashlib.sha256(pages).hexdigest()}
        assert pages[:16] == b'CUFW' + struct.pack('<III', 1, len(fs_image), 0) and pages[16:48] == hashlib.sha256(fs_image).digest()
        assert len(fs_image) % 4096 == 0 and fs_image + b'\xff' * (0x20000 - len(fs_image)) == data[STORAGE:]
        (ui / 'big.bin').write_bytes(os.urandom(0x20000))
        fails(base, 'fix-s3', 'does not fit', '--fs-dir', str(ui), exe=fs_python)
        fails(base, 'fix-s3', 'not a directory', '--fs-dir', str(base / 'nothing'), exe=fs_python)
        assert run(base, 'fix-s3').returncode == 0 and not (base / 'out/fix-s3/webui.bin').exists()
        fs_note = 'LittleFS image placed and read back, oversized UI refused'
    else:
        fs_note = 'LittleFS part NOT run (no Python with both esptool and littlefs-python)'

    # Failures are loud and leave no package behind, also when an older package existed.
    app = s / 'cufsonde.bin'; good = app.read_bytes()
    app.unlink(); fails(base, 'fix-s3', 'missing or empty')
    app.write_bytes(good + b'\0' * 0x10000); fails(base, 'fix-s3', 'cufsonde.bin is')       # larger than its OTA slot
    app.write_bytes(good)
    boot = a / 'bootloader/bootloader.bin'; good = boot.read_bytes()
    boot.write_bytes(good + b'\0' * 0x7000); fails(base, 'fix-esp32', 'bootloader.bin is')  # runs into the partition table
    boot.write_bytes(good)
    args = a / 'flasher_args.json'; good = args.read_text()
    args.write_text(good.replace('"esp32"', '"esp32c3"')); fails(base, 'fix-esp32', 'not supported')
    args.write_text(good.replace('"4MB"', '"3MB"')); fails(base, 'fix-esp32', 'unknown flash size')
    args.unlink(); fails(base, 'fix-esp32', 'missing')
    args.write_text(good)
    cfg = a / 'sdkconfig'; good = cfg.read_text()
    cfg.write_text(good.replace('CONFIG_CUF_RADIO_SX127X=y', '')); fails(base, 'fix-esp32', 'CONFIG_CUF_RADIO')
    cfg.write_text(good)
    make_build(base, 'fix-nofs', 'esp32', 0x1000, 0, '40m', 'CONFIG_XTAL_FREQ=40\nCONFIG_CUF_RADIO_SX127X=y', TABLE[:-1],
               drivers=('sx127x.cpp',))
    fails(base, 'fix-nofs', "no 'storage' partition")
    fails(base, 'fix-unbuilt', 'missing')
    fails(base, '../fix-s3', 'bad target name')

    # After the failures above only the still complete package is listed; repackaging restores the other.
    assert run(base, 'fix-s3').returncode == 0
    assert [t['variant'] for t in json.loads((base / 'out/index.json').read_text())['targets']] == ['fix-s3']
    assert run(base, 'fix-esp32').returncode == 0
    assert [t['variant'] for t in json.loads((base / 'out/index.json').read_text())['targets']] == ['fix-esp32', 'fix-s3']
    print(f'CUFSonde fw-package: ESP32 and ESP32-S3 fixture layouts merged at offsets from flasher_args.json, hash and '
          f'metadata match, index lists complete packages and marks the one without a radio driver not installable, 14+ failure cases refused; {fs_note}')

if '--real' in sys.argv[1:]:
    # Real ESP-IDF output: bootloader where each chip's ROM expects it, with that chip's id in the image header.
    expect = {'ESP32': (0x1000, 0x0000), 'ESP32-S3': (0x0, 0x0009)}
    rel = root / 'flasher/releases'
    targets = sys.argv[sys.argv.index('--real') + 1:] or sorted(p.stem for p in (root / 'firmware/targets').glob('*.defaults'))
    index = json.loads((rel / 'index.json').read_text())
    assert set(targets) <= {t['variant'] for t in index['targets']}, index
    for target in targets:
        meta, data = json.loads((rel / target / 'release.json').read_text()), (rel / target / 'factory.bin').read_bytes()
        boot, chip_id = expect[meta['chip']]
        assert meta['variant'] == target and meta['offset'] == 0
        assert meta['size'] == len(data) <= 4 << 20 and meta['sha256'] == hashlib.sha256(data).hexdigest()
        assert data[boot] == 0xE9 and struct.unpack_from('<H', data, boot + 12)[0] == chip_id
        assert data[:boot] == b'\xff' * boot
        assert struct.unpack_from('<H', data, 0x8000)[0] == 0x50AA
        assert data[0x10000] == 0xE9 and struct.unpack_from('<H', data, 0x10000 + 12)[0] == chip_id
        assert target.encode() in data[0x10000:], 'target name not in app'
        print(f'{target}: {meta["chip"]} {meta["version"]} {len(data)} bytes; bootloader magic at {boot:#x}, '
              f'partition table at 0x8000, app at 0x10000, SHA-256 matches release.json')
