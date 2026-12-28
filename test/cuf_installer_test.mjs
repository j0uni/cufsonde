// SPDX-License-Identifier: GPL-3.0-or-later
// Mock-browser test of flasher/index.html + install.js. Every request is answered here:
// no web server, no serial port, no device. Images are synthetic, not RF firmware.
import {createRequire} from 'node:module';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import crypto from 'node:crypto';
import path from 'node:path';

const require = createRequire(import.meta.url), {chromium} = require(process.env.PLAYWRIGHT_MODULE || 'playwright');
const root = path.resolve(import.meta.dirname, '../flasher');
const origin = 'http://localhost:8765';

// Synthetic merged images: an ESP image header (magic 0xE9, chip id at +12) where each chip's bootloader lives.
function image(bootOffset, chipId, text) {
  const header = Buffer.alloc(24); header[0] = 0xE9; header.writeUInt16LE(chipId, 12);
  return Buffer.concat([Buffer.alloc(bootOffset, 0xFF), header, Buffer.from(text)]);
}
const esp32 = image(0x1000, 0x0000, 'synthetic ESP32 image (NOT RF firmware)');
const s3 = image(0x0, 0x0009, 'synthetic ESP32-S3 image (NOT RF firmware)');
const sha = b => crypto.createHash('sha256').update(b).digest('hex');
const entry = (variant, chip, radio, crystal_mhz) => ({variant, chip, radio, crystal_mhz, version: 'test',
  label: `${chip} · ${radio} · ${crystal_mhz} MHz crystal`, description: `Fixture board for ${variant}.`,
  installable: true, blocked: '', tested_on: [], web_ui: true});
const meta = (e, body) => ({format: 2, ...e, offset: 0, size: body.length, sha256: sha(body)});
const A = {...entry('esp32-sx127x-40', 'ESP32', 'SX127x', 40), tested_on: [{board: 'Fixture T-Beam', result: 'starts'}]},
  B = {...entry('esp32s3-fixture', 'ESP32-S3', 'SX126x', 40), web_ui: false};
// As scripts/fw-package.py lists a build without a driver for its radio: shown, with the reason, not installable.
const NO_DRIVER = {...entry('esp32s3-sx1262', 'ESP32-S3', 'SX126x', 40), installable: false,
  blocked: 'This build has no driver for the SX126x radio yet, so it cannot receive anything.'};

// What the fake origin serves; tests below change it between clicks.
let index, releases;
function publish() {
  index = {format: 2, targets: [A, B, NO_DRIVER,
    {...entry('esp32-old-list', 'ESP32', 'SX127x', 40), installable: undefined},   // no verdict from the packaging script: not listed
    {...entry('esp8266-old', 'ESP8266', 'SX127x', 26)},          // unknown chip family: must not be listed
    {...entry('../escape', 'ESP32', 'SX127x', 40)}]};            // unsafe name: must not be listed
  releases = {[A.variant]: {meta: meta(A, esp32), body: esp32}, [B.variant]: {meta: meta(B, s3), body: s3},
    [NO_DRIVER.variant]: {meta: meta(NO_DRIVER, s3), body: s3}};
}
publish();

const browser = await chromium.launch({headless: true, executablePath: process.env.CHROMIUM_EXECUTABLE || undefined});
const context = await browser.newContext({viewport: {width: 390, height: 844}});
const foreign = [];
await context.addInitScript(() => Object.defineProperty(navigator, 'serial', {value: {}, configurable: true}));
await context.route('**/*', async r => {
  const url = new URL(r.request().url());
  if (url.origin !== origin) { foreign.push(url.href); return r.abort(); }
  const p = url.pathname, rel = p.match(/^\/releases\/([^/]+)\/(release\.json|factory\.bin)$/);
  if (p.endsWith('/vendor/esp-web-tools/install-button.js'))
    return r.fulfill({contentType: 'text/javascript', body: 'customElements.define("esp-web-install-button", class extends HTMLElement {})'});
  if (p === '/releases/index.json') return index ? r.fulfill({json: index}) : r.fulfill({status: 404, body: ''});
  if (rel) {
    const found = releases[rel[1]];
    if (!found) return r.fulfill({status: 404, body: ''});
    return rel[2] === 'release.json' ? r.fulfill({json: found.meta}) : r.fulfill({body: found.body, contentType: 'application/octet-stream'});
  }
  return r.fulfill({body: await fs.readFile(path.join(root, p === '/' ? 'index.html' : p)),
    contentType: p.endsWith('.js') ? 'text/javascript' : p.endsWith('.css') ? 'text/css' : p.endsWith('.svg') ? 'image/svg+xml' : 'text/html'});
});

try {
  const page = await context.newPage();
  const errors = []; page.on('pageerror', e => errors.push(e.message));
  const open = async () => { await page.goto(origin + '/'); await page.waitForFunction(() => !document.querySelector('#list-status').textContent.includes('Loading')); };
  const choose = async variant => {
    await page.locator('#by-package').evaluate(d => { d.open = true; });
    await page.locator(`input[name=package][value="${variant}"]`).check();
  };
  const check = async variant => { await choose(variant); await page.locator('#accept').check(); await page.locator('#prepare').click(); };
  const rejected = async text => {
    await page.waitForFunction(t => document.querySelector('#status').textContent.includes(t), text);
    assert.ok(await page.locator('#install').isHidden(), text);
    assert.equal(await page.locator('#installer').getAttribute('manifest'), null, text);
  };
  const handedOver = () => page.evaluate(async () => {
    const manifest = await fetch(document.querySelector('#installer').getAttribute('manifest')).then(r => r.json());
    const part = manifest.builds[0].parts[0], bytes = new Uint8Array(await fetch(part.path).then(r => r.arrayBuffer()));
    return {builds: manifest.builds.length, parts: manifest.builds[0].parts.length, chip: manifest.builds[0].chipFamily,
      offset: part.offset, hex: Array.from(bytes, b => b.toString(16).padStart(2, '0')).join('')};
  });

  // 1. The package list comes from releases/index.json; unusable entries are dropped; nothing is preselected.
  await open();
  assert.deepEqual(await page.locator('input[name=package]').evaluateAll(o => o.map(x => [x.value, x.disabled, x.checked])),
    [[A.variant, false, false], [B.variant, false, false], [NO_DRIVER.variant, true, false]]);
  const rows = await page.locator('.package').allTextContents();
  assert.ok(rows[0].includes(A.label) && rows[0].includes(A.description) && rows[0].includes('Run on: Fixture T-Beam (starts).'));
  assert.ok(rows[1].includes('Not run on a real board yet.'));
  // The package without a radio driver is shown with the reason from the list, and cannot be chosen or installed.
  assert.ok(rows[2].includes(NO_DRIVER.label) && rows[2].includes('Cannot be installed: ' + NO_DRIVER.blocked));
  const blockedInput = page.locator(`input[value="${NO_DRIVER.variant}"]`);
  assert.equal(await page.locator('#' + await blockedInput.getAttribute('aria-describedby')).textContent(), 'Cannot be installed: ' + NO_DRIVER.blocked);
  await page.locator('#by-package').evaluate(d => { d.open = true; });
  await page.locator('.package.blocked').click({force: true});
  assert.equal(await page.locator('input[name=package]:checked').count(), 0);
  assert.ok(await page.locator('#prepare').isDisabled());
  assert.ok(await page.locator('#browser').isHidden());
  await choose(A.variant);
  assert.match(await page.locator('#chosen').textContent(), /Chosen: ESP32 · SX127x · 40 MHz crystal, version test\./);
  assert.ok(await page.locator('#prepare').isDisabled(), 'needs the explicit confirmation');
  assert.ok(await page.locator('#no-webui').isHidden());
  // What happens after installing is on the page before anything is flashed (firmware defaults: config.hpp).
  const after = await page.locator('section[aria-labelledby=h-after]').textContent();
  assert.ok(after.includes('CUFSonde-setup') && after.includes('http://192.168.4.1') && after.includes('USB set-up'));
  assert.equal(await page.locator('section[aria-labelledby=h-after] a[href="configure.html"]').count(), 1);
  assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth), 'no sideways scrolling at 390 px');
  assert.ok(await page.evaluate(() => [...document.querySelectorAll('input')].every(e => e.labels.length > 0)));

  // 1b. A board card selects its package, including cards without a picture.
  await open();
  const cards = await page.locator('.board').evaluateAll(o => o.map(c => [c.querySelector('input').value, c.querySelector('input').disabled, c.querySelector('.blocked-reason')?.textContent || '']));
  assert.deepEqual(cards.map(c => c.slice(0, 2)), [
    ['tbeam', false], ['lora32-v21', false], ['heltec-v2', true], ['heltec-v1', true],
    ['heltec-v3', true], ['t3-s3', true], ['m5-core', false], ['m5-core2', false], ['cyd', false], ['custom', false],
  ]);
  assert.match(cards[2][2], /no package for this board/); assert.match(cards[4][2], /Not supported yet/);
  assert.ok(await page.locator('#by-package').evaluate(d => !d.open));
  assert.ok(await page.waitForFunction(() => [...document.querySelectorAll('.board img')].every(i => i.complete && i.naturalWidth > 0)), 'existing board pictures load');
  for (const id of ['m5-core', 'm5-core2', 'cyd', 'custom']) {
    const card = page.locator(`.board:has(input[value="${id}"])`);
    assert.equal(await card.locator('img').count(), 0, id);
    await card.locator('input').check();
    assert.equal(await page.locator('input[name=package]:checked').getAttribute('value'), A.variant, id);
  }
  await page.locator('.board', {hasText: 'LilyGO LoRa32 V2.1'}).click();
  assert.equal(await page.locator('input[name=package]:checked').getAttribute('value'), A.variant);
  assert.match(await page.locator('#chosen').textContent(), /Chosen: LilyGO LoRa32 V2\.1\. Package: ESP32 · SX127x · 40 MHz crystal, version test\./);
  await page.locator('#accept').check(); await page.locator('#prepare').click();
  await page.locator('#install').waitFor({state: 'visible'});
  assert.equal((await handedOver()).hex, esp32.toString('hex'));
  // Another package from the list takes the board choice away, and the offer with it.
  await choose(B.variant);
  assert.equal(await page.locator('input[name=board]:checked').count(), 0);
  assert.ok(await page.locator('#install').isHidden());
  assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth), 'no sideways scrolling with the list open');
  // Every board names a target that exists, or says why it cannot be used.
  const {BOARDS} = await import('../flasher/boards.js');
  for (const b of BOARDS) await fs.access(path.join(root, '../firmware/targets', `${b.variant}.defaults`));

  // 2. Verified images: the exact bytes and the chip family from the verified metadata reach the installer.
  for (const [e, body] of [[A, esp32], [B, s3]]) {
    await check(e.variant);
    await page.locator('#install').waitFor({state: 'visible'});
    assert.deepEqual(await handedOver(), {builds: 1, parts: 1, chip: e.chip, offset: 0, hex: body.toString('hex')});
  }
  assert.match(await page.locator('#status').textContent(), /Package is intact: CUFSonde test for ESP32-S3/);
  assert.ok(await page.locator('#no-webui').isVisible(), 'a package without the web pages says so');
  // Changing the package withdraws the offer made for the previous one.
  await choose(A.variant);
  assert.ok(await page.locator('#install').isHidden());
  assert.equal(await page.locator('#installer').getAttribute('manifest'), null);

  // 3. Tampered image (same size, other bytes) and truncated image.
  releases[A.variant].body = Buffer.from(esp32); releases[A.variant].body[esp32.length - 1] ^= 1;
  await check(A.variant); await rejected('does not match its checksum or size');
  releases[A.variant].body = esp32.subarray(0, esp32.length - 1);
  await page.locator('#prepare').click(); await rejected('does not match its checksum or size');

  // 4. Wrong chip. (a) metadata names another chip family than the board the user confirmed;
  publish(); releases[A.variant].meta = {...meta(A, s3), chip: 'ESP32-S3'}; releases[A.variant].body = s3;
  await open(); await check(A.variant); await rejected('is for another board than the one chosen');
  // (b) metadata names a chip family the installer does not know;
  publish(); releases[A.variant].meta.chip = 'ESP8266';
  await page.locator('#prepare').click(); await rejected('package description on the server is not valid');
  // (c) list and metadata agree on ESP32-S3 and the hash is right, but the bytes are an ESP32 image, and vice versa.
  publish(); releases[B.variant] = {meta: meta(B, esp32), body: esp32}; releases[A.variant] = {meta: meta(A, s3), body: s3};
  await check(B.variant); await rejected('not built for ESP32-S3.');
  await check(A.variant); await rejected('not built for ESP32.');
  // Crystal differs from what was confirmed.
  publish(); releases[A.variant].meta.crystal_mhz = 26;
  await page.locator('#prepare').click(); await rejected('is for another board than the one chosen');
  // Metadata of another variant, and a non-zero offset.
  publish(); releases[A.variant].meta = meta(B, s3);
  await page.locator('#prepare').click(); await rejected('is for another board than the one chosen');
  publish(); releases[A.variant].meta.offset = 0x1000;
  await page.locator('#prepare').click(); await rejected('package description on the server is not valid');
  // Listed but not published.
  publish(); delete releases[A.variant];
  await page.locator('#prepare').click(); await rejected('its files are missing on the server');
  // The list says installable, the package's own description says it is not: the package wins.
  publish(); releases[A.variant].meta = {...releases[A.variant].meta, installable: false, blocked: NO_DRIVER.blocked};
  await page.locator('#prepare').click(); await rejected('Cannot be installed: This build has no driver');
  publish(); await page.locator('#prepare').click(); await page.locator('#install').waitFor({state: 'visible'});

  // 5. No index: nothing can be selected or flashed.
  index = null; await open();
  assert.equal(await page.locator('input[name=package], input[name=board]').count(), 0);
  assert.match(await page.locator('#list-status').textContent(), /No firmware packages/);
  await page.locator('#accept').check();
  assert.ok(await page.locator('#prepare').isDisabled());

  // A list from the packaging script before "installable" existed is not trusted.
  publish(); index.format = 1; await open();
  assert.equal(await page.locator('input[name=package]').count(), 0);
  assert.match(await page.locator('#list-status').textContent(), /another version of the packaging script/);

  assert.deepEqual(foreign, [], 'no third-party requests');
  assert.deepEqual(errors, []);
  console.log('CUFSonde installer: board pictures choose the package; index-driven package list; package without a radio driver shown with its reason and not installable; verified ESP32 and ESP32-S3 blobs handed over with matching chipFamily; tampered, truncated, wrong-chip and mismatched metadata blocked; no third-party requests');
} finally { await browser.close(); }
