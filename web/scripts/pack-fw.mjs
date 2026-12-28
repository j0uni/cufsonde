// SPDX-License-Identifier: GPL-3.0-or-later
// After `vite build`: gzip the web UI for the firmware's LittleFS partition (firmware/www).
// Compressible files are kept only as <name>.gz; the server sends them with
// Content-Encoding: gzip (docs/API.md "Static files"). Fails when the result would not fit.
import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';
import { fileURLToPath } from 'node:url';

const out = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../firmware/www');
const PARTITION = 0xF0000;          // `storage` in firmware/partitions.csv
const BUDGET = PARTITION * 0.6;     // leave room for LittleFS metadata and wear levelling
const BLOCK = 4096;                 // LittleFS block: every file costs at least one
const COMPRESS = new Set(['.html', '.js', '.css', '.json', '.svg', '.txt']);

if (!fs.existsSync(path.join(out, 'index.html'))) {
  console.error(`${out}/index.html missing: run vite build first`);
  process.exit(1);
}

// Licence texts travel with the build, as the BSD and MIT licences ask: of the libraries in the
// pages, and of the code in the firmware that serves them.
const web = path.resolve(out, '../../web');
fs.writeFileSync(path.join(out, 'licenses.txt'), [
  'CUFSonde web UI: GPL-3.0-or-later, see CREDITS.md in the source repository.',
  '', '==== Leaflet 1.9.4 ====', '',
  fs.readFileSync(path.join(web, 'node_modules/leaflet/LICENSE'), 'utf8'),
  '', '==== Leaflet.Marker.SlideTo ====', '',
  fs.readFileSync(path.join(web, 'src/vendor/leaflet-slideto-LICENSE.txt'), 'utf8'),
  ...[['Display font (Adafruit GFX)', 'LICENSE-Arduino_GFX.txt'], ['RS41 data layout (ra-firmware)', 'LICENSE-ra-firmware.txt'],
    ['LittleFS', 'LICENSE-littlefs.txt']].flatMap(([name, file]) =>
    ['', `==== ${name} ====`, '', fs.readFileSync(path.join(web, '../Licenses', file), 'utf8')]),
  '', '==== ESP-IDF, FreeRTOS, lwIP, Mbed TLS ====', '',
  'Their notices: https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32/COPYRIGHT.html',
].join('\n'));

let bytes = 0;
let blocks = 0;
const rows = [];
(function walk(dir) {
  for (const name of fs.readdirSync(dir).sort()) {
    const file = path.join(dir, name);
    if (fs.statSync(file).isDirectory()) { walk(file); continue; }
    let stored = file;
    if (COMPRESS.has(path.extname(name).toLowerCase())) {
      const gz = zlib.gzipSync(fs.readFileSync(file), { level: 9 });
      stored = `${file}.gz`;
      fs.writeFileSync(stored, gz);
      fs.unlinkSync(file);
    }
    const size = fs.statSync(stored).size;
    bytes += size;
    blocks += Math.max(1, Math.ceil(size / BLOCK));
    rows.push(`${String(size).padStart(8)}  ${path.relative(out, stored)}`);
  }
})(out);

console.log(rows.join('\n'));
console.log(`firmware/www: ${rows.length} files, ${bytes} bytes stored, ${blocks * BLOCK} bytes in ${BLOCK}-byte blocks, partition ${PARTITION}`);
if (blocks * BLOCK > BUDGET) {
  console.error(`web UI too large for the storage partition (budget ${Math.round(BUDGET)} bytes)`);
  process.exit(1);
}
