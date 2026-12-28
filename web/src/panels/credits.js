// SPDX-License-Identifier: GPL-3.0-or-later
// Credits: whose work the receiver is built on, and under which licences.

import { esc, pageHead } from '../ui.js';

const SOURCES = [
  ['rdz_ttgo_sonde', 'Hansi Reiser (DL9RDZ) and contributors',
    'CUFSonde started as a fork of it. Decoders for RS41, RS92, DFM, M10/M20 and MP3-H1, the SX127x radio code, the telemetry format, the scan and the SondeHub frequency import follow it.',
    'GPL-2.0-or-later'],
  ['rs1729/RS', 'Zilog80',
    'RS92 GPS position solution, parts of the DFM and Meteomodem decoding, RS41 field positions (rs41mod).',
    'GPL-3.0'],
  ['ra-firmware', 'einergehtnochrein',
    'RS41 sub-frame layout, temperature and humidity formulas.',
    'BSD-3-Clause'],
  ['dxlAPRS', 'Christian Rabler (OE5DXL)',
    'Vaisala Reed-Solomon and frame handling, geodesy.',
    'GPL-2.0-or-later'],
  ['Reed-Solomon decoder', 'Phil Karn (KA9Q), Hannes Schmelzer (OE5HPM)',
    'Error correction of the RS41 and RS92 frames.',
    'LGPL-2.1-or-later'],
  ['SX1278 library', 'Wireless Open Source / pdelmo',
    'Basis of the SX127x register sequences.',
    'LGPL-2.1-or-later'],
  ['ESP-IDF', 'Espressif Systems',
    'The framework the firmware is built on.',
    'Apache-2.0'],
  ['Leaflet, Leaflet.Marker.SlideTo', 'Volodymyr Agafonkin and contributors; Iván Sánchez Ortega',
    'The map of this web page.',
    'BSD-2-Clause, Beer-ware'],
  ['ESP mDNS', 'Espressif Systems',
    'Lets the Android app find the receiver.',
    'Apache-2.0'],
  ['Open-Meteo.com', 'Open-Meteo and the national weather services',
    'Wind forecast for the landing prediction, when it is chosen.',
    'data CC BY 4.0'],
  ['NOAA National Geodetic Survey', 'NOAA CORS Network',
    'Broadcast orbits of the GPS satellites, for the RS92.',
    'public domain'],
  ['SondeHub', 'SondeHub contributors',
    'List of sondes flying nearby, when the import is switched on.',
    'data CC BY-SA 2.0'],
];

export function mountCredits(root) {
  root.innerHTML = `
    ${pageHead('Credits', 'CUFSonde is a radiosonde receiver by OH3CUF. It is free software under the GNU GPL v3 or later, and it reuses proven code from these projects.')}
    <dl class="credits-list">
      ${SOURCES.map(([name, by, what, licence]) => `<div><dt>${esc(name)}</dt><dd class="credits-by">${esc(by)}</dd><dd>${esc(what)}</dd><dd class="credits-by">Licence: ${esc(licence)}</dd></div>`).join('')}
    </dl>
    <section class="block">
      <h2>Licence texts</h2>
      <p><a href="/licenses.txt" target="_blank" rel="noopener">Licences of the libraries in the pages and the firmware</a></p>
      <p class="note">CREDITS.md in the source code lists the ported code file by file; its Licenses folder has the full texts.</p>
    </section>`;
}
