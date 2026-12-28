// SPDX-License-Identifier: GPL-3.0-or-later
// CUFSonde 0.2 web UI (built into firmware/www by `npm --prefix web run build`) in Chromium at
// 390x844 against the mock API of docs/API.md, served like the firmware serves it.
// Run with PLAYWRIGHT_MODULE pointing at a Playwright install (see .github/workflows).
// Network is restricted to the test server's origin; any other request fails the test.
import { createHash } from 'node:crypto';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { createRequire } from 'node:module';
import { startServer, defaultRoot } from '../web/mock/serve.mjs';

const require = createRequire(import.meta.url);
const { chromium } = require(process.env.PLAYWRIGHT_MODULE || 'playwright');
const shots = process.env.CUF_SHOT_DIR || '/tmp';

assert.ok(fs.existsSync(`${defaultRoot}/index.html.gz`), 'run `npm --prefix web run build` first');
const { url, mock, close } = await startServer({ mockOptions: { tickMs: 150, trialSeconds: 20 } });
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_EXECUTABLE || undefined });
const context = await browser.newContext({ viewport: { width: 390, height: 844 }, isMobile: true, hasTouch: true });
context.setDefaultTimeout(8000);

const external = [];
const apiCalls = [];
const apiBodies = [];
const errors = [];
await context.route('**/*', (route) => {
  const u = route.request().url();
  if (u.startsWith(url + '/')) return route.continue();
  external.push(u);
  return route.abort();
});
function watch(page) {
  page.on('pageerror', (e) => errors.push(`pageerror: ${e.message}`));
  page.on('console', (m) => { if (m.type() === 'error' && !/status of (401|422)/.test(m.text())) errors.push(`console: ${m.text()}`); });
  page.on('request', (r) => { const u = new URL(r.url()); if (u.pathname.startsWith('/api/')) apiCalls.push(`${r.method()} ${u.pathname}`); });
  page.on('response', async (r) => {
    const u = new URL(r.url());
    if (!u.pathname.startsWith('/api/') || u.pathname === '/api/events') return;
    try { apiBodies.push(await r.text()); } catch { /* navigated away */ }
  });
}
const noOverflow = (page) => page.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1);
const barStatus = (page, text) => page.waitForFunction((t) => document.querySelector('#bar-right').textContent.includes(t), text);
/** webui.bin as scripts/fw-package.py makes it, with made-up content. */
const webPages = (blocks = 2) => {
  const b = Buffer.alloc(64 + blocks * 4096, 0x5a);
  b.fill(0, 0, 64); b.write('CUFW', 0, 'latin1'); b.writeUInt32LE(1, 4); b.writeUInt32LE(blocks * 4096, 8);
  createHash('sha256').update(b.subarray(64)).digest().copy(b, 16);
  return b;
};
const image = (target, size = 200000) => {
  const b = Buffer.alloc(size, 0x5a);
  b.fill(0, 0, 352);
  b[0] = 0xe9;
  b.writeUInt32LE(0xabcd5432, 32); b.write('0.2.1-test', 48); b.write('cufsonde', 80);
  b.write('ab12cd34', 176, 'hex'); b.write('CUFT', 288); b.write(target, 292);
  return b;
};
const SECRETS = /mock-(ap|wifi|mqtt)-secret|new-broker-pass|field-pass-1|bench-token-0001/;

try {
  const page = await context.newPage();
  watch(page);

  // ---- live sheets from the event stream ---------------------------------------------------
  await page.goto(url + '/');
  const rs41 = page.locator('.sheet[data-ser="X0123456"]');
  const dfm = page.locator('.sheet[data-ser="D21001234"]');
  await rs41.waitFor();
  await dfm.waitFor();
  const cell = (sheet, name) => sheet.locator(`[data-v="${name}"]`).textContent();
  const band = (title) => page.waitForFunction((t) => document.querySelector('#radio-title').textContent === t, title);
  assert.equal(await cell(rs41, 'rssi'), '−75.0', 'RSSI as sent');
  assert.equal(await cell(rs41, 'freq'), '403.500');
  assert.equal(await cell(rs41, 'freqLabel'), 'MHz, channel 2');
  assert.equal(await cell(rs41, 'vsLabel'), 'coming down');
  assert.ok(/^\d\.\d\d km$/.test(await cell(rs41, 'dist')));
  assert.ok((await rs41.textContent()).includes('RS41-SGP from Jokioinen'));
  // Unknown values of the DFM (null in the API) are shown as unknown, never as 0.
  for (const name of ['alt', 'vs', 'dist', 'sats']) assert.equal(await cell(dfm, name), '—', `${name} is unknown`);
  assert.ok((await dfm.textContent()).includes('No position received'));
  assert.ok(!/null|undefined|NaN/.test((await dfm.textContent()) + (await rs41.textContent())));
  assert.ok(await dfm.locator('[data-do="copy"]').isHidden());
  assert.ok(await dfm.locator('[data-do="hunt"]').isHidden());
  await band('Locked on X0123456');
  assert.equal(await page.locator('#radio').getAttribute('data-state'), 'lock');
  assert.deepEqual([...new Set(apiCalls)], ['GET /api/events'], 'one stream, no polling');
  assert.ok(await noOverflow(page));
  await page.screenshot({ path: `${shots}/cufsonde-webui-live.png` });

  // The lamp: on while events come, and a flash is an event that came.
  assert.equal(await page.locator('#radio-lamp').getAttribute('data-on'), 'on');
  await page.waitForFunction(() => document.querySelector('#radio-lamp').getAnimations().length > 0);
  assert.ok((await page.locator('#radio-sub').textContent()).startsWith('403.500 MHz, RS41'));

  // ---- one sonde in full ---------------------------------------------------------------------
  const detail = await context.newPage();
  watch(detail);
  await detail.goto(url + '/');
  await detail.locator('.sheet[data-ser="X0123456"] [data-do="more"]').click();
  await detail.locator('.sats li').first().waitFor();
  assert.equal(await detail.evaluate(() => location.hash), '#sonde/X0123456');
  assert.equal(await detail.locator('#nav a[aria-current="page"]').getAttribute('data-tab'), 'decoder');
  const values = async () => Object.fromEntries(await detail.locator('#panel-sonde section:not([hidden]) .lines > div').evaluateAll((rows) => rows.map((r) => [...r.children].map((c) => c.textContent))));
  const shown = await values();
  assert.ok(/^\d+$/.test(shown.Frame));
  assert.equal(shown['Satellites used'], '10'); assert.equal(shown['Position accuracy'], 'PDOP 1.8, very good');
  assert.equal(shown['Speed accuracy'], '±0.4 m/s'); assert.match(shown['Above horizon'], /^\d+\.\d°$/);
  assert.equal(shown['Humidity sensor'], '−5.5 °C'); assert.equal(shown.Calibration, '45 of 51 rows');
  assert.equal(shown.Firmware, '2.7.1'); assert.equal(shown.Board, 'RSM425'); assert.equal(shown['Board serial'], 'S1234567');
  assert.ok(!('Pressure' in shown) && !('Error flags' in shown), 'unknown values are left out');
  assert.equal(await detail.locator('.sats li').count(), 12);
  assert.deepEqual(await detail.locator('.sats .bad .vh').allTextContents(), ['Satellite 30, 27 dB-Hz, not usable', 'Satellite 31, no level, not usable']);
  await detail.waitForFunction((f) => [...document.querySelectorAll('[data-part="radio"] div')].some((d) => d.firstChild.textContent === 'Frame' && d.lastChild.textContent !== f), shown.Frame);
  assert.ok(await noOverflow(detail));
  await detail.screenshot({ path: `${shots}/cufsonde-webui-sonde.png`, fullPage: true });
  await detail.goto(url + '/#sonde/D21001234');   // nothing but the signal is known
  await detail.waitForFunction(() => document.querySelector('#panel-sonde h1').textContent === 'D21001234' && !document.querySelector('#sonde-body').hidden);
  assert.deepEqual(Object.keys(await values()), ['Position', 'Frequency', 'Signal', 'Latest try']);
  for (const q of ['#sonde-sats', '#sonde-hunt', '#sonde-copy', '#sonde-links']) assert.ok(await detail.locator(q).isHidden(), q);
  assert.ok(!/null|undefined|NaN/.test(await detail.locator('#panel-sonde').innerText()));
  await detail.goto(url + '/#sonde/NOTHERE');
  await detail.getByText('Not heard since the receiver started.').waitFor();
  await detail.close();

  // ---- control commands with the documented bodies -----------------------------------------
  // An automatic lock belongs to the scan: a lock by hand is still a choice, on both pages.
  assert.equal(mock.state().receiver.mode, 'receive');
  assert.ok(await rs41.locator('[data-do="lock"]').isVisible());
  await page.goto(url + '/#control');
  assert.equal(await page.locator('#ctl-modes [aria-pressed="true"]').textContent(), 'Scan');
  assert.ok(await page.locator('#ctl-next').isHidden());
  assert.equal(await page.evaluate(() => document.activeElement.textContent), 'Receiver', 'focus moves to the new page');
  await page.goto(url + '/#decoder');
  await page.locator('#radio-action').click();   // locked: "Scan" lets the sonde go
  await page.waitForFunction(() => !document.querySelector('#radio-action').disabled);
  assert.deepEqual(mock.commands.at(-1), { cmd: 'scan' });
  await rs41.getByRole('button', { name: 'Lock to 403.500 MHz' }).click();
  await band('Locked to 403.500 MHz');
  assert.deepEqual(mock.commands.at(-1), { cmd: 'receive', freq: 403.5, type: 'RS41' });
  assert.equal(await page.locator('#radio-sub').textContent(), 'RS41, 15 min left');
  assert.ok(await rs41.locator('[data-do="lock"]').isHidden(), 'already locked there');

  await page.goto(url + '/#control');
  const mode = (name) => page.locator('#ctl-modes').getByRole('button', { name });
  assert.match(await page.locator('#ctl-note').textContent(), /^Locked to 403\.500 MHz\. Scanning goes on in 15 min\.$/);
  // Every frequency heard lately has its button; the one we are on says so instead.
  const heardAt = page.locator('.heard li');
  assert.equal(await heardAt.count(), 2);
  assert.ok(await heardAt.nth(1).getByText('Locked to 403.500 MHz').isVisible());
  await page.screenshot({ path: `${shots}/cufsonde-webui-heard.png`, fullPage: true });
  await page.getByRole('button', { name: 'Lock to 402.700 MHz' }).click();
  await band('Locked to 402.700 MHz');
  assert.deepEqual(mock.commands.at(-1), { cmd: 'receive', freq: 402.7, type: 'DFM' });
  await mode('Scan').click();
  await page.waitForFunction(() => document.querySelector('#radio').dataset.state !== 'hold');
  assert.deepEqual(mock.commands.at(-1), { cmd: 'scan' });
  await page.getByRole('button', { name: 'Lock to 402.700 MHz' }).click();
  await band('Locked to 402.700 MHz');
  await page.getByRole('button', { name: 'Next channel' }).click();
  await page.waitForFunction(() => !document.querySelector('#ctl-next').disabled);
  assert.deepEqual(mock.commands.at(-1), { cmd: 'receive' });
  await mode('Spectrum').click();
  await page.locator('#spectrum canvas').waitFor();
  await page.waitForFunction(() => document.querySelector('.spectrum-label').textContent.includes('403.500 MHz, −78.0 dBm'));
  assert.deepEqual(mock.commands.at(-1), { cmd: 'spectrum' });
  await band('Measuring the spectrum');
  assert.ok(await noOverflow(page));
  await page.screenshot({ path: `${shots}/cufsonde-webui-spectrum.png` });
  await page.locator('#ctl-peak').click();
  assert.equal(await page.locator('#ctl-freq').inputValue(), '403.500', 'the peak fills the tuning form');

  await page.locator('#ctl-freq').fill('433.0');
  await page.locator('#ctl-tune button').click();
  await page.waitForFunction(() => document.querySelector('#tune-status').textContent.includes('400.000 to 406.000'));
  assert.deepEqual(mock.commands.at(-1), { cmd: 'spectrum' }, 'out-of-band frequency is not sent');
  await page.locator('#ctl-freq').fill('404,2');
  await page.locator('#ctl-type').selectOption('DFM');
  await page.locator('#ctl-tune button').click();
  await band('Locked to 404.200 MHz');
  assert.deepEqual(mock.commands.at(-1), { cmd: 'receive', freq: 404.2, type: 'DFM' });
  assert.ok((await page.locator('.spectrum-label').textContent()).includes('ago)'), 'the last sweep is kept with its age');
  await mode('Scan').click();
  await page.waitForFunction(() => document.querySelector('#ctl-modes [data-cmd="scan"]').getAttribute('aria-pressed') === 'true');
  assert.deepEqual(mock.commands.at(-1), { cmd: 'scan' });
  assert.ok(await noOverflow(page));
  await page.screenshot({ path: `${shots}/cufsonde-webui-control.png`, fullPage: true });

  // ---- config round trip without echoing secrets -------------------------------------------
  await page.goto(url + '/#config/mqtt');
  await page.locator('[data-key="mqtt.host"]').waitFor();
  assert.equal(await page.locator('#config-body details[open]').count(), 1, 'the link opens one section');
  await page.locator('#config-body details:not([open]) > summary').evaluateAll((all) => all.forEach((e) => e.click()));
  assert.equal(await page.locator('[data-key="mqtt.host"]').inputValue(), 'broker.example');
  assert.equal(await page.locator('[data-key="scan.altitude_m"]').inputValue(), '1500');
  assert.equal(await page.locator('[data-key="mqtt.password"]').inputValue(), '');
  assert.ok((await page.locator('[data-key="mqtt.password"]').getAttribute('placeholder')).startsWith('unchanged'));
  assert.ok((await page.locator('[data-key="http.token"]').getAttribute('placeholder')).startsWith('not set'));
  assert.ok(await page.locator('#bar-save').isDisabled(), 'nothing to save yet');
  await page.locator('[data-key="station.name"]').fill('field-2');
  await page.locator('[data-key="mqtt.port"]').fill('abc');
  await barStatus(page, 'Port: type a whole number');
  // Leaving with unsaved changes asks first, and staying keeps them.
  page.once('dialog', (d) => d.dismiss());
  await page.evaluate(() => { location.hash = '#hunt'; });
  await page.waitForFunction(() => location.hash === '#config/mqtt');
  assert.equal(await page.locator('[data-key="station.name"]').inputValue(), 'field-2');
  await page.locator('[data-key="mqtt.port"]').fill('1883');
  await page.locator('[data-key="mqtt.password"]').fill('new-broker-pass');
  await page.locator('#bar-save').click();
  await barStatus(page, 'Saved. Used after a restart.');
  assert.deepEqual(mock.configWrites.at(-1), { station: { name: 'field-2' }, mqtt: { password: 'new-broker-pass' } }, 'only changed fields are written');
  assert.equal(await page.locator('[data-key="mqtt.password"]').inputValue(), '', 'secret is not shown after saving');
  assert.equal(await page.locator('[data-key="station.name"]').inputValue(), 'field-2');
  assert.equal(mock.storedConfig().mqtt.password, 'new-broker-pass');
  assert.equal(mock.storedConfig().wifi.ap.password, 'mock-ap-secret', 'untouched secrets are kept');
  // A rejected value: the receiver's message with the field, nothing stored.
  await page.locator('[data-key="scan.altitude_m"]').fill('99999');
  await page.locator('#bar-save').click();
  await barStatus(page, 'Altitude: 0 to 40000');
  assert.equal(await page.evaluate(() => document.activeElement.dataset.key), 'scan.altitude_m', 'goes to the rejected field');
  assert.equal(mock.storedConfig().scan.altitude_m, 1500);
  await page.locator('[data-key="scan.altitude_m"]').fill('1500');
  // A change the running receiver takes over at once does not ask for a reboot.
  await page.locator('[data-key="scan.manual_lock_min"]').fill('60');
  await page.locator('#bar-save').click();
  await page.waitForFunction(() => /^Saved$/.test(document.querySelector('#bar-right').textContent));
  assert.deepEqual(mock.configWrites.at(-1), { scan: { manual_lock_min: 60 } });
  // Finding sondes: the list, with SondeHub if wanted, or the whole band; never both.
  const option = (path, value) => page.locator(`[data-key="${path}"] input[type="radio"][value="${value}"]`);
  const field = (path) => page.locator(`[data-key="${path}"]`);
  assert.ok(await option('board.type', 'auto').isChecked() && await field('board.pins.radio_sck').isHidden());
  for (const board of ['tbeam_07', 'm5_core', 'm5_core2', 'cyd']) {
    await option('board.type', board).check();
    assert.ok(await field('board.pins.radio_sck').isHidden(), board);
  }
  await page.locator('#bar-save').click();
  await barStatus(page, 'Saved. Used after a restart.');
  assert.deepEqual(mock.configWrites.at(-1), { board: { type: 'cyd' } });
  await option('board.type', 'custom').check();
  for (const [key, pin] of Object.entries({ radio_sck: 5, radio_miso: 39, radio_mosi: 23, radio_cs: 18 })) {
    await field(`board.pins.${key}`).fill(String(pin));
  }
  await field('outputs.aprs.enabled').check();
  await field('outputs.aprs.host').fill('127.0.0.1');
  await field('outputs.aprs.callsign').fill('n0test-11');
  await field('outputs.aprs.passcode').fill('01234');
  await page.locator('#bar-save').click();
  await barStatus(page, 'Saved. Used after a restart.');
  assert.equal(mock.storedConfig().board.pins.radio_miso, 39);
  assert.equal(await field('outputs.aprs.callsign').inputValue(), 'N0TEST-11');
  assert.equal(await field('outputs.aprs.passcode').inputValue(), '');
  assert.match(await page.locator('#sec-outputs > summary').textContent(), /APRS upload/);
  assert.equal(await field('update.channel').count(), 0, 'update settings belong on the Firmware page');
  await option('board.type', 'auto').check();
  assert.ok(await field('board.pins.radio_sck').isHidden());
  await field('outputs.aprs.enabled').uncheck();
  await page.locator('#bar-save').click();
  await barStatus(page, 'Saved. Used after a restart.');
  const sondehub = page.locator('[data-key="scan.import.enabled"]');
  const limit = page.locator('[data-key="scan.follow"]');
  const saved = () => page.waitForFunction(() => /^Saved$/.test(document.querySelector('#bar-right').textContent));
  assert.ok(await option('scan.mode', 'list').isChecked() && await limit.isChecked());
  const types = () => page.locator('[data-key="scan.sweep.types"] input:checked').evaluateAll((all) => all.map((e) => e.value));
  const type = (name) => page.locator(`[data-key="scan.sweep.types"] input[value="${name}"]`);
  assert.deepEqual(await types(), ['RS41']);
  assert.ok(await type('RS41').isHidden(), 'band settings only with the band chosen');
  await sondehub.check();
  await page.locator('[data-key="scan.import.distance_km"]').fill('300');
  await page.locator('#bar-save').click();
  await saved();
  assert.deepEqual(mock.configWrites.at(-1), { scan: { import: { enabled: true, distance_km: 300 } } });
  assert.match(await page.locator('#sec-finding summary small').textContent(), /^Frequency list and SondeHub$/);
  await page.screenshot({ path: `${shots}/cufsonde-webui-finding-list.png`, fullPage: true });
  await option('scan.mode', 'sweep').check();
  assert.ok(await sondehub.isHidden() && await page.locator('[data-key="scan.import.distance_km"]').isHidden(), 'SondeHub belongs to the list');
  await type('DFM').check();
  await page.locator('#bar-save').click();
  await saved();
  assert.deepEqual(mock.configWrites.at(-1), { scan: { mode: 'sweep', sweep: { types: ['RS41', 'DFM'] } } });
  assert.match(await page.locator('#sec-finding summary small').textContent(), /^The whole band, 400\.0 to 406\.0 MHz$/);
  assert.deepEqual(await types(), ['RS41', 'DFM']);
  // The altitude limit stands beside the choice above: here with the whole band, below with the list.
  assert.ok(await limit.isVisible() && await limit.isChecked());
  await limit.uncheck();
  assert.ok(await page.locator('[data-key="scan.altitude_m"]').isHidden());
  await page.locator('#bar-save').click();
  await saved();
  assert.deepEqual(mock.configWrites.at(-1), { scan: { follow: 'first' } });
  assert.ok(await noOverflow(page));
  for (const name of ['RS41', 'DFM']) await type(name).uncheck();
  await barStatus(page, 'Choose 1 to 4 sonde types');
  await option('scan.mode', 'list').check();
  assert.ok(await limit.isVisible());
  await barStatus(page, 'Unsaved changes');   // a wrong value of the option not chosen does not block saving
  await option('scan.mode', 'sweep').check();
  const writes = mock.configWrites.length;
  await page.locator('#bar-save').click();
  assert.equal(mock.configWrites.length, writes, 'nothing is sent while a field is wrong');
  for (const name of ['RS41', 'DFM']) await type(name).check();
  assert.ok(await page.locator('#bar-save').isDisabled(), 'back to the stored values');
  assert.ok(await noOverflow(page));
  await page.screenshot({ path: `${shots}/cufsonde-webui-config.png`, fullPage: true });

  await page.goto(url + '/#wifi');
  await page.locator('[data-i="1"][data-f="ssid"]').waitFor();
  assert.equal(await page.locator('[data-i="0"][data-f="ssid"]').inputValue(), 'CUFSonde');
  assert.equal(await page.locator('[data-i="1"][data-f="ssid"]').inputValue(), 'bench');
  assert.equal(await page.locator('[data-i="1"][data-f="password"]').inputValue(), '');
  assert.equal(await page.locator('[data-f="ssid"]').count(), 2, 'only the networks there are');
  await page.locator('#wifi-add').click();
  await page.locator('#bar-save').click();
  await barStatus(page, 'Network 2: type its name');
  await page.locator('[data-i="2"][data-f="ssid"]').fill('field');
  await page.locator('[data-i="1"][data-f="ssid"]').fill('bench2');
  assert.equal(await page.locator('[data-i="1"][data-f="password"]').getAttribute('placeholder'), 'type it again');
  await page.locator('#wifi-add').click();
  assert.equal(await page.locator('[data-i="1"][data-f="password"]').getAttribute('placeholder'), 'type it again', 'the hint survives a redraw');
  await page.getByRole('button', { name: 'Remove network 3' }).click();
  await page.locator('[data-i="1"][data-f="ssid"]').fill('bench');
  await page.locator('[data-i="2"][data-f="password"]').fill('short');
  await page.locator('#bar-save').click();
  await barStatus(page, 'Network 2: a password has 8 to 63 characters');
  await page.locator('[data-i="2"][data-f="password"]').fill('field-pass-1');
  await page.locator('#bar-save').click();
  await barStatus(page, 'Saved. Used after a restart.');
  assert.deepEqual(mock.configWrites.at(-1), { wifi: { ap: { ssid: 'CUFSonde' }, networks: [{ ssid: 'bench' }, { ssid: 'field', password: 'field-pass-1' }] } });
  assert.equal(mock.storedConfig().wifi.networks[0].password, 'mock-wifi-secret');
  assert.equal(await page.locator('#bar-right a').getAttribute('href'), '#firmware/restart');
  assert.equal(await page.locator('[data-i="2"][data-f="password"]').inputValue(), '');
  assert.ok(await noOverflow(page));
  await page.screenshot({ path: `${shots}/cufsonde-webui-wifi.png`, fullPage: true });

  await page.goto(url + '/#qrg');
  await page.locator('#qrg-list .channel').nth(2).waitFor();
  // The band is chosen: the list says it is not in use. With the list and SondeHub: the
  // frequencies it added are shown below, to read only, without the one already on the list.
  await page.locator('#qrg-unused').waitFor();
  assert.ok(await page.locator('#qrg-nearby').isHidden());
  await page.evaluate(() => fetch('/api/config', { method: 'PUT', headers: { 'Content-Type': 'application/json' }, body: '{"scan":{"mode":"list","follow":"descending"}}' }));
  await page.locator('#qrg-nearby').waitFor();
  assert.ok(await page.locator('#qrg-unused').isHidden());
  assert.deepEqual(await page.locator('.nearby li').allInnerTexts().then((all) => all.map((x) => x.replace(/\s+/g, ' ').trim())),
    ['401.500 MHz RS41 W4350987', '405.100 MHz M20 911-2-01234']);
  assert.equal(await page.locator('.nearby').locator('input, select, button').count(), 0);
  assert.match(await page.locator('#qrg-nearby-note').textContent(), /^3 sondes nearby, 2 not on your list, asked .* ago\. The receiver listens to these too\.$/);
  assert.equal(await page.locator('#qrg-list [data-f="freq"]').nth(1).inputValue(), '403.500');
  await page.locator('#qrg-add').click();
  await page.locator('#qrg-list [data-f="freq"]').nth(3).fill('404.300');
  await page.locator('#qrg-list [data-f="type"]').nth(3).selectOption('M20');
  await page.locator('#qrg-list [data-f="active"]').nth(2).check();
  await page.locator('#bar-save').click();
  await barStatus(page, 'Saved');
  assert.deepEqual(mock.configWrites.at(-1), { channels: [
    { freq_hz: 402700000, type: 'DFM', active: true, name: '' },
    { freq_hz: 403500000, type: 'RS41', active: true, name: 'Jokioinen' },
    { freq_hz: 405100000, type: 'M10M20', active: true, name: '' },
    { freq_hz: 404300000, type: 'M20', active: true, name: '' },
  ] });
  assert.equal(await page.locator('#qrg-list [data-f="launchsite"]').nth(1).inputValue(), 'Jokioinen');
  assert.equal(await page.locator('#qrg-list [data-f="freq"]').nth(3).inputValue(), '404.300');
  assert.equal(await page.locator('#qrg-list .channel').count(), 4);
  // Removing a row, and a row without a frequency.
  await page.locator('#qrg-add').click();
  await page.locator('#bar-save').click();
  await barStatus(page, 'Channel 5: type a frequency');
  await page.getByRole('button', { name: 'Remove channel 5' }).click();
  await page.locator('#bar-save').click();
  await page.waitForFunction(() => /^Saved$/.test(document.querySelector('#bar-right').textContent));
  assert.equal(mock.storedConfig().channels.length, 4);
  assert.ok(await noOverflow(page));
  await page.screenshot({ path: `${shots}/cufsonde-webui-qrg.png`, fullPage: true });

  for (const body of apiBodies) assert.ok(!SECRETS.test(body), 'no API response carries a secret');
  assert.ok(!SECRETS.test(await page.content()));

  // ---- Hunt, offline ---------------------------------------------------------------------
  mock.setSonde({ alt: 1640, lat: 60.52, lon: 23.8 });
  await page.goto(url + '/#hunt/D21001234');
  assert.equal(await page.locator('#hunt-target').inputValue(), 'D21001234', 'the link chooses the sonde');
  await page.goto(url + '/#hunt');
  await page.waitForFunction(() => document.querySelector('#hunt-own').textContent.includes('Receiver configured position'));
  await page.locator('#hunt-target').selectOption('X0123456');
  await page.waitForFunction(() => /^\d\.\d\d km$/.test(document.querySelector('#hunt-distance').textContent));
  const km = parseFloat(await page.locator('#hunt-distance').textContent());
  assert.ok(km > 3 && km < 5, `distance from the configured receiver position: ${km} km`);
  assert.ok(/^N(NE)?, \d+° true$/.test(await page.locator('#hunt-bearing').textContent()));
  assert.ok(/^60\.5\d{4}, 23\.8\d{4}$/.test(await page.locator('#hunt-coords').textContent()));
  assert.ok(await page.locator('.hunt-target-dot').count());
  assert.equal(await page.locator('#hunt-scale').textContent(), 'North up. Lines and rings every 1 km. Dashed line to the cross: the estimated way down.');
  assert.ok(await page.locator('#hunt-map .ring').count() >= 3);
  assert.equal(await page.locator('.hunt-own-trail').count(), 0, 'a configured position is not a walked trail');
  // A sonde without a position: unknown, not zero and not Null Island.
  await page.locator('#hunt-target').selectOption('D21001234');
  await page.waitForFunction(() => document.querySelector('#hunt-bearing').textContent === 'Sonde position unknown');
  assert.equal(await page.locator('#hunt-distance').textContent(), '—');
  assert.equal(await page.locator('#hunt-coords').textContent(), '—');
  assert.ok(await page.locator('#hunt-copy').isDisabled());
  assert.ok(await page.locator('#hunt-navlink').isHidden());
  assert.equal(await page.locator('.hunt-target-dot').count(), 0);
  assert.ok(await page.locator('#hunt-landing').isHidden() && await page.locator('.hunt-land').count() === 0, 'no landing without a position');
  await page.locator('#hunt-target').selectOption('X0123456');
  // The landing: worked out here from the wind; then as a server chosen in the settings says.
  const text = (q) => page.locator(q).textContent();
  await page.locator('#hunt-landing').waitFor();
  assert.equal(await text('#hunt-landing-basis'), 'From the wind this sonde has met.');
  assert.match(await text('#hunt-landing-when'), /^(In \d+ min|About now), \d\.\d\d km N(NE)? of you$/);
  assert.match(await text('#hunt-landing-coords'), /^60\.5\d{4}, 23\.8\d{4}$/);
  assert.equal(await page.locator('.hunt-ahead').count(), 1);
  await page.locator('#hunt-landing').screenshot({ path: `${shots}/cufsonde-webui-landing.png` });
  await page.goto(url + '/#config/prediction');
  await page.locator('#sec-prediction [value="open_meteo"]').waitFor();
  const server = page.locator('[data-key="prediction.url"]');
  assert.ok(await server.isHidden(), 'no address for the own estimate');
  await option('prediction.type', 'open_meteo').check();
  assert.ok(await server.isVisible());
  await option('prediction.type', 'tawhiri').check();
  await page.locator('#bar-save').click();
  await barStatus(page, 'Address of the server: needed for a Tawhiri server');
  await server.fill('http://192.0.2.10:8000/api/v1/');
  await page.locator('#bar-save').click();
  await saved();
  assert.deepEqual(mock.configWrites.at(-1), { prediction: { type: 'tawhiri', url: 'http://192.0.2.10:8000/api/v1/' } });
  await page.screenshot({ path: `${shots}/cufsonde-webui-prediction.png`, fullPage: true });
  await page.goto(url + '/#hunt/X0123456');
  mock.setPrediction({ path: [[60.52, 23.8], [60.53, 23.81], [60.54, 23.82]], seconds: 720, burst: false });
  await page.waitForFunction(() => document.querySelector('#hunt-landing-basis').textContent === 'From the Tawhiri server.');
  assert.equal(await text('#hunt-landing-coords'), '60.54000, 23.82000');
  assert.match(await text('#hunt-landing-when'), /^In 1[12] min, /);
  mock.setPrediction({ error: 'HTTP 404' });
  await page.waitForFunction(() => document.querySelector('#hunt-landing-basis').textContent === 'The prediction server failed (HTTP 404). From the wind this sonde has met.');
  await page.evaluate(() => fetch('/api/config', { method: 'PUT', headers: { 'Content-Type': 'application/json' }, body: '{"prediction":{"type":"off"}}' }));
  await page.locator('#hunt-landing').waitFor({ state: 'hidden' });
  mock.setPrediction(null);
  await page.evaluate(() => fetch('/api/config', { method: 'PUT', headers: { 'Content-Type': 'application/json' }, body: '{"prediction":{"type":"sonde","url":""}}' }));
  await page.locator('#hunt-landing').waitFor();
  // Battery and an unusual restart in the status list; neither row on a board that cannot tell.
  await page.goto(url + '/#home');
  const status = (text) => page.waitForFunction((t) => document.querySelector('#status-body').textContent.replace(/\s+/g, ' ').includes(t), text);
  await status('Running for');
  assert.equal(await page.locator('#status-body div').filter({ has: page.getByText('APRS', { exact: true }) }).locator('dd').textContent(), 'Off');
  assert.ok(!/Battery|Last start|temperature/.test(await page.locator('#status-body').textContent()));
  mock.setBattery({ percent: 78, volts: 3.95, ma: -128, minutesLeft: 1330 }, 'brownout', { cpu: 51.7, power: 38.2 });
  await status('About 78 %, 3.95 V, uses 128 mA');
  await status('about 22 h 10 min more');
  await status('After the supply voltage dropped');
  await status('52 °C');
  await status('38 °C');
  mock.setBattery({ percent: 41, volts: 4.02, ma: 450, external: true, charging: true }, 'software');
  await status('About 41 %, 4.02 V, charging with 450 mA');
  assert.ok(!/Battery lasts|Last start/.test(await page.locator('#status-body').textContent()));
  mock.setBattery({ present: false, external: true });
  await status('None, runs on USB');
  assert.ok(await noOverflow(page));
  mock.setBattery(null, 'power_on', { cpu: null, power: null });
  await page.goto(url + '/#hunt');
  await page.locator('#hunt-landing').waitFor();
  // Phone position replaces the receiver's and leaves a trail.
  await context.grantPermissions(['geolocation']);
  await context.setGeolocation({ latitude: 60.5, longitude: 23.8, accuracy: 4 });
  await page.locator('#hunt-gps').click();
  await page.waitForFunction(() => document.querySelector('#hunt-own').textContent.includes('Phone GPS'));
  await context.setGeolocation({ latitude: 60.501, longitude: 23.8, accuracy: 4 });
  await page.waitForFunction(() => document.querySelector('#hunt-scale').textContent.includes('Blue line: the last minute.'));
  assert.equal(await page.locator('.hunt-own-trail').count(), 1);
  assert.equal(await page.locator('.hunt-own-dot').count(), 1, 'a typed receiver position is not drawn beside the phone');
  // A receiver with its own GPS: both places and both lines.
  mock.setGps({ lat: 60.5, lon: 23.81 });
  mock.setGps({ lat: 60.5005, lon: 23.811 });
  await page.waitForFunction(() => document.querySelectorAll('.hunt-own-dot').length === 2 && document.querySelectorAll('.hunt-own-trail').length === 2);
  assert.ok(/Phone GPS, ±4 m, receiver \d+ m away/.test(await page.locator('#hunt-own').textContent()));
  assert.ok(await noOverflow(page));
  await page.screenshot({ path: `${shots}/cufsonde-webui-hunt.png`, fullPage: true });
  await page.locator('#hunt-gps').click();
  await page.waitForFunction(() => document.querySelector('#hunt-own').textContent === 'From: Receiver GPS, 9 satellites, moving NE');
  assert.equal(await page.locator('.hunt-own-dot').count(), 1);
  mock.setGps({ lat: 60.5005, lon: 23.811, sats: 2, hs: null, dir: null, hdop: null, age: 40, gps: 'searching' });
  await page.waitForFunction(() => document.querySelector('#hunt-own').textContent.includes('position 40 s old'));
  await page.goto(url + '/#map');
  await page.locator('path.map-own-trail:not(.map-phone-trail)').waitFor({ state: 'attached' });
  await page.locator('path.map-ahead').waitFor({ state: 'attached' });
  await page.locator('.map-land').waitFor({ state: 'attached' });
  await page.waitForFunction(() => /landing (in \d+ min|about now)/.test(document.querySelector('#map-info').textContent));
  await page.goto(url + '/#home');
  await page.waitForFunction(() => document.querySelector('#status-body').textContent.includes('searching, 2 satellites'));
  await page.goto(url + '/#hunt/X0123456');
  mock.setGps(null);
  // No receiver position at all (lat/lon null in the API).
  await page.evaluate(() => fetch('/api/config', { method: 'PUT', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ station: { lat: null, lon: null } }) }));
  await page.waitForFunction(() => document.querySelector('#hunt-own').textContent.includes('Set the receiver position'));
  assert.equal(await page.locator('#hunt-distance').textContent(), '—');
  assert.equal(await page.locator('#hunt-bearing').textContent(), 'Own position unknown');
  assert.ok(/^60\.5\d{4}, 23\.8\d{4}$/.test(await page.locator('#hunt-coords').textContent()), 'sonde coordinates stay usable');
  assert.equal(await page.locator('.hunt-own-dot').count(), 0);

  await page.goto(url + '/#home');
  await page.waitForFunction(() => document.querySelector('#status-body').textContent.includes('Receiver position'));
  const home = await page.locator('#status-body').textContent();
  assert.ok(home.includes('Receiver positionunknown') && home.includes('CUFSonde 0.2.0-mock') && home.includes('Connected to broker'));
  assert.ok(!/null|undefined|NaN|0\.00000/.test(home));
  assert.ok(await noOverflow(page));
  await page.screenshot({ path: `${shots}/cufsonde-webui-home.png`, fullPage: true });

  // Credits are a page of their own, not on the first page.
  assert.ok(!(await page.locator('#panel-home').textContent()).includes('rdz_ttgo_sonde'));
  await page.goto(url + '/#credits');
  assert.ok(await noOverflow(page));
  const credits = await page.locator('#panel-credits').textContent();
  for (const name of ['OH3CUF', 'rdz_ttgo_sonde', 'DL9RDZ', 'rs1729/RS', 'ESP-IDF', 'Leaflet', 'GNU GPL v3'])
    assert.ok(credits.includes(name), `credits name ${name}`);
  assert.equal(await page.locator('#panel-credits a[href="/licenses.txt"]').count(), 1);
  await page.screenshot({ path: `${shots}/cufsonde-webui-credits.png`, fullPage: true });
  await page.goto(url + '/#home');
  await page.evaluate(() => fetch('/api/config', { method: 'PUT', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ station: { lat: 60.49, lon: 23.8 } }) }));

  // ---- Map: local Leaflet, blank layer, nothing fetched from elsewhere -----------------------
  await page.goto(url + '/#map');
  await page.locator('.leaflet-container').waitFor();
  await page.waitForFunction(() => [...document.querySelectorAll('.cuf-map-label')].some((e) => e.textContent.includes('X0123456')));
  assert.equal(await page.locator('.leaflet-tile').count(), 0, 'default layer has no tiles');
  await page.mouse.move(10, 300);
  await page.locator('.leaflet-control-layers-toggle').tap();
  await page.mouse.move(10, 400);
  assert.ok(await page.getByText('OpenStreetMap (needs internet)').isVisible(), 'the layer menu opens by tap and stays');
  await page.locator('#cuf-map').tap({ position: { x: 60, y: 200 } });
  await page.getByText('OpenStreetMap (needs internet)').waitFor({ state: 'hidden' });
  assert.ok(await page.locator('.cuf-map path.ring').count() > 1, 'distance rings around the receiver');
  assert.equal(await page.locator('.cuf-map-label').count(), 1, 'only sondes with a position are drawn');
  await page.waitForTimeout(1200);
  assert.ok(await noOverflow(page));
  await page.screenshot({ path: `${shots}/cufsonde-webui-map.png` });
  assert.deepEqual(external, [], 'no request left the receiver origin');

  // The Android app fix is a receiver source in both panels.
  mock.setGps(null);
  mock.setAppPosition({ lat: 60.5, lon: 23.8, dir: 90 });
  await page.waitForFunction(() => document.querySelectorAll('.map-own').length === 1);
  await page.locator('.map-own').hover();
  await page.getByText('Android app GPS', { exact: true }).waitFor();
  await page.goto(url + '/#hunt');
  await page.waitForFunction(() => document.querySelector('#hunt-own').textContent.includes('Android app GPS'));
  mock.setAppPosition(null);

  // The Files page opens folders and downloads an SD log.
  await page.goto(url + '/#home');
  assert.equal(await page.getByRole('link', { name: /Live KML/ }).getAttribute('href'), '/live.kml');
  await page.getByRole('link', { name: /Files Browse/ }).click();
  await page.getByRole('link', { name: /2401 Folder/ }).click();
  const downloadWait = page.waitForEvent('download');
  await page.getByRole('link', { name: /X0123456[.]csv/ }).click();
  const downloaded = await downloadWait;
  assert.equal(downloaded.suggestedFilename(), 'X0123456.csv');
  await page.getByRole('link', { name: 'Up one folder' }).click();
  await page.getByRole('link', { name: /mypos[.]csv/ }).waitFor();

  // The chosen sonde stays chosen from page to page.
  await page.goto(url + '/#hunt/D21001234');
  await page.goto(url + '/#map');
  await page.goto(url + '/#hunt');
  assert.equal(await page.locator('#hunt-target').inputValue(), 'D21001234');

  // ---- old values are never shown as current ----------------------------------------------
  // One stream that ends: a sonde lost 4 min ago, and one whose position stopped 2 min ago.
  const old = await context.newPage();
  watch(old);
  const doc = mock.state();
  const base = { ...doc.sondes.find((s) => s.ser === 'X0123456'), lat: 60.52, lon: 23.8, alt: 900 };
  doc.sondes = [{ ...base, ser: 'LAGGING', age: 1, posAge: 120 }, { ...base, ser: 'GONE', age: 240, posAge: 240 }];
  doc.receiver = { ...doc.receiver, mode: 'scan', lock: 'none', lockSer: null };
  await old.route('**/api/events', (r) => r.fulfill({ contentType: 'text/event-stream', body: `retry: 60000\nevent: state\ndata: ${JSON.stringify(doc)}\n\n` }));
  await old.goto(url + '/');
  await old.waitForFunction(() => document.querySelector('#radio-title').textContent === 'Connection lost');
  const gone = old.locator('.sheet[data-ser="GONE"]');
  const lagging = old.locator('.sheet[data-ser="LAGGING"]');
  assert.equal(await gone.locator('.sheet-age').textContent(), 'Lost 4 min ago');
  assert.ok((await lagging.locator('.sheet-row').textContent()).includes('2 min old'));
  assert.ok(await lagging.evaluate((e) => e.classList.contains('old-pos')));
  await old.screenshot({ path: `${shots}/cufsonde-webui-old.png` });
  await old.goto(url + '/#map');
  await old.waitForFunction(() => document.querySelectorAll('.map-sym.old').length === 2);
  assert.ok((await old.locator('#map-info').textContent()).includes('position 2 min old'));
  await old.goto(url + '/#hunt/GONE');
  assert.ok((await old.locator('#hunt-posage').textContent()).startsWith('Received 4 min ago'));
  await old.goto(url + '/#hunt/NEVER');
  assert.ok((await old.locator('#hunt-status').textContent()).includes('NEVER has not been heard'));
  assert.equal(await old.locator('#hunt-distance').textContent(), '—');
  await old.close();

  // ---- a receiver that falls silent without closing the connection --------------------------
  const quiet = await startServer({ mockOptions: { autoStart: false } });
  const alone = await browser.newContext({ viewport: { width: 390, height: 844 } });
  const still = await alone.newPage();
  watch(still);
  let streams = 0;
  still.on('request', (r) => { if (r.url().endsWith('/api/events')) streams += 1; });
  await still.clock.install();
  await still.goto(quiet.url + '/');
  await still.waitForFunction(() => document.querySelector('#radio-title').textContent === 'Scanning 402.700 MHz');
  assert.equal(await still.locator('#radio-sub').textContent(), 'No sonde locked, DFM, channel 1');
  await still.route('**/api/events', () => { /* no answer */ });
  await still.clock.runFor(10000);
  assert.equal(streams, 1, 'a short silence is no reason to reconnect');
  await still.clock.runFor(5000);
  await still.waitForFunction(() => document.querySelector('#radio-title').textContent === 'Connection lost');
  assert.equal(await still.locator('#radio-lamp').getAttribute('data-on'), 'off');
  assert.equal(await still.evaluate(() => document.querySelector('#radio-lamp').getAnimations().length), 0);
  assert.equal(streams, 2);
  await alone.close();
  await quiet.close();

  // ---- static file rules of docs/API.md ----------------------------------------------------
  const head = async (p) => { const r = await fetch(url + p); await r.arrayBuffer(); return r; };
  const index = await head('/');
  assert.equal(index.headers.get('cache-control'), 'no-cache');
  assert.ok(index.headers.get('content-security-policy').includes("default-src 'self'"));
  const asset = /src="(\/assets\/app\.[\w-]+\.js)"/.exec(await (await fetch(url + '/')).text())[1];
  const js = await head(asset);
  assert.equal(js.headers.get('cache-control'), 'public, max-age=31536000, immutable');
  assert.equal(js.headers.get('content-encoding'), 'gzip');
  assert.equal(js.headers.get('x-content-type-options'), 'nosniff');
  assert.equal((await head('/hunt')).headers.get('content-type'), 'text/html; charset=utf-8', 'single-page fallback');
  assert.equal((await head('/missing.png')).status, 404);
  assert.equal((await head('/api/nope')).status, 404);
  for (const old of ['/login.html', '/sdfiles.html', '/upd.html', '/livemap.html']) assert.equal((await head(old)).status, 404, `${old} is gone`);

  // ---- desktop width ---------------------------------------------------------------------
  const wide = await browser.newContext({ viewport: { width: 1280, height: 800 } });
  const desk = await wide.newPage();
  watch(desk);
  for (const name of ['decoder', 'hunt', 'map', 'config', 'control', 'home']) {
    await desk.goto(`${url}/#${name}`);
    await desk.waitForTimeout(900);
    assert.ok(await noOverflow(desk), `${name} fits 1280 px`);
    await desk.screenshot({ path: `${shots}/cufsonde-webui-desktop-${name}.png` });
  }
  await wide.close();

  // ---- firmware update: closed until a write token is set -----------------------------------
  await page.goto(url + '/#firmware');
  await page.locator('#fw-locked').waitFor();
  assert.ok(await page.locator('#fw-form button').isDisabled());
  await page.locator('#fw-form').screenshot({ path: `${shots}/cufsonde-webui-fw-locked.png` });

  // ---- automatic updates ------------------------------------------------------------------
  await page.getByText('This build cannot update itself.').waitFor();
  mock.setUpdate({ supported: true, noRelease: true });
  await page.getByText('No release yet').waitFor();
  // A click returns before the request has reached the receiver.
  const until = async (done) => { for (let i = 0; i < 80 && !done(); i++) await page.waitForTimeout(100); };
  assert.equal(await page.locator('#update-days').inputValue(), '7');
  await page.locator('#update-days').fill('12');
  await page.getByRole('button', { name: 'Save update settings' }).click();
  await until(() => mock.storedConfig().update.interval_days === 12);
  await page.waitForFunction(() => document.querySelector('#update-save').disabled);
  assert.equal(mock.storedConfig().update.interval_days, 12);
  await page.locator('#update-channel').selectOption('dev');
  await page.getByText(/Nightly builds can be broken/).waitFor();
  assert.ok(await page.locator('#update-days').isHidden());
  await page.locator('#update-auto').uncheck();
  await page.getByRole('button', { name: 'Save update settings' }).click();
  await until(() => mock.storedConfig().update.auto === false);
  await page.waitForFunction(() => document.querySelector('#update-save').disabled);
  assert.deepEqual(mock.storedConfig().update, { channel: 'dev', auto: false, interval_days: 12 });
  await page.getByRole('button', { name: 'Check now' }).click();
  await page.getByText('nightly-mock', { exact: true }).waitFor();
  assert.deepEqual(mock.commands.at(-1), { cmd: 'update_check' });
  assert.equal(await page.locator('#update-last').textContent(), 'Just now');
  mock.setUpdate({ state: 'waiting' });
  await page.getByText('Waiting for reception to end or for Wi-Fi.').waitFor();
  assert.ok(await page.getByRole('button', { name: 'Install now' }).isDisabled());
  mock.setUpdate({ state: 'downloading', progress: 35 });
  await page.locator('#update-progress[value="35"]').waitFor();
  mock.setUpdate({ state: 'installing', pagesPending: true });
  await page.getByText(/Installing the web pages/).waitFor();
  mock.setUpdate({ state: 'failed', progress: null, error: 'Could not reach the release server.' });
  await page.locator('#update-error').waitFor();
  assert.match(await page.locator('#update-state').textContent(), /web pages still need to be updated/);
  mock.setUpdate({ state: 'available', error: null, pagesPending: false });
  await page.getByRole('button', { name: 'Install now' }).click();
  await until(() => mock.commands.at(-1)?.cmd === 'update_install');
  assert.deepEqual(mock.commands.at(-1), { cmd: 'update_install' });
  mock.setUpdate({ supported: false, state: 'idle', available: null, progress: null });

  // ---- write token: asked once, sent as Bearer, kept for the tab only ------------------------
  await page.goto(url + '/#config/access');
  await page.locator('[data-key="http.token"]').fill('bench-token-0001');
  await page.locator('#bar-save').click();
  await barStatus(page, 'Saved');
  assert.equal(await page.locator('[data-key="http.token"]').inputValue(), '');
  assert.ok((await page.locator('[data-key="http.token"]').getAttribute('placeholder')).startsWith('unchanged'));
  await page.goto(url + '/#control');
  await mode('Spectrum').click();
  await band('Measuring the spectrum');
  assert.deepEqual(mock.commands.at(-1), { cmd: 'spectrum' }, 'this tab keeps the token it just set');
  assert.equal(await page.evaluate(() => localStorage.getItem('cuf-token')), null);

  // ---- firmware update -------------------------------------------------------------------
  const fwStatus = (text) => page.waitForFunction((t) => document.querySelector('#fw-status').textContent.includes(t), text);
  const send = async (name, buffer) => {
    await page.locator('#fw-file').setInputFiles({ name, mimeType: 'application/octet-stream', buffer });
    await page.getByRole('button', { name: 'Send the update' }).click();
  };
  await page.goto(url + '/#firmware');
  await page.waitForFunction(() => !document.querySelector('#fw-form button').disabled);
  assert.ok(await page.locator('#fw-locked').isHidden());
  await page.getByRole('button', { name: 'Send the update' }).click();
  await fwStatus('Choose an update file');
  await send('factory.bin', Buffer.alloc(300000, 0xff));
  await fwStatus('not an update file');
  page.once('dialog', (d) => d.accept());
  await send('firmware.bin', image('esp32-sx127x-26'));
  await fwStatus('another receiver type');
  assert.equal(mock.state().device.build, '0badc0de');
  assert.ok(await page.locator('#fw-form button').isEnabled(), 'can be tried again');
  page.once('dialog', (d) => d.accept());
  await send('firmware.bin', image('mock'));
  await fwStatus('being checked');
  assert.ok(await page.locator('#fw-form button').isDisabled());
  await page.locator('#fw-form').screenshot({ path: `${shots}/cufsonde-webui-fw-trial.png` });
  await fwStatus('Update complete: 0.2.1-test');
  await page.waitForFunction(() => document.querySelector('#fw-now').textContent.includes('ab12cd34'));
  assert.ok(await noOverflow(page));
  await page.screenshot({ path: `${shots}/cufsonde-webui-fw-done.png`, fullPage: true });
  // The web pages: the same form takes webui.bin; a damaged one is refused, a good one reloads the page.
  const damaged = webPages(); damaged[5000] ^= 1;
  page.once('dialog', (d) => d.accept());
  await send('webui.bin', damaged);
  await fwStatus('the web pages are unchanged');
  page.once('dialog', (d) => { assert.match(d.message(), /web pages from webui\.bin/); d.accept(); });
  const reloaded = page.waitForEvent('load');
  await send('webui.bin', webPages());
  await fwStatus('Web pages updated');
  await reloaded;
  await page.waitForFunction(() => document.querySelector('#fw-now')?.textContent.includes('ab12cd34'));

  const other = await context.newPage();   // a new tab has no token
  watch(other);
  const sent = mock.commands.length;
  await other.goto(url + '/#control');
  const sweep = other.locator('#ctl-modes').getByRole('button', { name: 'Spectrum' });
  await sweep.click();
  await other.locator('#token-cancel').click();
  await other.waitForFunction(() => document.querySelector('#ctl-status').textContent.includes('write token required'));
  assert.equal(mock.commands.length, sent, 'no command without the token');
  await sweep.click();
  await other.locator('#token-input').fill('bench-token-0001');
  await other.keyboard.press('Enter');
  await other.waitForFunction(() => document.querySelector('#radio-title').textContent === 'Measuring the spectrum');
  assert.deepEqual(mock.commands.at(-1), { cmd: 'spectrum' });
  await other.locator('#radio-action').click();
  await other.goto(url + '/#decoder');
  await other.locator('.sheet[data-ser="X0123456"]').waitFor();   // reading stays open
  await other.evaluate(() => sessionStorage.clear());
  await other.goto(url + '/#files');
  await other.locator('#token-input').fill('bench-token-0001');
  await other.keyboard.press('Enter');
  await other.getByRole('link', { name: /mypos[.]csv/ }).waitFor();
  await other.close();

  assert.deepEqual(errors, [], 'no page or console errors (includes CSP violations)');
  assert.deepEqual(external, []);
  console.log('CUFSonde web UI 0.2: live stream sheets, unknown values, control bodies, config/Wi-Fi/QRG round trip without secrets, offline Hunt and map, static rules, write token passed');
} finally {
  await browser.close();
  await close();
}
