// SPDX-License-Identifier: GPL-3.0-or-later
// Browser test of the USB set-up page (flasher/configure.html) against a receiver whose
// protocol side is the firmware's own code: test/cuf_usb_device_sim.cpp is compiled here with
// provision_cuf2.cpp (CUF2, line assembler), provision_core.cpp and the CUF1 parser, the
// application's settings write (config_apply.cpp) and settings.cpp. navigator.serial is
// replaced by a bridge to that process. No web server, no real serial port, no device.
//   PLAYWRIGHT_MODULE=$PWD/web/node_modules/playwright node test/cuf_usb_setup_test.mjs
import {createRequire} from 'node:module';
import {execFileSync, spawn} from 'node:child_process';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import readline from 'node:readline';
import {encode, validate} from '../flasher/provision-codec.js';
import {crc32, parseConfig, parseReply, putLine} from '../flasher/cuf2-codec.js';

const require = createRequire(import.meta.url), {chromium} = require(process.env.PLAYWRIGHT_MODULE || 'playwright');
const repo = path.resolve(import.meta.dirname, '..'), root = path.join(repo, 'flasher');
const origin = 'http://localhost:8766';

// ---- the receiver --------------------------------------------------------------------------
const tmp = await fs.mkdtemp(path.join(os.tmpdir(), 'cuf-usb-'));
const simPath = path.join(tmp, 'device-sim'), fwc = path.join(repo, 'firmware/components');
execFileSync(process.env.CXX || 'c++', ['-std=c++20', '-Wall', '-Wextra', '-Werror',
  ...['core/include', 'config/include', 'config/src', 'net/include', 'net/src', 'http/include', 'feeds/include'].map(d => '-I' + path.join(fwc, d)),
  '-I' + path.join(repo, 'firmware/main'), '-I' + path.join(repo, 'firmware/test'),
  path.join(repo, 'test/cuf_usb_device_sim.cpp'), path.join(fwc, 'config/src/json.cpp'), path.join(fwc, 'config/src/settings.cpp'),
  path.join(fwc, 'net/src/provision_core.cpp'), path.join(fwc, 'net/src/provision_cuf2.cpp'),
  path.join(repo, 'firmware/main/config_apply.cpp'), '-o', simPath], {stdio: 'inherit'});

// One receiver process. `onSerial` gets what it prints on its console; '@' control answers are kept apart.
// `args`: ['--cuf1-only'] for a receiver from before CUF2.
function receiver(onSerial = () => {}, args = []) {
  const child = spawn(simPath, args, {stdio: ['pipe', 'pipe', 'inherit']});
  const answers = [], waiters = [];
  readline.createInterface({input: child.stdout}).on('line', line => {
    if (line.startsWith('@')) { const w = waiters.shift(); if (w) w(line); else answers.push(line); } else onSerial(line + '\r\n');
  });
  return {
    write: text => child.stdin.write(text),
    control: text => new Promise(resolve => { waiters.push(resolve); child.stdin.write(text + '\n'); }),
    async settings() { return JSON.parse((await this.control('@dump')).slice('@SETTINGS '.length)); },
    stop: () => child.kill(),
  };
}

// ---- 1. The page's field checks agree with the firmware, case by case ----------------------
{
  const replies = [];
  let wake = null;
  const dev = receiver(text => { if (text.startsWith('CUF1 ')) { replies.push(text.trim()); wake?.(); } }, ['--cuf1-only']);
  const ask = async line => { dev.write(line); while (!replies.length) await new Promise(r => { wake = r; }); return replies.shift(); };
  const good = {ssid: 'Käyttö|x', wifiPassword: 'a=b c:d|e', name: 'web-1', lat: '60.25', lon: '-24.5', alt: '12', host: 'broker.example.org',
    port: '8883', user: 'u', mqttPassword: 'p', prefix: 'sond/web-1/', enabled: '1', backups: [{ssid: 'Vara', password: 'varaverkko1'}, {ssid: 'Avoin', password: ''}]};
  const cases = [{}, {enabled: '0', host: '', prefix: ''}, {wifiPassword: ''}, {ssid: 'ä'.repeat(16)}, {ssid: 'ä'.repeat(17)}, {ssid: ''}, {ssid: 'a\tb'},
    {wifiPassword: 'short'}, {wifiPassword: 'x'.repeat(63)}, {wifiPassword: 'x'.repeat(64)}, {wifiPassword: 'ä'.repeat(32)},
    {name: ''}, {name: 'a'.repeat(14)}, {name: 'a'.repeat(15)}, {name: '-a'}, {name: 'a-'}, {name: 'a b'}, {name: 'ä'},
    {lat: '90'}, {lat: '90.01'}, {lat: ''}, {lat: 'abc'}, {lon: '-180'}, {lon: '180.5'}, {alt: '-500'}, {alt: '9000.5'}, {alt: ''},
    {host: 'mqtt://x'}, {host: '192.168.1.10'}, {host: 'h'.repeat(63)}, {host: 'h'.repeat(64)}, {host: ''}, {host: 'under_score'},
    {port: '1'}, {port: '0'}, {port: '65535'}, {port: '65536'}, {port: ''}, {port: '18a'},
    {prefix: 'a'}, {prefix: 'a/+/'}, {prefix: 'a#/'}, {prefix: ''}, {prefix: 'p'.repeat(62) + '/'}, {prefix: 'p'.repeat(63) + '/'},
    {user: 'u'.repeat(63)}, {user: 'u'.repeat(64)}, {mqttPassword: 'p'.repeat(64)}, {mqttPassword: 'a\u0001'},
    {backups: []}, {backups: [{ssid: 'Käyttö|x', password: ''}]}, {backups: [{ssid: 'A', password: ''}, {ssid: 'A', password: ''}]},
    {backups: [{ssid: '', password: ''}]}, {backups: [{ssid: 'A', password: '1234567'}]},
    {backups: Array.from({length: 8}, (_, i) => ({ssid: 'n' + i, password: 'password' + i}))},
    {backups: Array.from({length: 9}, (_, i) => ({ssid: 'n' + i, password: ''}))}];
  let accepted = 0;
  for (const change of cases) {
    const v = {...good, ...change}, page = Object.keys(validate(v)).length === 0, answer = await ask(encode(v));
    assert.ok(answer === 'CUF1 STAGED' || answer === 'CUF1 ERR invalid fields', answer);
    assert.equal(page, answer === 'CUF1 STAGED', `page and firmware disagree on ${JSON.stringify(change)}: firmware says ${answer}`);
    accepted += page;
  }
  assert.ok(accepted >= 15 && cases.length - accepted >= 25);
  dev.stop();
  console.log(`USB set-up field checks: page and firmware agree on ${cases.length} requests (${accepted} accepted, ${cases.length - accepted} refused)`);
}

// ---- 2. The page in a browser --------------------------------------------------------------
const browser = await chromium.launch({headless: true, executablePath: process.env.CHROMIUM_EXECUTABLE || undefined});
const foreign = [], errors = [];
let page = null, dev = null;
// How the fake port behaves: firmware | silent | other | future | corrupt | drop-on-restart;
// request: ok | cancel; open: ok | busy.
// outgoing(text): changes or drops (null) what the page writes before the receiver gets it.
const port = {mode: 'firmware', request: 'ok', open: 'ok', sent: [], outgoing: null};
const push = text => page.evaluate(t => window.__serialPush(t), text).catch(() => {});

async function newContext(withSerial) {
  const context = await browser.newContext({viewport: {width: 390, height: 844}});
  await context.route('**/*', async r => {
    const url = new URL(r.request().url());
    if (url.origin !== origin) { foreign.push(url.href); return r.abort(); }
    const p = url.pathname === '/' ? '/index.html' : url.pathname;
    if (p.startsWith('/releases/')) return r.fulfill({status: 404, body: ''});
    return r.fulfill({body: await fs.readFile(path.join(root, p)),
      contentType: p.endsWith('.js') ? 'text/javascript' : p.endsWith('.css') ? 'text/css' : 'text/html'});
  });
  if (!withSerial) { await context.addInitScript(() => { delete Navigator.prototype.serial; }); return context; }
  await context.exposeFunction('__portRequest', () => port.request);
  await context.exposeFunction('__portOpen', () => port.open);
  await context.exposeFunction('__portWrite', text => {
    port.sent.push(text);
    if (port.outgoing) text = port.outgoing(text);
    if (text == null) return;
    if (port.mode === 'silent') return;
    if (port.mode === 'other') return void push('[E][RX_FSK.ino:1812] unknown input\r\nrdzTTGOsonde ready\r\n');
    if (port.mode === 'future') return void (text.includes('!CUF?') && push('CUF1 HELLO v9\r\n'));
    if (port.mode === 'corrupt' && text.includes('!CUF1|')) return void dev.write('!CUF1|zz\n');
    dev.write(text);
    if (port.mode === 'drop-on-restart' && text.includes('!CUF REBOOT')) setTimeout(() => page.evaluate(() => window.__serialDrop()), 300);
  });
  await context.addInitScript(() => {
    let incoming = null;
    window.__serialPush = text => incoming?.enqueue(new TextEncoder().encode(text));
    window.__serialDrop = () => incoming?.error(new Error('The device has been lost.'));
    const device = {
      async open() {
        if (await window.__portOpen() === 'busy') throw new DOMException('Failed to open serial port.', 'NetworkError');
        this.readable = new ReadableStream({start(c) { incoming = c; }});
        this.writable = new WritableStream({write: bytes => window.__portWrite(new TextDecoder().decode(bytes))});
      },
      async close() { incoming = null; },
    };
    Object.defineProperty(navigator, 'serial', {configurable: true, value: {async requestPort() {
      if (await window.__portRequest() === 'cancel') throw new DOMException('No port selected by the user.', 'NotFoundError');
      return device;
    }}});
  });
  return context;
}

const text = id => page.locator(`[id="${id}"]`).textContent();
const shows = (id, part, ms = 15000) => page.waitForFunction(([i, p]) => document.getElementById(i).textContent.includes(p), [id, part], {timeout: ms})
  .catch(async e => { if (process.env.CUF_TEST_TRACE) console.error(port.sent.slice(-8), typeof seen === 'undefined' ? '' : seen.slice(-8)); throw Error(`waited for "${part}" in #${id}, which says: ${await text(id)}`, {cause: e}); });
const fits = () => page.evaluate(() => document.documentElement.scrollWidth <= innerWidth);
const labelled = () => page.evaluate(() => [...document.querySelectorAll('input, button, select')].every(e =>
  e.tagName === 'BUTTON' ? e.textContent.trim() || e.getAttribute('aria-label') : e.labels.length > 0));
const station = {ssid: 'Käyttö|verkko', wifiPassword: 'a=b c:d|e', name: 'oh3-rx', lat: '60.1699', lon: '24.9384', alt: '120',
  host: 'broker.example.org', port: '8883', user: 'asema', mqttPassword: 'mqtt-salainen', prefix: 'sond/oh3-rx/'};
async function fill(values = station) {
  for (const [k, v] of Object.entries(values)) await page.locator('#' + k).fill(v);
  await page.locator('#enabled').check();
}
async function open(mode = 'firmware') {
  Object.assign(port, {mode, request: 'ok', open: 'ok', sent: [], outgoing: null});
  await page.goto(origin + '/configure.html');
}
const connect = async () => { await page.locator('#connect').click(); await shows('link', 'Connected to a CUFSonde receiver'); };

try {
  // 2a. A browser without Web Serial is told so on both pages; nothing can be started.
  let context = await newContext(false);
  page = await context.newPage(); page.on('pageerror', e => errors.push(e.message));
  await page.goto(origin + '/configure.html');
  assert.match(await text('browser'), /cannot reach USB serial devices.*Chrome or Edge on a computer/);
  assert.ok(await page.locator('#connect').isDisabled() && await page.locator('#save').isDisabled());
  assert.ok(await fits() && await labelled());
  await page.goto(origin + '/index.html');
  await shows('list-status', 'No firmware packages');
  assert.match(await text('browser'), /cannot reach USB serial devices/);
  assert.ok(await page.locator('#prepare').isDisabled());
  await context.close();

  context = await newContext(true);
  page = await context.newPage(); page.on('pageerror', e => errors.push(e.message));
  // Console output reaches the page in pieces, as from a real port.
  let order = Promise.resolve();
  const pieces = line => { const cut = Math.ceil(line.length / 2); order = order.then(() => push(line.slice(0, cut))).then(() => push(line.slice(cut))); };
  dev = receiver(pieces, ['--cuf1-only']);

  // 2b. Round trip: connect, refuse an incomplete form, send, restart, confirmed by the receiver.
  await open();
  assert.ok(await page.locator('#browser').isHidden());
  assert.ok(await page.locator('#save').isDisabled() && await page.locator('#reboot').isDisabled());
  assert.ok(await page.locator('#waiting').isVisible() && await page.locator('#settings').isHidden() && await page.locator('#config').isHidden());
  await connect();
  assert.match(await text('link'), /no settings from USB set-up in use/);
  // A receiver from before CUF2 gets the CUF1 form, and is told so.
  assert.ok(port.sent.some(t => t.includes('!CUF2?')));
  assert.ok(await page.locator('#settings').isVisible() && await page.locator('#config').isHidden() && await page.locator('#waiting').isHidden());
  assert.match(await text('older'), /older firmware.*cannot show its current ones.*Install the current CUFSonde firmware/);
  await page.locator('#save').click();
  await shows('result', 'fields need a correction. Nothing was sent.');
  assert.equal(await page.locator('#ssid').getAttribute('aria-invalid'), 'true');
  assert.match(await text('ssid-problem'), /name of the Wi-Fi network/);
  assert.ok(await page.locator('#ssid').evaluate(e => e === document.activeElement), 'focus goes to the first field to fix');
  assert.ok(!port.sent.some(t => t.includes('!CUF1|')));

  await fill();
  await page.locator('#add-wifi').click(); await page.locator('#add-wifi').click(); await page.locator('#add-wifi').click();
  await page.locator('[id="backup0.ssid"]').fill('Vara'); await page.locator('[id="backup0.password"]').fill('varaverkko1');
  await page.locator('[id="backup1.ssid"]').fill('Poistettava');
  await page.locator('[id="backup2.ssid"]').fill('Avoin');
  await page.getByRole('button', {name: 'Remove network 3'}).click();           // rows are renumbered
  assert.equal(await page.locator('[id="backup1.ssid"]').inputValue(), 'Avoin');
  assert.ok(await fits() && await labelled());
  await page.locator('#save').click();
  await shows('result', 'The receiver stored the settings');
  assert.equal(await page.locator('#wifiPassword').inputValue(), '');
  assert.equal(await page.locator('#mqttPassword').inputValue(), '');
  assert.equal(await page.locator('[id="backup0.password"]').inputValue(), '');
  const frame = port.sent.find(t => t.includes('!CUF1|'));
  assert.ok(frame && !frame.includes('mqtt-salainen') && !frame.includes('varaverkko1') && /^\n!CUF1\|[0-9a-f|]+\n$/.test(frame));
  assert.equal((await dev.settings()).station.name, 'cufsonde', 'stored only; not in use before the restart');
  await page.locator('#reboot').click();
  await shows('result', 'Done. The receiver restarted with the new settings');
  assert.match(await text('result'), /joins the network "Käyttö\|verkko".*IP line of its display.*192\.168\.4\.1/s);
  assert.match(await text('link'), /settings from the last USB set-up are in use/);
  let s = await dev.settings();
  assert.deepEqual(s.station, {name: 'oh3-rx', lat: 60.1699, lon: 24.9384, alt: 120, gps: true, battery_mah: 0});
  assert.deepEqual(s.wifi.networks, [{ssid: 'Käyttö|verkko', password: 'a=b c:d|e'}, {ssid: 'Vara', password: 'varaverkko1'}, {ssid: 'Avoin', password: ''}]);
  assert.deepEqual(s.wifi.ap, {ssid: 'CUFSonde', password: 'CUFSonde-setup'});
  assert.deepEqual({...s.mqtt, report_interval_s: undefined, position_interval_s: undefined}, {enabled: true, host: 'broker.example.org', port: 8883, user: 'asema',
    password: 'mqtt-salainen', prefix: 'sond/oh3-rx/', report_interval_s: undefined, position_interval_s: undefined});
  assert.equal(s.http.token, '');

  // 2c. A second set-up puts its network first and keeps the ones the receiver already had.
  await open(); await connect();
  assert.match(await text('link'), /settings from the last USB set-up are in use/);
  await fill({...station, ssid: 'Uusi', wifiPassword: '', name: 'oh3-rx2'});
  await page.locator('#enabled').uncheck();
  await page.locator('#save').click(); await shows('result', 'The receiver stored the settings');
  // Leaving with settings stored: the next connection says so and offers the restart.
  await page.locator('#disconnect').click(); await shows('link', 'Disconnected.');
  assert.ok(await page.locator('#reboot').isDisabled());
  await connect();
  assert.match(await text('link'), /wait for a restart/);
  await page.locator('#reboot').click(); await shows('result', 'Done.');
  s = await dev.settings();
  assert.deepEqual(s.wifi.networks.map(n => n.ssid), ['Uusi', 'Käyttö|verkko', 'Vara', 'Avoin']);
  assert.equal(s.station.name, 'oh3-rx2'); assert.equal(s.mqtt.enabled, false);

  // 2d. The receiver's own refusals are passed on in words.
  await open(); await connect(); await fill();
  assert.equal(await dev.control('@fail-stage 1'), '@OK');
  await page.locator('#save').click(); await shows('result', 'could not store the settings (its answer: storage error)');
  assert.ok(await page.locator('#reboot').isDisabled());
  assert.equal(await page.locator('#wifiPassword').inputValue(), station.wifiPassword, 'a failed send keeps what was typed');
  await dev.control('@fail-stage 0');
  port.mode = 'corrupt';
  await page.locator('#save').click(); await shows('result', 'refused the settings (its answer: invalid fields)');
  port.mode = 'firmware';
  await dev.control('@fail-save 1');
  await page.locator('#save').click(); await shows('result', 'The receiver stored the settings');
  await page.locator('#reboot').click(); await shows('result', 'could not save the settings');
  assert.ok(await page.locator('#reboot').isEnabled());
  await dev.control('@fail-save 0');
  await page.locator('#reboot').click(); await shows('result', 'Done.');
  await dev.control('@invalid-base');
  await fill(); await page.locator('#save').click(); await shows('result', 'The receiver stored the settings');
  await page.locator('#reboot').click(); await shows('result', 'did not take the settings into use');
  assert.equal((await dev.settings()).station.name, 'oh3-rx', 'settings stay as they were');

  // 2e. The USB port disappears at the restart (boards with native USB).
  await open('drop-on-restart'); await connect(); await fill({...station, name: 'oh3-usb'});
  await page.locator('#save').click(); await shows('result', 'The receiver stored the settings');
  await page.locator('#reboot').click(); await shows('result', 'USB connection ended during the restart');
  assert.ok(await page.locator('#connect').isEnabled() && await page.locator('#save').isDisabled());

  // 2f. Not a CUFSonde 0.2 receiver, or no receiver at all.
  await open(); port.request = 'cancel';
  await page.locator('#connect').click(); await shows('link', 'No port was chosen');
  port.request = 'ok'; port.open = 'busy';
  await page.locator('#connect').click(); await shows('link', 'could not be opened. Another program');
  assert.ok(await page.locator('#connect').isEnabled());
  await open('other'); await page.locator('#connect').click();
  await shows('link', 'sending text but did not answer as a CUFSonde receiver');
  assert.match(await text('link'), /other firmware.*Install CUFSonde first/);
  assert.ok(await page.locator('#heard').isVisible());
  assert.match(await text('heard-text'), /rdzTTGOsonde ready/);
  assert.ok(await page.locator('#connect').isEnabled() && await page.locator('#save').isDisabled());
  await open('future'); await page.locator('#connect').click();
  await shows('link', 'not in a way this page understands');
  await open('silent'); await page.locator('#connect').click();
  await shows('link', 'Nothing came from this port');
  assert.match(await text('link'), /cable carries data/);
  assert.ok(await page.locator('#heard').isHidden() && await fits());

  // ---- 3. A receiver with CUF2: the whole settings document ----------------------------------
  dev.stop();
  const SECRETS = ['wifi-SECRET-0001', 'ap-SECRET-0001', 'mqtt-SECRET-0001', 'token-SECRET-0001'];
  const seen = [];       // every console line of the receiver
  let incoming = null;   // (line) => line | null, to damage or drop what the receiver prints
  let logNo = 0;
  dev = receiver(line => {
    seen.push(line);
    if (incoming) line = incoming(line);
    if (line == null) return;
    // The receiver's log shares the console: lines before and after every answer, in pieces.
    pieces(`\u001b[0;32mI (${5000 + logNo++}) cuf.rx: window done, channel 2, no signal CUF\u001b[0m\r\n`);
    pieces(line);
    pieces(`I (${5000 + logNo++}) provision: USB set-up task stack left 4312 B\r\n`);
  });
  const stored = {
    station: {name: 'oh3-rx', lat: 60.1699, lon: 24.9384, alt: 120},
    wifi: {ap: {ssid: 'CUFSonde', password: SECRETS[1]}, networks: [{ssid: 'Käyttö|verkko', password: SECRETS[0]}, {ssid: 'Avoin', password: ''}]},
    mqtt: {enabled: true, host: 'broker.example.org', port: 8883, user: 'asema', password: SECRETS[2], prefix: 'sond/oh3-rx/'},
    channels: [{freq_hz: 402700000, type: 'DFM', active: true, name: ''}, {freq_hz: 403500000, type: 'RS41', active: false, name: 'Jokioinen'}],
    http: {token: SECRETS[3]},
  };
  assert.equal(await dev.control('@load ' + JSON.stringify(stored)), '@OK');
  const field = id => page.locator(`[id="${id}"]`);
  const value = id => field(id).inputValue();
  const puts = () => port.sent.filter(t => t.includes('!CUF2 PUT '));
  const gets = () => port.sent.filter(t => t.includes('!CUF2 GET')).length;
  const connect2 = async () => { await page.locator('#connect').click(); await shows('outcome', 'were read from the receiver'); };
  const write = () => page.locator('#write').click();

  // 3a. Connect: the form shows what the receiver holds; secrets only as "set" or "not set".
  await open(); await connect2();
  assert.ok(await page.locator('#config').isVisible() && await page.locator('#settings').isHidden() && await page.locator('#waiting').isHidden());
  assert.equal(await value('station.name'), 'oh3-rx');
  assert.equal(await value('station.lat'), '60.1699');
  assert.equal(await value('mqtt.port'), '8883');
  assert.ok(await field('mqtt.enabled').isChecked());
  assert.equal(await value('net0.ssid'), 'Käyttö|verkko');
  assert.equal(await value('net1.ssid'), 'Avoin');
  assert.equal(await value('ch0.freq'), '402.700');
  assert.equal(await value('ch1.freq'), '403.500');
  assert.equal(await value('ch0.type'), 'DFM');
  assert.ok(await field('ch0.active').isChecked() && !await field('ch1.active').isChecked());
  assert.equal(await value('ch1.name'), 'Jokioinen');
  assert.equal(await value('scan.altitude_m'), '1500');
  assert.equal(await value('radio.bandwidth.dfm.rx_hz'), '10400');
  assert.equal(await value('display.saver_mode'), '0');
  assert.equal(await value('board.type'), 'auto');
  assert.ok(await field('board.pins.radio_sck').isHidden());
  for (const board of ['tbeam_07', 'm5_core', 'm5_core2', 'cyd']) {
    await field('board.type').selectOption(board);
    assert.ok(await field('board.pins.radio_sck').isHidden(), board);
  }
  await field('board.type').selectOption('auto');
  assert.equal(await value('update.channel'), 'prod');
  assert.ok(await field('update.auto').isChecked());
  assert.equal(await value('update.interval_days'), '7');
  for (const id of ['mqtt.password', 'wifi.ap.password', 'http.token', 'net0.password']) assert.equal(await value(id), '');
  assert.match(await text('mqtt.password-state'), /^Set\./);
  assert.match(await text('http.token-state'), /^Set\./);
  assert.match(await text('net0.password-hint'), /A password is stored/);
  assert.match(await text('net1.password-hint'), /Empty for an open network/);
  assert.ok(await field('net0.clear').isVisible() && await field('net1.clear').isHidden());
  assert.ok(await fits() && await labelled());
  const html = await page.content();
  for (const secret of SECRETS) assert.ok(!html.includes(secret) && !seen.some(l => l.includes(secret)), 'no secret leaves the receiver');
  // Every key of the document the receiver sent has a control (lists by their first row).
  const doc = parseConfig(seen.find(l => l.startsWith('CUF2 CONFIG ')).trim()).config;
  const leaves = (o, at = '') => Object.entries(o).flatMap(([k, v]) => v && typeof v === 'object' && !Array.isArray(v) ? leaves(v, at + k + '.') : [at + k]);
  const missing = [];
  for (const key of leaves(doc)) {
    if (key === 'version' || key === 'wifi.networks' || key === 'channels') continue;
    const id = key.replace(/_set$/, '');
    if (!await field(id).count()) missing.push(key);
  }
  assert.deepEqual(missing, [], 'settings keys without a control');
  for (const id of ['net0.ssid', 'net0.password', 'ch0.freq', 'ch0.type', 'ch0.name', 'ch0.active', 'add-networks', 'add-channels']) assert.equal(await field(id).count(), 1, id);

  // Nothing changed: nothing is sent.
  await write(); await shows('outcome', 'Nothing has been changed');
  assert.equal(puts().length, 0);

  // 3b. Changes in several sections, one write, read back.
  await field('station.name').fill('oh3-rx2');
  await field('station.alt').fill('');
  await field('board.type').selectOption('custom');
  for (const [key, pin] of Object.entries({ radio_sck: 5, radio_miso: 39, radio_mosi: 23, radio_cs: 18 })) {
    await field(`board.pins.${key}`).fill(String(pin));
  }
  await field('outputs.aprs.enabled').check();
  await field('outputs.aprs.host').fill('127.0.0.1');
  await field('outputs.aprs.callsign').fill('n0test-11');
  await field('outputs.aprs.passcode').fill('01234');
  await field('update.channel').selectOption('dev');
  await field('update.auto').uncheck();
  await field('update.interval_days').fill('30');
  await page.locator('#add-networks').click();
  await field('net2.ssid').fill('Vara'); await field('net2.password').fill('varaverkko1');
  await field('mqtt.port').fill('1883');
  await field('ch0.freq').fill('402,9');
  await page.locator('#add-channels').click();
  await field('ch2.freq').fill('405.3125'); await field('ch2.type').selectOption('M10M20'); await field('ch2.name').fill('Tartu');
  await field('scan.altitude_m').fill('900');
  assert.equal(await value('scan.mode'), 'list'); assert.ok(await field('scan.follow').isChecked()); assert.equal(await value('scan.sweep.types'), 'RS41');
  assert.ok(await field('scan.sweep.step_khz').isHidden(), 'only the settings of the chosen way');
  await field('scan.import.enabled').check(); await field('scan.import.distance_km').fill('300');
  await field('scan.mode').selectOption('sweep'); await field('scan.sweep.step_khz').fill('50'); await field('scan.sweep.types').fill('rs41 dfm');
  assert.ok(await field('scan.import.enabled').isHidden());
  await field('scan.follow').uncheck();
  await page.getByText('Radio', {exact: true}).click();
  await field('radio.bandwidth.rs41.rx_hz').fill('7800');
  await page.getByText('Display and history', {exact: true}).click();
  await field('display.saver_mode').selectOption('2');
  await field('http.token').fill('uusi-token-0002');
  assert.ok(await fits() && await labelled());
  await write();
  await shows('outcome', 'The receiver stored the settings. The form now shows what it holds.');
  assert.match(await text('outcome'), /only when it restarts: press Restart receiver/);
  assert.ok(await page.locator('#restart').evaluate(e => e === document.activeElement && e.classList.contains('primary')));
  assert.equal(puts().length, 1);
  const sentLine = /^\n!CUF2 PUT (\d+) ([0-9a-f]{8}) (.*)\n$/s.exec(puts()[0]);
  assert.ok(sentLine && !sentLine[3].includes('\n'));
  assert.equal(Buffer.byteLength(sentLine[3]), Number(sentLine[1]));
  assert.equal(crc32(sentLine[3]), parseInt(sentLine[2], 16));
  const patch = JSON.parse(sentLine[3]);
  assert.deepEqual(Object.keys(patch).sort(), ['board', 'channels', 'display', 'http', 'mqtt', 'outputs', 'radio', 'scan', 'station', 'update', 'wifi'], 'only what changed is sent');
  assert.deepEqual(patch.board, {type: 'custom', pins: {radio_sck: 5, radio_miso: 39, radio_mosi: 23, radio_cs: 18}});
  assert.deepEqual(patch.update, {channel: 'dev', auto: false, interval_days: 30});
  assert.deepEqual(patch.mqtt, {port: 1883});
  assert.deepEqual(patch.wifi, {networks: [{ssid: 'Käyttö|verkko'}, {ssid: 'Avoin'}, {ssid: 'Vara', password: 'varaverkko1'}]});
  let s2 = await dev.settings();
  assert.equal(s2.outputs.aprs.host, '127.0.0.1');
  assert.equal(s2.outputs.aprs.callsign, 'N0TEST-11');
  assert.equal(s2.outputs.aprs.passcode, '01234');
  assert.equal(await value('outputs.aprs.passcode'), '');
  assert.deepEqual(s2.station, {name: 'oh3-rx2', lat: 60.1699, lon: 24.9384, alt: null, gps: true, battery_mah: 0});
  assert.deepEqual(s2.wifi.networks, [{ssid: 'Käyttö|verkko', password: SECRETS[0]}, {ssid: 'Avoin', password: ''}, {ssid: 'Vara', password: 'varaverkko1'}]);
  assert.deepEqual(s2.wifi.ap, {ssid: 'CUFSonde', password: SECRETS[1]});
  assert.equal(s2.mqtt.port, 1883); assert.equal(s2.mqtt.password, SECRETS[2]);
  assert.deepEqual(s2.channels, [{freq_hz: 402900000, type: 'DFM', active: true, name: ''}, {freq_hz: 403500000, type: 'RS41', active: false, name: 'Jokioinen'},
    {freq_hz: 405312500, type: 'M10M20', active: true, name: 'Tartu'}]);
  assert.deepEqual(patch.scan, {follow: 'first', altitude_m: 900, mode: 'sweep', sweep: {step_khz: 50, types: ['RS41', 'DFM']}, import: {enabled: true, distance_km: 300}});
  assert.deepEqual(s2.scan.sweep, {start_khz: 400000, end_khz: 406000, step_khz: 50, types: ['RS41', 'DFM']});
  assert.deepEqual(s2.scan.import, {enabled: true, distance_km: 300, max_age_h: 2, interval_min: 15}); assert.equal(s2.scan.mode, 'sweep'); assert.equal(s2.scan.follow, 'first');
  assert.equal(await value('scan.sweep.types'), 'RS41, DFM');
  assert.equal(s2.scan.altitude_m, 900); assert.equal(s2.radio.bandwidth.rs41.rx_hz, 7800); assert.equal(s2.radio.bandwidth.rs41.afc_hz, 12500);
  assert.equal(s2.display.saver_mode, 2); assert.equal(s2.http.token, 'uusi-token-0002');
  // Read back: the form equals the receiver's document, typed secrets are gone from the page.
  assert.equal(await value('http.token'), ''); assert.equal(await value('net2.password'), '');
  assert.equal(await value('ch0.freq'), '402.900'); assert.equal(await value('ch2.freq'), '405.3125');
  assert.equal(await value('station.alt'), '');
  assert.match(await text('net2.password-hint'), /A password is stored/);
  await write(); await shows('outcome', 'Nothing has been changed');
  assert.equal(puts().length, 1, 'the form read back equals what the receiver holds');
  // Restart: the page waits for the receiver and reads the settings again.
  await page.locator('#restart').click();
  await shows('outcome', 'The receiver restarted. The settings below were read from it after the restart.');
  assert.ok(!await page.locator('#restart').evaluate(e => e.classList.contains('primary')));
  assert.equal(await value('station.name'), 'oh3-rx2');

  // 3c. Secrets: removed only by the tick box; a renamed network does not keep the old password.
  await field('mqtt.password.clear').check();
  assert.ok(await field('mqtt.password').isDisabled());
  await field('net0.clear').check();
  await field('net2.ssid').fill('Vara2');
  assert.match(await text('net2.password-hint'), /Empty for an open network/);
  await page.getByRole('button', {name: 'Remove network 2'}).click();
  assert.equal(await value('net1.ssid'), 'Vara2');
  await page.getByRole('button', {name: 'Remove channel 1'}).click();
  await write(); await shows('outcome', 'The receiver stored the settings');
  s2 = await dev.settings();
  assert.equal(s2.mqtt.password, '');
  assert.deepEqual(s2.wifi.networks, [{ssid: 'Käyttö|verkko', password: ''}, {ssid: 'Vara2', password: ''}]);
  assert.deepEqual(s2.channels.map(c => c.freq_hz), [403500000, 405312500]);
  assert.equal(s2.http.token, 'uusi-token-0002'); assert.equal(s2.wifi.ap.password, SECRETS[1]);
  assert.match(await text('mqtt.password-state'), /^Not set/);
  assert.ok(await field('mqtt.password.clear').isHidden());
  await field('http.token.clear').check();
  await write(); await shows('outcome', 'These are in use. Settings written earlier still wait for a restart');
  assert.equal((await dev.settings()).http.token, '');

  // 3d. The receiver refuses a value: its reason is shown at that field, nothing is stored.
  const before = JSON.stringify(await dev.settings());
  const refused = async (id, typed, label, reason) => {
    await field(id).fill(typed);
    await write();
    await shows('outcome', `The receiver refused "${label}": ${reason}. Nothing was changed.`);
    assert.equal(await field(id).getAttribute('aria-invalid'), 'true');
    assert.equal(await text(id + '-problem'), `The receiver does not accept this: ${reason}.`);
    assert.ok(await field(id).isVisible() && await field(id).evaluate(e => e === document.activeElement), 'focus goes to the refused field');
    assert.ok((await field(id).getAttribute('aria-describedby')).split(' ').includes(id + '-problem'));
    assert.equal(JSON.stringify(await dev.settings()), before);
  };
  await refused('mqtt.port', '70000', 'Port', 'out of range');
  await field('mqtt.port').fill('1883');
  assert.equal(await field('mqtt.port').getAttribute('aria-invalid'), null, 'typing clears the mark');
  await refused('station.name', 'aivan-liian-pitka-nimi', 'Station name', '1 to 14 characters');
  await field('station.name').fill('oh3-rx2');
  await refused('ch1.freq', '433.9', 'Frequency, MHz', '395 to 410 MHz');       // channels[1].freq_hz
  await field('ch1.freq').fill('405.3125');
  await page.locator('#add-networks').click();
  await field('net2.ssid').fill('Kolmas');
  await refused('net2.password', 'lyhyt', 'Password', 'empty or 8 to 63 bytes');  // wifi.networks[2].password
  await page.getByRole('button', {name: 'Remove network 3'}).click();
  await refused('http.token', 'lyhyt', 'Write token of the web pages', 'empty or 12 to 64 characters');
  await field('http.token').fill('');
  await page.reload(); await connect2();                                          // folded sections are closed again
  assert.ok(await field('radio.bandwidth.dfm.afc_hz').isHidden());
  await field('radio.bandwidth.dfm.afc_hz').evaluate(e => { e.value = '100'; });
  await write();
  await shows('outcome', 'The receiver refused "DFM receive filter, Hz": 2600 to 250000 Hz');  // radio.bandwidth.dfm
  assert.ok(await field('radio.bandwidth.dfm.rx_hz').isVisible(), 'the folded section opens for the refused field');
  await field('radio.bandwidth.dfm.afc_hz').fill('20800');
  await field('station.lat').fill('');                                            // path "station": lat without lon
  await write(); await shows('outcome', 'The receiver refused "Latitude, degrees": lat and lon go together');
  await field('station.lat').fill('60.1699');
  // What cannot be put into a document at all is caught by the page.
  await field('scan.altitude_m').fill('abc'); await field('mqtt.port').fill('18.5'); await field('ch0.freq').fill('x');
  const putsBefore = puts().length;
  await write(); await shows('outcome', '3 fields need a correction. Nothing was sent.');
  assert.equal(puts().length, putsBefore);
  assert.equal(await text('scan.altitude_m-problem'), 'This is not a number.');
  assert.equal(await text('mqtt.port-problem'), 'A whole number is needed here.');
  assert.match(await text('ch0.freq-problem'), /frequency in MHz/);
  assert.equal(JSON.stringify(await dev.settings()), before);

  // 3e. Storage failure and a receiver that is still starting.
  await page.locator('#reread').click(); await shows('outcome', 'Changes that were not written are gone.');
  assert.equal(await value('scan.altitude_m'), '900');
  await dev.control('@fail-save 1');
  await field('scan.altitude_m').fill('1000');
  await write(); await shows('outcome', 'could not store the settings (its answer: storage)');
  assert.equal(await value('scan.altitude_m'), '1000', 'a failed write keeps what was typed');
  await dev.control('@fail-save 0');
  await dev.control('@booting 1');
  setTimeout(() => dev.control('@booting 0'), 2500);
  await write(); await shows('outcome', 'They are all in use.');
  assert.ok(puts().length >= putsBefore + 3, 'asked again while the receiver answered busy');
  assert.equal((await dev.settings()).scan.altitude_m, 1000);

  // 3f. Damaged lines. A CONFIG line with a wrong length or checksum is not used but asked again.
  let hits = 0;
  const damage = line => line.startsWith('CUF2 CONFIG ') && hits++ < 1 ? line.replace('"altitude_m":1000', '"altitude_m":1900') : line;
  await open(); incoming = damage;
  await connect2();
  assert.equal(hits, 2); assert.equal(gets(), 2, 'asked once more after the damaged line');
  assert.equal(await value('scan.altitude_m'), '1000', 'the damaged line was not used');
  incoming = line => line.startsWith('CUF2 CONFIG ') ? line.slice(0, 60) + line.slice(61) : line;      // one byte lost, every time
  await open(); await page.locator('#connect').click();
  await shows('outcome', 'The settings could not be read');
  assert.equal(gets(), 3, 'bounded retries');
  assert.ok(await page.locator('#write').isDisabled() && await page.locator('#reread').isEnabled());
  incoming = null;
  await page.locator('#reread').click(); await shows('outcome', 'were read from the receiver');
  assert.ok(await page.locator('#write').isEnabled());
  // A PUT line damaged on its way to the receiver is refused by it (crc) and sent again.
  let flips = 0;
  port.outgoing = t => t.includes('!CUF2 PUT ') && flips++ < 1 ? t.replace('1100', '1109') : t;
  await field('scan.altitude_m').fill('1100');
  await write(); await shows('outcome', 'They are all in use.');
  assert.equal(puts().length, 2); assert.equal((await dev.settings()).scan.altitude_m, 1100);
  assert.ok(seen.some(l => l.startsWith('CUF2 ERR crc')));
  port.outgoing = t => t.includes('!CUF2 PUT ') ? t.replace(/\}\n$/, '\n') : t;                         // a byte lost, every time
  port.sent.length = 0;
  await field('scan.altitude_m').fill('1200');
  await write(); await shows('outcome', 'arrived damaged at the receiver three times (its answer: length)');
  assert.equal(puts().length, 3); assert.equal((await dev.settings()).scan.altitude_m, 1100);
  // An answer that never arrives: the write is repeated; the receiver's "no restart" may then
  // belong to the second, empty write, so the page asks for a restart to be sure.
  port.outgoing = null; port.sent.length = 0;
  let dropped = 0;
  incoming = line => line.startsWith('CUF2 OK') && dropped++ < 1 ? null : line;
  await field('station.name').fill('oh3-rx3');
  await write(); await shows('outcome', 'One try went unanswered, so restart the receiver to be sure', 20000);
  assert.equal(puts().length, 2); assert.equal((await dev.settings()).station.name, 'oh3-rx3');
  incoming = null;

  // 3g. The USB port disappears at the restart (boards with native USB).
  port.mode = 'drop-on-restart';
  await page.locator('#restart').click();
  await shows('outcome', 'USB connection ended during the restart');
  assert.ok(await page.locator('#connect').isEnabled() && await page.locator('#write').isDisabled());
  assert.ok(await fits());
  // The answers this page waited for, as the firmware gave them.
  assert.ok(seen.some(l => l.trim() === 'CUF2 READY max=6144') && seen.some(l => parseReply(l.trim())?.ok));
  assert.ok(putLine({a: 'ä'}).line === '!CUF2 PUT 10 ' + crc32('{"a":"ä"}').toString(16).padStart(8, '0') + ' {"a":"ä"}\n');

  assert.deepEqual(foreign, [], 'no third-party requests');
  assert.deepEqual(errors, []);
  console.log('USB set-up page, CUF2: every settings key has a control; read, change in eight sections, write, read back equal, restart; ' +
    'secrets kept, set and removed, never sent by the receiver; refused values shown at their field (scalar, list row, folded section); ' +
    'storage failure, busy receiver, damaged CONFIG and PUT lines retried three times at most, unanswered write, port lost at restart; ' +
    'log lines between all answers');
  console.log('USB set-up page: round trip with the firmware\'s CUF1 code (stage, restart, applied settings read back), kept networks, ' +
    'storage/invalid/save failures, port lost at restart, other firmware, unknown answer, silent port, busy port, no port chosen, ' +
    'browser without Web Serial; 390 px wide without sideways scrolling; no third-party requests');
} finally {
  dev?.stop(); await browser.close(); await fs.rm(tmp, {recursive: true, force: true});
}
