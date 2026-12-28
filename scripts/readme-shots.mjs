// SPDX-License-Identifier: GPL-3.0-or-later
// Takes the pictures of README.md from the built web UI with the mock API (synthetic data).
// Usage: npm --prefix web run build
//        PLAYWRIGHT_MODULE=<path to playwright> node scripts/readme-shots.mjs [output directory]
import { createRequire } from 'node:module';
import { mkdir, writeFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { startServer } from '../web/mock/serve.mjs';

const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_MODULE || 'playwright');
const out = process.argv[2] || fileURLToPath(new URL('../docs/images/', import.meta.url));
await mkdir(out, { recursive: true });
const browser = await chromium.launch();
const PHONE = { width: 390, height: 844 };

/** One page of the UI while the example sonde comes down past the receiver. */
async function shoot(hash, { size = PHONE, dark = false, seconds = 250, start = {}, before } = {}) {
  const { url, mock, close } = await startServer({ mockOptions: { tickMs: 20 } });
  mock.stop();
  mock.setSonde({ ser: 'T1234567', id: 'T1234567', lat: 60.4805, lon: 23.752, alt: 2450, vs: -6.3, hs: 13.4, rssi: -82.5, ...start });
  const phone = size.width < 600;
  const context = await browser.newContext({ viewport: size, deviceScaleFactor: 2, isMobile: phone, hasTouch: phone, colorScheme: dark ? 'dark' : 'light' });
  const page = await context.newPage();
  page.on('pageerror', (e) => { throw e; });
  await page.goto(`${url}/${hash}`);
  await page.waitForFunction(() => !/Connecting/.test(document.querySelector('#radio-title').textContent));
  for (let i = 0; i < seconds; i++) { mock.step(); if (i % 5 === 0) await page.waitForTimeout(15); }
  if (before) await before(page, mock);
  await page.waitForTimeout(400);
  await page.evaluate(() => document.getAnimations().forEach((a) => a.finish()));
  const png = await page.screenshot();
  await context.close();
  await close();
  return png;
}

/** Contour lines of a made-up terrain (marching squares), as one SVG path per level. */
function contours(w, h) {
  const step = 10;
  const hills = [[0.06, 0.2, 230, 1], [0.3, 0.98, 260, 0.9], [0.52, -0.05, 210, 0.8], [0.72, 0.75, 300, 1.1], [0.97, 0.12, 270, 1], [0.36, 0.35, 160, -0.6], [0.9, 1.02, 180, 0.6]];
  const z = (x, y) => hills.reduce((s, [cx, cy, r, a]) => s + a * Math.exp(-(((x - cx * w) * 0.8) ** 2 + (y - cy * h) ** 2) / (2 * r * r)), 0)
    + 0.05 * Math.sin(x / 47 + y / 90) + 0.04 * Math.cos(y / 39 - x / 120);
  let svg = '';
  for (let n = -4; n < 16; n++) {
    const level = n * 0.095;
    let d = '';
    for (let y = 0; y < h; y += step) for (let x = 0; x < w; x += step) {
      const c = [[x, y], [x + step, y], [x + step, y + step], [x, y + step]].map(([a, b]) => [a, b, z(a, b) - level]);
      const cut = [];
      for (let i = 0; i < 4; i++) {
        const [p, q] = [c[i], c[(i + 1) % 4]];
        if (p[2] < 0 !== q[2] < 0) { const t = p[2] / (p[2] - q[2]); cut.push(`${(p[0] + t * (q[0] - p[0])).toFixed(1)} ${(p[1] + t * (q[1] - p[1])).toFixed(1)}`); }
      }
      for (let i = 0; i + 1 < cut.length; i += 2) d += `M${cut[i]}L${cut[i + 1]}`;
    }
    svg += `<path d="${d}" stroke-width="${n % 5 ? 1.2 : 2.4}"/>`;
  }
  return svg;
}

/** Phones side by side on a piece of orienteering map. */
async function board(file, shots, { w, h, phone, tops }) {
  const north = Array.from({ length: Math.ceil(w / 250) }, (_, i) => `<path d="M${125 + i * 250} 0V${h}"/>`).join('');
  const gap = (w - shots.length * phone) / (shots.length + 1);
  const html = `<!doctype html><style>
    body{margin:0;width:${w}px;height:${h}px;position:relative;overflow:hidden;background:#fdfdf8}
    svg{position:absolute;inset:0}
    img{position:absolute;width:${phone}px;border:9px solid #161616;border-radius:38px;box-sizing:border-box;background:#161616}
  </style><svg width="${w}" height="${h}" fill="none" stroke-linecap="round">
    <g stroke="#a8541a" opacity=".5">${contours(w, h)}</g><g stroke="#0a6fb0" opacity=".45" stroke-width="1.5">${north}</g>
  </svg>${shots.map((s, i) => `<img src="data:image/png;base64,${s.toString('base64')}" style="left:${gap + i * (phone + gap)}px;top:${tops[i]}px">`).join('')}`;
  const page = await browser.newPage({ viewport: { width: w, height: h }, deviceScaleFactor: 1.5 });
  await page.setContent(html);
  await page.waitForTimeout(200);
  await writeFile(`${out}/${file}`, await page.screenshot());
  await page.close();
}

const spectrum = (page, mock) => page.evaluate(() => fetch('/api/control', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{"cmd":"spectrum"}' }))
  .then(async () => { mock.step(); await page.waitForTimeout(200); });

const closer = (steps) => async (page) => {
  for (let i = 0; i < steps; i++) { await page.click('.leaflet-control-zoom-in'); await page.waitForTimeout(400); }
};

const toSatellites = (page) => page.evaluate(() => {
  const h = [...document.querySelectorAll('#panel-sonde h2, #panel-sonde h3')].find((e) => /GNSS/.test(e.textContent));
  h.scrollIntoView({ block: 'start', behavior: 'instant' });
});

const [sondes, hunt, map, details, sweep, night, desktop] = await Promise.all([
  shoot('#decoder'),
  shoot('#hunt/T1234567'),
  shoot('#map', { before: closer(2) }),
  shoot('#sonde/T1234567', { before: toSatellites }),
  shoot('#control', { before: spectrum }),
  shoot('#hunt/T1234567', { dark: true }),
  shoot('#map', { size: { width: 1280, height: 760 }, before: closer(2) }),
]);
await board('hero.png', [sondes, hunt, map], { w: 1400, h: 900, phone: 372, tops: [70, 36, 70] });
await board('more.png', [details, sweep, night], { w: 1400, h: 900, phone: 372, tops: [48, 48, 48] });
await writeFile(`${out}/desktop.png`, desktop);
await browser.close();
