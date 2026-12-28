// SPDX-License-Identifier: GPL-3.0-or-later
// The development mock must behave as docs/API.md says, because the web UI and its browser
// test are developed against it. Plain Node, loopback only, no browser.
import { createHash } from 'node:crypto';
import assert from 'node:assert/strict';
import http from 'node:http';
import { createMock } from '../web/mock/mock-api.mjs';

const mock = createMock({ autoStart: false });
const server = http.createServer((req, res) => mock.handle(req, res, () => { res.writeHead(404); res.end(); }));
await new Promise((r) => server.listen(0, '127.0.0.1', r));
const base = `http://127.0.0.1:${server.address().port}`;
const json = { 'Content-Type': 'application/json' };
const call = async (method, path, body, headers = json) => {
  const res = await fetch(base + path, { method, headers, body: body === undefined ? undefined : (typeof body === 'string' ? body : JSON.stringify(body)) });
  const text = await res.text();
  return { status: res.status, headers: res.headers, body: text ? JSON.parse(text) : null, text };
};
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
let n = 0;
const ok = (cond, msg) => { assert.ok(cond, msg); n++; };
const eq = (a, b, msg) => { assert.deepEqual(a, b, msg); n++; };

try {
  // state: shape, unknown = null
  let r = await call('GET', '/api/state', undefined, {});
  eq(r.status, 200); eq(r.headers.get('cache-control'), 'no-store');
  eq(Object.keys(r.body).sort(), ['auth', 'battery', 'device', 'feeds', 'found', 'network', 'position', 'prediction', 'receiver', 'seq', 'sondes', 'temperature', 'update']);
  eq(r.body.feeds.aprs, 'off');
  eq(r.body.update, { supported: false, channel: 'prod', auto: true, intervalDays: 7, state: 'idle', noRelease: false, pagesPending: false,
    available: null, progress: null, error: null, checkedAge: null, nextCheck: null });
  eq(r.body.position.source, 'fixed'); eq(r.body.position.sats, null);
  eq(r.body.sondes, []); eq(r.body.auth.tokenRequired, false);

  for (let i = 0; i < 4; i++) mock.step();
  r = await call('GET', '/api/state', undefined, {});
  const dfm = r.body.sondes.find((s) => s.type === 'DFM');
  const rs41 = r.body.sondes.find((s) => s.ser === 'X0123456');
  ok(dfm && rs41, 'both sondes heard while scanning');
  for (const k of ['lat', 'lon', 'alt', 'posAge', 'vs', 'temp', 'humidity', 'batt', 'time']) eq(dfm[k], null, `DFM ${k} unknown is null`);
  ok(rs41.rssi < 0 && rs41.pressure === null && rs41.lat > 60, 'RS41 units: dBm negative, missing pressure null');

  // SD reads and KML use their own content types and never cache.
  r = await call('GET', '/api/files?path=%2F', undefined, {});
  eq(r.body.entries.map(({ name, folder }) => [name, folder]), [['2401', true], ['mypos.csv', false]]);
  eq(r.body.more, false);
  r = await call('GET', '/api/files?path=%2F2401', undefined, {});
  eq(r.body.entries[0].name, 'X0123456.csv');
  for (const uri of ['/api/files?path=/%2e%2e', '/api/files/%2ehidden', '/api/files/a%2fb', '/api/files?path=/a%00']) {
    eq((await call('GET', uri, undefined, {})).status, 400, uri);
  }
  let file = await fetch(base + '/api/files/2401/X0123456.csv');
  eq(file.headers.get('content-type'), 'text/csv; charset=utf-8');
  eq(file.headers.get('content-disposition'), 'attachment; filename="X0123456.csv"');
  eq(file.headers.get('cache-control'), 'no-store');
  eq(await file.text(), 'time,lat,lon\n');
  mock.setSdCard(false);
  eq((await call('GET', '/api/files', undefined, {})).status, 404);
  eq((await call('GET', '/api/files/mypos.csv', undefined, {})).status, 404);
  mock.setSdCard(true);
  file = await fetch(base + '/live.kml');
  eq(file.headers.get('content-type'), 'application/vnd.google-earth.kml+xml');
  const link = await file.text();
  ok(link.includes(`<href>${base}/dynamic.kml</href>`) && link.includes('<refreshInterval>10</refreshInterval>'));
  const kml = await (await fetch(base + '/dynamic.kml')).text();
  ok(kml.includes('<name>Receiver</name>') && kml.includes('<name>X0123456</name>') && kml.includes('<name>Trail</name>'));
  ok(!kml.includes('D21001234'), 'KML leaves out sondes with no position');

  // spectrum: 204 until a sweep exists
  r = await call('GET', '/api/spectrum', undefined, {});
  eq(r.status, 204); eq(r.text, '');

  // config: secrets never returned
  r = await call('GET', '/api/config', undefined, {});
  eq(r.status, 200);
  ok(!/secret/.test(r.text) && !/"password"/.test(r.text) && !/"token"/.test(r.text), 'no secret in config');
  eq(r.body.mqtt.password_set, true); eq(r.body.wifi.networks[0], { ssid: 'bench', password_set: true }); eq(r.body.http, { token_set: false });
  // the one settings schema (firmware/components/config): snake_case, Hz, per-family bandwidths
  eq(Object.keys(r.body), ['version', 'board', 'station', 'wifi', 'mqtt', 'outputs', 'prediction', 'scan', 'radio', 'channels', 'display', 'spectrum', 'history', 'http', 'update']);
  eq(r.body.board, { type: 'auto', pins: { radio_sck: -1, radio_miso: -1, radio_mosi: -1, radio_cs: -1,
    radio_reset: -1, oled_sda: -1, oled_scl: -1, oled_reset: -1, button: -1, gps_rx: -1 } });
  eq(r.body.outputs.aprs, { enabled: false, host: 'radiosondy.info', port: 14580, callsign: '', passcode_set: false });
  eq(r.body.update, { channel: 'prod', auto: true, interval_days: 7 });
  eq(r.body.channels[1], { freq_hz: 403500000, type: 'RS41', active: true, name: 'Jokioinen' });
  eq(r.body.scan, { mode: 'list', follow: 'descending', altitude_m: 1500, manual_lock_min: 15, rs92_orbits: true,
    import: { enabled: false, distance_km: 150, max_age_h: 2, interval_min: 15 },
    sweep: { start_khz: 400000, end_khz: 406000, step_khz: 100, types: ['RS41'] } }); eq(r.body.radio.bandwidth.rs41, { rx_hz: 6300, afc_hz: 12500 });
  eq(r.body.mqtt.user, 'rx'); eq(r.body.mqtt.report_interval_s, 60);

  // write guards
  eq((await call('PUT', '/api/config', 'scan=1', { 'Content-Type': 'application/x-www-form-urlencoded' })).status, 415);
  eq((await call('PUT', '/api/config', '{"scan":', json)).body.error.code, 'bad_json');
  eq((await call('PUT', '/api/config', '[1]', json)).status, 400);
  eq((await call('PUT', '/api/config', { station: { name: 'x'.repeat(9000) } })).status, 413);
  eq((await call('POST', '/api/control', { cmd: 'scan' }, { ...json, Origin: 'http://evil.example' })).body.error.code, 'cross_origin');
  eq((await call('GET', '/api/config', undefined, { Origin: 'http://evil.example' })).status, 403);
  eq(mock.commands.length, 0);

  eq((await call('PUT', '/api/config', { board: { type: 'custom' } })).body.error.field, 'board.pins.radio_sck');
  r = await call('PUT', '/api/config', { board: { type: 'custom', pins: { radio_sck: 5, radio_miso: 39, radio_mosi: 23, radio_cs: 18 } } });
  eq(r.body.restartRequired, true); eq(r.body.config.board.pins.radio_miso, 39);
  eq((await call('PUT', '/api/config', { board: { pins: { radio_cs: 5 } } })).body.error.field, 'board.pins.radio_cs');
  eq((await call('PUT', '/api/config', { board: { pins: { oled_reset: 39 } } })).body.error.field, 'board.pins.oled_reset');
  r = await call('PUT', '/api/config', { outputs: { aprs: { enabled: true, callsign: 'n0test-11', passcode: '01234' } } });
  eq(r.body.restartRequired, true);
  eq(r.body.config.outputs.aprs.callsign, 'N0TEST-11');
  eq(r.body.config.outputs.aprs.passcode_set, true);
  ok(!r.text.includes('01234') && !r.text.includes('"passcode"'));
  eq((await call('PUT', '/api/config', { outputs: { aprs: { passcode: '' } } })).body.error.field, 'outputs.aprs.passcode');
  r = await call('PUT', '/api/config', { outputs: { aprs: { enabled: false, passcode: '' } } });
  eq(r.body.config.outputs.aprs.passcode_set, false);
  eq((await call('PUT', '/api/config', { update: { interval_days: 31 } })).body.error.field, 'update.interval_days');
  r = await call('PUT', '/api/config', { update: { channel: 'dev', auto: false, interval_days: 30 } });
  eq(r.body.restartRequired, false); eq(mock.state().update.channel, 'dev'); eq(mock.state().update.auto, false);
  for (const cmd of ['update_check', 'update_install']) {
    r = await call('POST', '/api/control', { cmd });
    eq([r.status, r.body.error.code], [501, 'not_supported']);
  }
  // config: validation names the field and stores nothing
  r = await call('PUT', '/api/config', { mqtt: { port: 70000 }, scan: { altitude_m: 900 } });
  eq(r.status, 422); eq(r.body.error.field, 'mqtt.port');
  eq(mock.storedConfig().scan.altitude_m, 1500, 'nothing stored on error');
  eq((await call('PUT', '/api/config', { channels: [{ freq_hz: 433900000, type: 'RS41' }] })).body.error.field, 'channels[0].freq_hz');
  eq((await call('PUT', '/api/config', { channels: [{ freq_hz: 403500000, type: 'RS99' }] })).body.error.field, 'channels[0].type');
  eq((await call('PUT', '/api/config', { station: { name: 'bad name' } })).body.error.field, 'station.name');
  eq((await call('PUT', '/api/config', { mqtt: { password: null } })).body.error.field, 'mqtt.password');
  eq((await call('PUT', '/api/config', { http: { token: 'short' } })).body.error.field, 'http.token');
  eq((await call('PUT', '/api/config', { wifi: { ap: { password: 'short' } } })).body.error.field, 'wifi.ap.password');
  r = await call('PUT', '/api/config', { nope: {}, mqtt: { password_set: false } });
  eq(r.status, 200); eq(r.body.restartRequired, false); eq(mock.storedConfig().mqtt.password, 'mock-mqtt-secret', 'unknown keys and *_set flags are ignored');

  // config: merge, secrets keep / set / clear
  r = await call('PUT', '/api/config', { scan: { altitude_m: 900 }, station: { lat: null, lon: null } });
  eq(r.status, 200); eq(r.body.ok, true); eq(r.body.restartRequired, false);
  eq(r.body.config.scan.altitude_m, 900); eq(r.body.config.station.lat, null); eq(r.body.config.station.name, 'mock-1');
  eq((await call('GET', '/api/state', undefined, {})).body.position, { source: 'none', lat: null, lon: null, alt: null, sats: null, hs: null, dir: null, hdop: null, age: null, gps: null });
  mock.setGps({ lat: 60.5, lon: 23.8 });
  eq([mock.state().position.source, mock.state().position.gps, mock.state().position.sats], ['gnss', 'fix', 9]);
  mock.setGps(null);
  eq(mock.state().position.source, 'none');
  eq((await call('PUT', '/api/config', { mqtt: { position_interval_s: 3601 } })).body.error.field, 'mqtt.position_interval_s');
  eq((await call('PUT', '/api/config', { mqtt: { position_interval_s: 0 }, station: { gps: true } })).body.restartRequired, false);
  r = await call('PUT', '/api/config', { mqtt: { host: 'b2.example' }, wifi: { networks: [{ ssid: 'bench' }, { ssid: 'field', password: 'field-pass-1' }] } });
  eq(r.body.restartRequired, true);
  ok(!/field-pass-1|-secret/.test(r.text), 'secrets not echoed in the write response');
  let stored = mock.storedConfig();
  eq(stored.mqtt.password, 'mock-mqtt-secret'); eq(stored.wifi.networks[0].password, 'mock-wifi-secret'); eq(stored.wifi.networks[1].password, 'field-pass-1');
  r = await call('PUT', '/api/config', { mqtt: { password: '' } });
  eq(r.body.config.mqtt.password_set, false); eq(r.body.restartRequired, true);
  // finding: list or sweep; the import belongs to the list and leaves out what the list covers
  eq((await call('PUT', '/api/config', { scan: { mode: 'both' } })).body.error.field, 'scan.mode');
  eq((await call('GET', '/api/state')).body.found, []);
  await call('PUT', '/api/config', { scan: { import: { enabled: true } } });
  let st = (await call('GET', '/api/state')).body;
  eq(st.found, [{ freq: 405.1, type: 'M20', ser: '911-2-01234' }, { freq: 401.5, type: 'RS41', ser: 'W4350987' }]);
  eq([st.receiver.finding.mode, st.receiver.finding.import, st.receiver.finding.found, st.receiver.follow], ['list', true, 2, 'descending']);
  await call('PUT', '/api/config', { scan: { mode: 'sweep', follow: 'first' } });
  st = (await call('GET', '/api/state')).body;
  eq([st.found.length, st.receiver.finding.mode, st.receiver.finding.import, st.receiver.follow], [0, 'sweep', false, 'first']);
  await call('PUT', '/api/config', { scan: { mode: 'list', follow: 'descending', import: { enabled: false } } });

  // outputs and prediction
  eq((await call('PUT', '/api/config', { outputs: { chasemapper: { enabled: true } } })).body.error.field, 'outputs.chasemapper.host');
  r = await call('PUT', '/api/config', { outputs: { rdz_app: true } });
  eq([r.body.restartRequired, mock.state().feeds.app], [true, 'waiting']);
  await call('PUT', '/api/config', { outputs: { rdz_app: false } });
  for (const url of ['', 'wind.example', 'http://', 'http://a/?x=1', 'http://a@b/']) {
    eq((await call('PUT', '/api/config', { prediction: { type: 'tawhiri', url } })).body.error.field, 'prediction.url', url);
  }
  eq((await call('PUT', '/api/config', { prediction: { type: 'sondehub' } })).body.error.field, 'prediction.type');
  r = await call('PUT', '/api/config', { prediction: { type: 'tawhiri', url: 'http://192.0.2.10:8000/api/v1/' } });
  eq(r.body.restartRequired, false);
  eq(mock.state().prediction, { type: 'tawhiri', ser: null, error: null, age: null });
  eq((await call('PUT', '/api/config', { mqtt: { prefix: 'x/{name}/' } })).body.error.field, 'mqtt.prefix');
  eq((await call('PUT', '/api/config', { station: { battery_mah: 50001 } })).body.error.field, 'station.battery_mah');
  eq((await call('PUT', '/api/config', { station: { battery_mah: 3000 }, mqtt: { prefix: 'sond/mock-1/' } })).body.restartRequired, false, 'the capacity is used at once');
  eq(mock.state().battery, null);
  mock.setBattery({ percent: 78, volts: 3.95 });
  eq(mock.state().battery, { present: true, external: false, charging: false, percent: 78, volts: 3.95, ma: null, minutesLeft: null });
  mock.setBattery(null);
  mock.setPrediction({ error: 'HTTP 404' });
  eq(mock.state().prediction.error, 'HTTP 404');
  mock.setPrediction(null);
  await call('PUT', '/api/config', { prediction: { type: 'sonde', url: '' } });
  eq((await call('PUT', '/api/config', { scan: { rs92_orbits: true } })).body.restartRequired, false);

  // live changes: channel list, scan, spectrum, station position, report interval, token
  r = await call('PUT', '/api/config', { channels: mock.storedConfig().channels.concat([{ freq_hz: 404300000, type: 'M20' }]), mqtt: { report_interval_s: 30 }, spectrum: { channel_khz: 25 } });
  eq(r.body.restartRequired, false); eq(r.body.config.channels[3], { freq_hz: 404300000, type: 'M20', active: true, name: '' });
  eq((await call('PUT', '/api/config', { radio: { bandwidth: { dfm: { rx_hz: 12500 } } } })).body.restartRequired, true);
  eq((await call('PUT', '/api/config', { station: { name: 'mock-2' } })).body.restartRequired, true);
  eq((await call('PUT', '/api/config', { station: { name: 'mock-2' } })).body.restartRequired, false, 'no change, no restart');

  // control
  eq((await call('POST', '/api/control', { cmd: 'format' })).body.error.field, 'cmd');
  eq((await call('POST', '/api/control', { cmd: 'receive', channel: 9 })).status, 422);
  eq((await call('POST', '/api/control', { cmd: 'receive', freq: 403.5 })).body.error.field, 'type');
  eq((await call('POST', '/api/control', { cmd: 'scan', x: 1 })).body.error.field, 'x');
  eq((await call('POST', '/api/control', { cmd: 'receive', channel: 2 })).body, { ok: true });
  r = await call('GET', '/api/state', undefined, {});
  eq([r.body.receiver.mode, r.body.receiver.lock, r.body.receiver.channel, r.body.receiver.freq], ['receive', 'manual', 2, 403.5]);
  eq((await call('POST', '/api/control', { cmd: 'receive', freq: 404.2, type: 'M10M20' })).status, 200);
  eq((await call('GET', '/api/state', undefined, {})).body.receiver.channel, null);
  // a lock by hand ends by itself
  eq(mock.state().receiver.lockLeft, 900);
  for (let i = 0; i < 899; i++) mock.step();
  eq([mock.state().receiver.lock, mock.state().receiver.lockLeft], ['manual', 1]);
  mock.step(); mock.step();
  eq([mock.state().receiver.lock === 'manual', mock.state().receiver.lockLeft], [false, null]);
  eq((await call('POST', '/api/control', { cmd: 'spectrum' })).status, 200);
  mock.step();
  r = await call('GET', '/api/spectrum', undefined, {});
  eq(r.status, 200); ok(r.body.rssi.length === 60 && r.body.rssi.at(-1) === null && r.body.rssi[0] < 0 && r.body.step === 0.05);
  eq(mock.commands.length, 3);

  // descent lock and release
  await call('POST', '/api/control', { cmd: 'scan' });
  await call('PUT', '/api/config', { scan: { altitude_m: 1500 } });
  let locked = false;
  for (let i = 0; i < 60 && !locked; i++) { mock.step(); locked = mock.state().receiver.lock === 'auto'; }
  ok(locked, 'descending sonde below the threshold locks');
  eq(mock.state().receiver.lockSer, 'X0123456');
  let released = false;
  for (let i = 0; i < 400 && !released; i++) { mock.step(); released = mock.state().receiver.lock === 'none'; }
  ok(released, 'lock is released after the signal is lost');

  await call('PUT', '/api/config', { station: { lat: 10, lon: 20 } });
  mock.setAppPosition({ lat: 10.5, lon: 20.25, hs: 1.5 });
  eq(mock.state().position.source, 'app');
  eq(mock.state().position.alt, null);
  mock.setGps({ lat: 11, lon: 21 });
  eq(mock.state().position.source, 'gnss');
  mock.setGps(null);
  for (let i = 0; i < 59; i++) mock.step();
  eq(mock.state().position.age, 59);
  mock.step();
  eq(mock.state().position.source, 'fixed');

  // firmware is never accepted without a configured token
  const bin = { 'Content-Type': 'application/octet-stream' };
  const upload = async (body, headers) => {
    const res = await fetch(base + '/api/firmware', { method: 'POST', headers, body });
    return { status: res.status, body: await res.json() };
  };
  r = await upload(image('mock'), bin);
  eq([r.status, r.body.error.code], [403, 'token_not_set']);

  // token
  r = await call('PUT', '/api/config', { http: { token: 'bench-token-0001' } });
  eq(r.body.config.http, { token_set: true }); ok(!r.text.includes('bench-token-0001'));
  eq((await call('GET', '/api/state', undefined, {})).body.auth.tokenRequired, true);
  r = await call('POST', '/api/control', { cmd: 'scan' });
  eq(r.status, 401); eq(r.headers.get('www-authenticate'), 'Bearer');
  eq((await call('POST', '/api/control', { cmd: 'update_install' })).status, 401);
  eq((await call('GET', '/api/config', undefined, {})).status, 401);
  eq((await call('POST', '/api/control', { cmd: 'scan' }, { ...json, Authorization: 'Bearer wrong-token-0000' })).status, 401);
  eq((await call('POST', '/api/control', { cmd: 'scan' }, { ...json, Authorization: 'Bearer bench-token-0001' })).status, 200);

  for (const path of ['/api/files?path=/', '/api/files/mypos.csv']) {
    eq((await call('GET', path, undefined, {})).status, 401);
    eq((await call('GET', path, undefined, { Origin: 'http://elsewhere.test' })).status, 403);
    const protectedRead = await fetch(base + path, { headers: { Authorization: 'Bearer bench-token-0001' } });
    eq(protectedRead.status, 200);
    await protectedRead.arrayBuffer();
  }

  // firmware: token, type, size, content; then a new boot on trial
  const auth = { ...bin, Authorization: 'Bearer bench-token-0001' };
  eq((await upload(image('mock'), bin)).status, 401);
  eq((await upload(image('mock'), { ...auth, 'Content-Type': 'application/x-www-form-urlencoded' })).status, 415);
  eq((await upload(image('mock'), { ...auth, Origin: 'http://evil.example' })).status, 403);
  eq((await upload(Buffer.alloc(0x180001), auth)).status, 413);
  eq((await upload(Buffer.alloc(5000), auth)).body.error.code, 'invalid');
  ok((await upload(image('esp32-sx127x-26'), auth)).body.error.message.includes('another receiver type'));
  const before = mock.state().device;
  eq([before.build, before.trial], ['0badc0de', false], 'refused files change nothing');
  eq((await upload(image('mock'), auth)).body, { ok: true, version: '0.2.1-test', build: 'ab12cd34' });
  const after = mock.state().device;
  eq([after.version, after.build, after.trial], ['0.2.1-test', 'ab12cd34', true]);
  ok(after.bootId !== before.bootId);
  for (let i = 0; i < 60; i++) mock.step();
  eq(mock.state().device.trial, false);

  // web pages: same rules, no restart; refused during a trial and when anything is wrong
  const sendPages = async (body, headers = auth) => {
    const res = await fetch(base + '/api/pages', { method: 'POST', headers, body });
    return { status: res.status, body: await res.json() };
  };
  const bad = webPages(); bad[100] ^= 1;
  eq((await sendPages(webPages(), bin)).status, 401);
  eq((await sendPages(Buffer.alloc(0xF0041))).status, 413);
  ok((await sendPages(image('mock'))).body.error.message.includes('webui.bin'));
  ok((await sendPages(bad)).body.error.message.includes('damaged'));
  r = await sendPages(webPages());
  ok(r.body.ok && /^[0-9a-f]{8}$/.test(r.body.build)); eq(mock.state().device.bootId, after.bootId);
  await upload(image('mock'), auth);
  eq([(await sendPages(webPages())).status, mock.state().device.trial], [503, true]);
  for (let i = 0; i < 60; i++) mock.step();

  // satellite details: in the state only for the sonde heard last
  { const all = mock.state().sondes; eq(all.map((s) => 'gnss' in s), all.map((_, i) => i === 0)); }

  // events: first event is the state, then sonde frames; unknown path is JSON 404
  eq((await call('GET', '/api/nope', undefined, {})).body.error.code, 'not_found');
  mock.setSonde({ alt: 1640, lat: 60.52, lon: 23.8 });   // next flight is in the air
  const events = await new Promise((resolve, reject) => {
    const req = http.get(base + '/api/events', (res) => {
      assert.equal(res.headers['content-type'], 'text/event-stream');
      let buf = '';
      res.setEncoding('utf8');
      res.on('data', (c) => {
        buf += c;
        const names = [...buf.matchAll(/^event: (\w+)$/gm)].map((m) => m[1]);
        if (names.length === 1 && !res.stepped) { res.stepped = true; for (let i = 0; i < 3; i++) mock.step(); }
        if (names.includes('sonde')) { req.destroy(); resolve({ names, buf }); }
      });
    });
    req.on('error', reject);
    setTimeout(() => reject(new Error('no events')), 3000).unref();
  });
  eq(events.names[0], 'state'); ok(events.names.includes('sonde'));
  ok(/^id: \d+$/m.test(events.buf) && !/secret|bench-token/.test(events.buf), 'events have ids and no secrets');

  console.log(`CUFSonde mock API contract: ${n} assertions passed`);
} finally {
  mock.stop();
  server.closeAllConnections();
  server.close();
}
