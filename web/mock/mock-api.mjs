// SPDX-License-Identifier: GPL-3.0-or-later
// Development mock of the CUFSonde HTTP API (docs/API.md) with synthetic data.
// Used by `npm run dev` (Vite middleware), by mock/serve.mjs and by test/cuf_webui_test.mjs.
// It applies the same request checks as firmware/components/http so the UI is exercised
// against the real rules: JSON content type, same-origin, optional token, body limits.
import { createHash } from 'node:crypto';

const TYPES = ['RS41', 'RS92', 'DFM', 'M10', 'M20', 'M10M20', 'MP3H'];
const MAX_CONFIG = 8192;
const MAX_STORED_CONFIG = 5376;
const MAX_CONTROL = 512;
const MAX_FIRMWARE = 0x180000;
const MAX_PAGES = 0xF0000 + 64;
const LOCAL_SUFFIXES = ['.local', '.lan', '.home', '.home.arpa', '.internal', '.localdomain', '.fritz.box'];

const FAMILIES = ['rs41', 'rs92', 'dfm', 'm10m20', 'mp3h'];
const MAX_CHANNELS = 24;
const MAX_NETWORKS = 9;
const BOARD_TYPES = ['auto', 'tbeam', 'tbeam_07', 'lora32_v21', 'm5_core', 'm5_core2', 'cyd', 'custom'];
const BOARD_PINS = ['radio_sck', 'radio_miso', 'radio_mosi', 'radio_cs', 'radio_reset',
  'oled_sda', 'oled_scl', 'oled_reset', 'button', 'gps_rx'];
const REQUIRED_PINS = BOARD_PINS.slice(0, 4);
const INPUT_PINS = ['radio_miso', 'button', 'gps_rx'];

/* What SondeHub "lists" while the import is on; the second one is on the stored list already. */
const NEARBY = [
  { freq: 405.1, type: 'M20', ser: '911-2-01234' },
  { freq: 403.5, type: 'RS41', ser: 'X0123456' },
  { freq: 401.5, type: 'RS41', ser: 'W4350987' },
];

/**
 * The settings document of the firmware (firmware/components/config, `cuf::config::to_json`):
 * the one schema of GET/PUT /api/config, of the stored settings and of this mock.
 */
function defaultConfig() {
  return {
    version: 1,
    board: { type: 'auto', pins: Object.fromEntries(BOARD_PINS.map(key => [key, -1])) },
    station: { name: 'mock-1', lat: 60.49, lon: 23.8, alt: 112, gps: true, battery_mah: 0 },
    wifi: {
      ap: { ssid: 'CUFSonde', password: 'mock-ap-secret' },
      networks: [{ ssid: 'bench', password: 'mock-wifi-secret' }],
    },
    mqtt: {
      enabled: true, host: 'broker.example', port: 1883, user: 'rx',
      password: 'mock-mqtt-secret', prefix: 'sond/mock-1/', report_interval_s: 60, position_interval_s: 0,
    },
    outputs: {
      rdz_app: false, chasemapper: { enabled: false, host: '', port: 55672 }, sd_card: false,
      aprs: { enabled: false, host: 'radiosondy.info', port: 14580, callsign: '', passcode: '' },
    },
    prediction: { type: 'sonde', url: '' },
    scan: {
      mode: 'list', follow: 'descending', altitude_m: 1500, manual_lock_min: 15, rs92_orbits: true,
      import: { enabled: false, distance_km: 150, max_age_h: 2, interval_min: 15 },
      sweep: { start_khz: 400000, end_khz: 406000, step_khz: 100, types: ['RS41'] },
    },
    radio: {
      freq_offset_hz: 0,
      bandwidth: {
        rs41: { rx_hz: 6300, afc_hz: 12500 }, rs92: { rx_hz: 12500, afc_hz: 12500 },
        dfm: { rx_hz: 10400, afc_hz: 20800 }, m10m20: { rx_hz: 12500, afc_hz: 20800 },
        mp3h: { rx_hz: 12500, afc_hz: 12500 },
      },
    },
    channels: [
      { freq_hz: 402700000, type: 'DFM', active: true, name: '' },
      { freq_hz: 403500000, type: 'RS41', active: true, name: 'Jokioinen' },
      { freq_hz: 405100000, type: 'M10M20', active: false, name: '' },
    ],
    display: { saver_mode: 0, saver_s: 0, contrast: -1, tft_orient: 1 },
    spectrum: { start_mhz: 400, channel_khz: 10, noise_floor_dbm: -125, marker: true },
    history: { mode: 0 },
    http: { token: '' },
    update: { channel: 'prod', auto: true, interval_days: 7 },
  };
}

/** As `to_json(settings, Secrets::Redact)`: *_set flags instead of secrets. */
function redact(cfg) {
  const out = structuredClone(cfg);
  const hide = (o) => { o.password_set = !!o.password; delete o.password; };
  hide(out.wifi.ap);
  out.wifi.networks.forEach(hide);
  hide(out.mqtt);
  out.outputs.aprs.passcode_set = !!out.outputs.aprs.passcode;
  delete out.outputs.aprs.passcode;
  out.http = { token_set: !!cfg.http.token };
  return out;
}

class Invalid extends Error {
  constructor(message, field) { super(message); this.field = field; }
}

const isObj = (v) => v !== null && typeof v === 'object' && !Array.isArray(v);
const num = (v) => typeof v === 'number' && Number.isFinite(v);
const bytes = (s) => Buffer.byteLength(s, 'utf8');
const printable = (s) => !/[\u0000-\u001f\u007f]/.test(s);

/** Reads typed members of one object of the patch; an absent key keeps the stored value. */
function reader(obj, path) {
  if (obj !== undefined && !isObj(obj)) throw new Invalid('object expected', path);
  const at = (key) => (path ? `${path}.${key}` : key);
  return {
    present: obj !== undefined,
    has: (key) => obj !== undefined && key in obj,
    member: (key) => (obj === undefined ? undefined : obj[key]),
    text(key, target) {
      if (!this.has(key)) return;
      if (typeof obj[key] !== 'string') throw new Invalid('string expected', at(key));
      target[key] = obj[key];
    },
    bool(key, target) {
      if (!this.has(key)) return;
      if (typeof obj[key] !== 'boolean') throw new Invalid('true or false expected', at(key));
      target[key] = obj[key];
    },
    int(key, target, lo = -1e9, hi = 1e9) {
      if (!this.has(key)) return;
      if (!Number.isInteger(obj[key])) throw new Invalid('whole number expected', at(key));
      if (obj[key] < lo || obj[key] > hi) throw new Invalid('out of range', at(key));
      target[key] = obj[key];
    },
    real(key, target) {
      if (!this.has(key)) return;
      if (obj[key] !== null && !num(obj[key])) throw new Invalid('number or null expected', at(key));
      target[key] = obj[key];
    },
  };
}

function checkNetwork(path, net) {
  if (!net.ssid || bytes(net.ssid) > 32) throw new Invalid('1 to 32 bytes', `${path}.ssid`);
  if (!printable(net.ssid)) throw new Invalid('control or non-UTF-8 bytes', `${path}.ssid`);
  if (net.password && (bytes(net.password) < 8 || bytes(net.password) > 63)) throw new Invalid('empty or 8 to 63 bytes', `${path}.password`);
}

/** `cuf::config::validate`: throws Invalid naming the first bad field. */
function validate(s) {
  const seen = new Set();
  for (const key of BOARD_PINS) {
    const pin = s.board.pins[key], field = `board.pins.${key}`;
    if (pin === -1) {
      if (s.board.type === 'custom' && REQUIRED_PINS.includes(key)) throw new Invalid('needed for a custom board', field);
      continue;
    }
    if (pin >= 6 && pin <= 11) throw new Invalid('use -1 or a GPIO from 0 to 39 other than 6 to 11', field);
    if (pin >= 34 && !INPUT_PINS.includes(key)) throw new Invalid('GPIO 34 to 39 are input only', field);
    if (s.board.type === 'custom' && seen.has(pin)) throw new Invalid('GPIO already used', field);
    seen.add(pin);
  }
  const range = (v, lo, hi) => num(v) && v >= lo && v <= hi;
  const name = s.station.name;
  if (!name || name.length > 14) throw new Invalid('1 to 14 characters', 'station.name');
  if (!/^[A-Za-z0-9-]+$/.test(name)) throw new Invalid("letters, digits and '-' only", 'station.name');
  if (name.startsWith('-') || name.endsWith('-')) throw new Invalid("must not start or end with '-'", 'station.name');
  if ((s.station.lat === null) !== (s.station.lon === null)) throw new Invalid('lat and lon go together', 'station');
  if (s.station.lat !== null && !range(s.station.lat, -90, 90)) throw new Invalid('-90 to 90', 'station.lat');
  if (s.station.lon !== null && !range(s.station.lon, -180, 180)) throw new Invalid('-180 to 180', 'station.lon');
  if (s.station.alt !== null && !range(s.station.alt, -500, 9000)) throw new Invalid('-500 to 9000 m', 'station.alt');

  if (!range(s.station.battery_mah, 0, 50000)) throw new Invalid('0 to 50000', 'station.battery_mah');

  checkNetwork('wifi.ap', s.wifi.ap);
  if (s.wifi.networks.length > MAX_NETWORKS) throw new Invalid('at most 9 networks', 'wifi.networks');
  s.wifi.networks.forEach((net, i) => {
    checkNetwork(`wifi.networks[${i}]`, net);
    if (s.wifi.networks.findIndex((o) => o.ssid === net.ssid) !== i) throw new Invalid('listed twice', `wifi.networks[${i}].ssid`);
  });

  const m = s.mqtt;
  if (m.host.length > 63) throw new Invalid('at most 63 characters', 'mqtt.host');
  if (!/^[A-Za-z0-9.-]*$/.test(m.host)) throw new Invalid('host name or IPv4 address', 'mqtt.host');
  if (m.port < 1) throw new Invalid('1 to 65535', 'mqtt.port');
  for (const k of ['user', 'password', 'prefix']) {
    if (bytes(m[k]) > 63 || !printable(m[k])) throw new Invalid('at most 63 printable bytes', `mqtt.${k}`);
  }
  if (m.prefix && (!m.prefix.endsWith('/') || /[+#]/.test(m.prefix))) throw new Invalid("must end with '/' and have no '+' or '#'", 'mqtt.prefix');
  if (/[{}]/.test(m.prefix.replaceAll('{station}', 'x'))) throw new Invalid('only {station} may stand in braces', 'mqtt.prefix');
  if (m.enabled && (!m.host || !m.prefix)) throw new Invalid('enabled needs host and prefix', 'mqtt');
  if (m.report_interval_s < 1 || m.report_interval_s > 86400) throw new Invalid('1 to 86400', 'mqtt.report_interval_s');
  if (m.position_interval_s > 3600) throw new Invalid('0 to 3600', 'mqtt.position_interval_s');

  const cm = s.outputs.chasemapper;
  if (cm.host.length > 63) throw new Invalid('at most 63 characters', 'outputs.chasemapper.host');
  if (!/^[A-Za-z0-9.-]*$/.test(cm.host)) throw new Invalid('host name or IPv4 address', 'outputs.chasemapper.host');
  if (cm.port < 1) throw new Invalid('1 to 65535', 'outputs.chasemapper.port');
  if (cm.enabled && !cm.host) throw new Invalid('needed when sending is on', 'outputs.chasemapper.host');

  const aprs = s.outputs.aprs;
  if (aprs.host.length > 63) throw new Invalid('at most 63 characters', 'outputs.aprs.host');
  if (!/^[A-Za-z0-9.-]*$/.test(aprs.host)) throw new Invalid('host name or IPv4 address', 'outputs.aprs.host');
  if (aprs.port < 1) throw new Invalid('1 to 65535', 'outputs.aprs.port');
  if (aprs.callsign && (aprs.callsign.length < 3 || aprs.callsign.length > 9 || !/^[A-Z0-9]+(?:-(?:[0-9]|0[0-9]|1[0-5]))?$/.test(aprs.callsign))) {
    throw new Invalid('3 to 9 characters with an optional SSID from 0 to 15', 'outputs.aprs.callsign');
  }
  if (!/^\d{0,5}$/.test(aprs.passcode)) throw new Invalid('empty or 1 to 5 digits', 'outputs.aprs.passcode');
  if (aprs.enabled) {
    for (const key of ['host', 'callsign', 'passcode']) {
      if (!aprs[key]) throw new Invalid('needed when sending is on', `outputs.aprs.${key}`);
    }
  }
  const { type, url } = s.prediction;
  if (url.length > 127) throw new Invalid('at most 127 characters', 'prediction.url');
  if (!url && type === 'tawhiri') throw new Invalid('needed for a Tawhiri server', 'prediction.url');
  if (url && !/^https?:\/\/[^/:]/.test(url)) throw new Invalid('must be http://host/path or https://host/path', 'prediction.url');
  if (!/^[A-Za-z0-9./:~%_-]*$/.test(url)) throw new Invalid("an address without '?', '@' or spaces", 'prediction.url');

  if (s.scan.altitude_m < 0 || s.scan.altitude_m > 40000) throw new Invalid('0 to 40000', 'scan.altitude_m');
  if (s.scan.manual_lock_min < 0 || s.scan.manual_lock_min > 1440) throw new Invalid('0 to 1440', 'scan.manual_lock_min');
  const imp = s.scan.import, sw = s.scan.sweep;
  if (!range(imp.distance_km, 1, 700)) throw new Invalid('1 to 700', 'scan.import.distance_km');
  if (!range(imp.max_age_h, 1, 48)) throw new Invalid('1 to 48', 'scan.import.max_age_h');
  if (!range(imp.interval_min, 5, 1440)) throw new Invalid('5 to 1440', 'scan.import.interval_min');
  if (!range(sw.start_khz, 400000, 406000)) throw new Invalid('400000 to 406000', 'scan.sweep.start_khz');
  if (!range(sw.end_khz, 400000, 406000)) throw new Invalid('400000 to 406000', 'scan.sweep.end_khz');
  if (sw.end_khz <= sw.start_khz) throw new Invalid('must be above start_khz', 'scan.sweep.end_khz');
  if (!range(sw.step_khz, 10, 1000)) throw new Invalid('10 to 1000', 'scan.sweep.step_khz');
  if (Math.floor((sw.end_khz - sw.start_khz) / sw.step_khz) + 1 > 1000) throw new Invalid('at most 1000 steps', 'scan.sweep.step_khz');
  if (sw.types.length < 1 || sw.types.length > 4) throw new Invalid('1 to 4 sonde types', 'scan.sweep.types');
  if (new Set(sw.types).size !== sw.types.length) throw new Invalid('each type once', 'scan.sweep.types');
  if (Math.abs(s.radio.freq_offset_hz) > 100000) throw new Invalid('-100000 to 100000', 'radio.freq_offset_hz');
  for (const f of FAMILIES) {
    const bw = s.radio.bandwidth[f];
    if (!range(bw.rx_hz, 2600, 250000) || !range(bw.afc_hz, 2600, 250000)) throw new Invalid('2600 to 250000 Hz', `radio.bandwidth.${f}`);
  }
  if (s.channels.length > MAX_CHANNELS) throw new Invalid('at most 24 channels', 'channels');
  s.channels.forEach((ch, i) => {
    if (ch.freq_hz < 395000000 || ch.freq_hz > 410000000) throw new Invalid('395 to 410 MHz', `channels[${i}].freq_hz`);
    if (bytes(ch.name) > 16 || !printable(ch.name)) throw new Invalid('at most 16 printable bytes', `channels[${i}].name`);
  });

  if (!range(s.display.saver_mode, 0, 2)) throw new Invalid('0 to 2', 'display.saver_mode');
  if (!range(s.display.saver_s, 0, 3600)) throw new Invalid('0 to 3600', 'display.saver_s');
  if (!range(s.display.contrast, -1, 255)) throw new Invalid('-1 to 255', 'display.contrast');
  if (!range(s.display.tft_orient, 0, 3)) throw new Invalid('0 to 3', 'display.tft_orient');
  if (!range(s.spectrum.start_mhz, 395, 410)) throw new Invalid('395 to 410', 'spectrum.start_mhz');
  if (!range(s.spectrum.channel_khz, 1, 100)) throw new Invalid('1 to 100', 'spectrum.channel_khz');
  if (!range(s.spectrum.noise_floor_dbm, -150, 0)) throw new Invalid('-150 to 0', 'spectrum.noise_floor_dbm');
  if (!range(s.history.mode, 0, 2)) throw new Invalid('0 to 2', 'history.mode');
  const token = s.http.token;
  if (token && (token.length < 12 || token.length > 64)) throw new Invalid('empty or 12 to 64 characters', 'http.token');
  if (!/^[\x21-\x7e]*$/.test(token)) throw new Invalid('printable ASCII without spaces', 'http.token');
}

/**
 * `cuf::config::from_json(patch, &stored)` followed by the application's live/restart split
 * (firmware/main/config_apply.cpp). Returns the new stored config; throws Invalid.
 * Unknown keys are ignored; `networks` and `channels` are replaced as a whole.
 */
function applyPatch(stored, patch) {
  const cfg = structuredClone(stored);
  const root = reader(patch, '');
  if (root.has('version') && (!Number.isInteger(patch.version) || patch.version !== 1)) throw new Invalid('written by a newer firmware', 'version');

  const board = reader(root.member('board'), 'board');
  const pins = reader(board.member('pins'), 'board.pins');
  if (board.has('type') && !BOARD_TYPES.includes(patch.board.type)) throw new Invalid(BOARD_TYPES.join(' or '), 'board.type');
  board.text('type', cfg.board);
  for (const key of BOARD_PINS) pins.int(key, cfg.board.pins, -1, 39);

  const station = reader(root.member('station'), 'station');
  station.text('name', cfg.station);
  for (const k of ['lat', 'lon', 'alt']) station.real(k, cfg.station);
  station.bool('gps', cfg.station);
  station.int('battery_mah', cfg.station, -1e9, 1e9);

  const wifi = reader(root.member('wifi'), 'wifi');
  const ap = reader(wifi.member('ap'), 'wifi.ap');
  ap.text('ssid', cfg.wifi.ap);
  ap.text('password', cfg.wifi.ap);
  if (wifi.has('networks')) {
    if (!Array.isArray(patch.wifi.networks)) throw new Invalid('array expected', 'wifi.networks');
    cfg.wifi.networks = patch.wifi.networks.map((n, i) => {
      const item = reader(n, `wifi.networks[${i}]`);
      const net = { ssid: '', password: '' };
      item.text('ssid', net);
      const old = stored.wifi.networks.find((o) => o.ssid === net.ssid);
      if (item.has('password')) item.text('password', net);
      else if (old) net.password = old.password;
      return net;
    });
  }

  const mqtt = reader(root.member('mqtt'), 'mqtt');
  mqtt.bool('enabled', cfg.mqtt);
  mqtt.text('host', cfg.mqtt);
  mqtt.int('port', cfg.mqtt, 0, 65535);
  mqtt.text('user', cfg.mqtt);
  mqtt.text('password', cfg.mqtt);
  mqtt.text('prefix', cfg.mqtt);
  mqtt.int('report_interval_s', cfg.mqtt, 0, 1e9);
  mqtt.int('position_interval_s', cfg.mqtt, 0, 1e9);

  const outputs = reader(root.member('outputs'), 'outputs');
  outputs.bool('rdz_app', cfg.outputs);
  outputs.bool('sd_card', cfg.outputs);
  const chase = reader(outputs.member('chasemapper'), 'outputs.chasemapper');
  chase.bool('enabled', cfg.outputs.chasemapper);
  chase.text('host', cfg.outputs.chasemapper);
  chase.int('port', cfg.outputs.chasemapper, 0, 65535);
  const aprs = reader(outputs.member('aprs'), 'outputs.aprs');
  aprs.bool('enabled', cfg.outputs.aprs);
  for (const key of ['host', 'callsign', 'passcode']) aprs.text(key, cfg.outputs.aprs);
  aprs.int('port', cfg.outputs.aprs, 0, 65535);
  cfg.outputs.aprs.callsign = cfg.outputs.aprs.callsign.replace(/[a-z]/g, c => c.toUpperCase());

  const update = reader(root.member('update'), 'update');
  if (update.has('channel') && !['prod', 'dev'].includes(patch.update.channel)) throw new Invalid('prod or dev', 'update.channel');
  update.text('channel', cfg.update);
  update.bool('auto', cfg.update);
  update.int('interval_days', cfg.update, 1, 30);
  const guess = reader(root.member('prediction'), 'prediction');
  if (guess.has('type') && !['off', 'sonde', 'open_meteo', 'tawhiri'].includes(patch.prediction.type)) throw new Invalid('off, sonde, open_meteo or tawhiri', 'prediction.type');
  guess.text('type', cfg.prediction);
  guess.text('url', cfg.prediction);

  const scan = reader(root.member('scan'), 'scan');
  scan.bool('rs92_orbits', cfg.scan);
  scan.int('altitude_m', cfg.scan);
  scan.int('manual_lock_min', cfg.scan);
  for (const [k, names] of [['mode', ['list', 'sweep']], ['follow', ['first', 'descending']]]) {
    if (!scan.has(k)) continue;
    if (!names.includes(patch.scan[k])) throw new Invalid(names.join(' or '), `scan.${k}`);
    cfg.scan[k] = patch.scan[k];
  }
  const imp = reader(scan.member('import'), 'scan.import');
  imp.bool('enabled', cfg.scan.import);
  for (const k of ['distance_km', 'max_age_h', 'interval_min']) imp.int(k, cfg.scan.import);
  const sweep = reader(scan.member('sweep'), 'scan.sweep');
  for (const k of ['start_khz', 'end_khz']) sweep.int(k, cfg.scan.sweep);
  sweep.int('step_khz', cfg.scan.sweep, 1, 1e9);
  if (sweep.has('types')) {
    const types = patch.scan.sweep.types;
    if (!Array.isArray(types)) throw new Invalid('array expected', 'scan.sweep.types');
    if (!types.every((t) => TYPES.includes(t))) throw new Invalid('unknown sonde type', 'scan.sweep.types');
    cfg.scan.sweep.types = [...types];
  }

  const radio = reader(root.member('radio'), 'radio');
  radio.int('freq_offset_hz', cfg.radio);
  const bandwidth = reader(radio.member('bandwidth'), 'radio.bandwidth');
  for (const f of FAMILIES) {
    const bw = reader(bandwidth.member(f), `radio.bandwidth.${f}`);
    bw.int('rx_hz', cfg.radio.bandwidth[f], 0, 4e9);
    bw.int('afc_hz', cfg.radio.bandwidth[f], 0, 4e9);
  }

  if (root.has('channels')) {
    if (!Array.isArray(patch.channels)) throw new Invalid('array expected', 'channels');
    cfg.channels = patch.channels.map((c, i) => {
      const item = reader(c, `channels[${i}]`);
      const ch = { freq_hz: 0, type: 'RS41', active: true, name: '' };
      item.int('freq_hz', ch, 0, 4e9);
      item.text('type', ch);
      item.bool('active', ch);
      item.text('name', ch);
      if (!TYPES.includes(ch.type)) throw new Invalid('unknown sonde type', `channels[${i}].type`);
      return ch;
    });
  }

  const display = reader(root.member('display'), 'display');
  for (const k of ['saver_mode', 'saver_s', 'contrast', 'tft_orient']) display.int(k, cfg.display);
  const spectrum = reader(root.member('spectrum'), 'spectrum');
  for (const k of ['start_mhz', 'channel_khz', 'noise_floor_dbm']) spectrum.int(k, cfg.spectrum);
  spectrum.bool('marker', cfg.spectrum);
  reader(root.member('history'), 'history').int('mode', cfg.history);
  reader(root.member('http'), 'http').text('token', cfg.http);

  validate(cfg);
  // The firmware writes compact JSON with fixed decimals for the station position.
  const savedBoard = cfg.board.type === 'custom' ? cfg.board : { type: cfg.board.type };
  const positionBytes = ['lat', 'lon', 'alt'].reduce((extra, key) => {
    const v = cfg.station[key];
    return v === null ? extra : extra + v.toFixed(key === 'alt' ? 1 : 6).length - JSON.stringify(v).length;
  }, 0);
  if (bytes(JSON.stringify({ ...cfg, board: savedBoard })) + positionBytes > MAX_STORED_CONFIG) {
    throw new Invalid('too large to store; shorten the channel or network list', 'settings');
  }

  // Read once at boot: station name, board, Wi-Fi, MQTT (but its intervals), outputs, radio, display.
  const bootTime = (c) => JSON.stringify([c.station.name, c.station.gps, c.board, c.wifi, { ...c.mqtt, report_interval_s: 0, position_interval_s: 0 }, c.outputs, c.radio, c.display]);
  return { cfg, restart: bootTime(cfg) !== bootTime(stored) };
}

function parseControl(body) {
  for (const k of Object.keys(body)) {
    if (!['cmd', 'channel', 'freq', 'type'].includes(k)) throw new Invalid('unknown key', k);
  }
  const { cmd, channel, freq, type } = body;
  if (!['scan', 'receive', 'spectrum', 'reboot', 'update_check', 'update_install'].includes(cmd)) throw new Invalid(cmd === undefined ? 'cmd is required' : 'unknown cmd', 'cmd');
  if (cmd !== 'receive') {
    for (const k of ['channel', 'freq', 'type']) if (k in body) throw new Invalid(`${k} is only for receive`, k);
    return { cmd };
  }
  if ('channel' in body) {
    if ('freq' in body || 'type' in body) throw new Invalid('channel cannot be combined with freq/type', 'channel');
    if (!Number.isInteger(channel) || channel < 1 || channel > 50) throw new Invalid('channel must be an integer from 1 to 50', 'channel');
    return { cmd, channel };
  }
  if ('freq' in body || 'type' in body) {
    if (!('freq' in body)) throw new Invalid('freq is required with type', 'freq');
    if (!('type' in body)) throw new Invalid('type is required with freq', 'type');
    if (!num(freq) || freq < 400 || freq > 406) throw new Invalid('freq must be 400.000 to 406.000 MHz', 'freq');
    if (!TYPES.includes(type)) throw new Invalid('unknown sonde type', 'type');
    return { cmd, freq, type };
  }
  return { cmd };
}

function hostIsLocal(host) {
  const name = String(host || '').replace(/:\d+$/, '').toLowerCase();
  if (!name) return false;
  if (name.startsWith('[')) return true;
  if (/^\d{1,3}(\.\d{1,3}){3}$/.test(name)) return true;
  if (!/^[a-z0-9.-]+$/.test(name)) return false;
  if (!name.includes('.')) return true;
  return LOCAL_SUFFIXES.some((s) => name.endsWith(s));
}

function originMatches(origin, host) {
  if (!origin) return true;
  const m = /^(https?):\/\/([^/]+)$/i.exec(origin);
  if (!m) return false;
  const withPort = (h, def) => (/:\d+$/.test(h) ? h : `${h}:${def}`).toLowerCase();
  return withPort(m[2], m[1].toLowerCase() === 'https' ? 443 : 80) === withPort(String(host || ''), 80);
}

/* What sonde A met on its way: height, towards east, towards north. */
const WINDS = [[250, 1.5, 1.8], [750, 2.6, 2.5], [1250, 3.7, 3.7], [1750, 5, 4.6], [2250, 6.4, 5.2]];

/**
 * @param {{tickMs?: number, autoStart?: boolean}} [opts] tickMs is the wall-clock length of
 *   one simulated second (tests run the world faster than real time).
 */
const SD_TEXT = 'time,lat,lon\n';
const SD_FOLDERS = new Map([
  ['/', [{ name: '2401', size: 0, folder: true, time: null },
         { name: 'mypos.csv', size: SD_TEXT.length, folder: false, time: null }]],
  ['/2401', [{ name: 'X0123456.csv', size: SD_TEXT.length, folder: false, time: null }]],
]);
const SD_FILES = new Set(['/mypos.csv', '/2401/X0123456.csv']);
const KML_MEDIA = 'application/vnd.google-earth.kml+xml';
const KML_HEAD = '<?xml version="1.0" encoding="UTF-8"?><kml xmlns="http://www.opengis.net/kml/2.2">';
const xml = (value) => String(value).replace(/[&<>"']/g, (c) =>
  ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&apos;' })[c]);

function sdPath(encoded, query) {
  try {
    if (!query && /%2f/i.test(encoded)) return null;
    const value = decodeURIComponent(query ? encoded.replaceAll('+', ' ') : encoded);
    if (!value.startsWith('/') || value.includes('..') || Buffer.byteLength(value) > 512 || /[\\:"*<>?|\x00-\x1f\x7f]/.test(value)) return null;
    if (value !== '/' && value.slice(1).split('/').some((part) => !part || /^[. ]|[. ]$/.test(part))) return null;
    return value;
  } catch {
    return null;
  }
}

export function createMock(opts = {}) {
  const tickMs = opts.tickMs ?? 1000;
  let bootId = Math.floor(Math.random() * 0xffffffff).toString(16).padStart(8, '0');
  let config = defaultConfig();
  let seq = 0;
  let uptime = 0;
  let receiver = { mode: 'scan', channel: 1, freq: 402.7, type: 'DFM', lock: 'none', lockSer: null };
  let spectrum = null;
  let silent = 0;
  let timer = null;
  const streams = new Set();
  const commands = [];
  const configWrites = [];

  // Sonde A: RS41 coming down north of the receiver, drifting north-east.
  const a = {
    ser: 'X0123456', id: 'X0123456', type: 'RS41-SGP', ch: 2, freq: 403.5, age: 0, time: 1798372800,
    frame: 5400, vframe: 5400, res: 0, rssi: -75.0, afc: 1200, lat: 60.52, lon: 23.8, alt: 1640.0,
    posAge: 0, vs: -7.1, hs: 5.2, dir: 45.0, climb: null, sats: 10, temp: -7.0, humidity: 85.0, pressure: null,
    batt: 2.7, launchsite: 'Jokioinen', launchKT: null, burstKT: 30600, countKT: null, crefKT: null,
    rs41CalibrationRows: 45, rs41Firmware: 20701, rs41Board: 'RSM425', rs41CpuC: 20, rs41RadioC: 22,
    humidityTemp: -5.5,
    gnss: { pdop: 1.8, speedAcc: 0.4, levels: 'dbhz', satellites: [[2, 47, 7], [5, 44, 7], [7, 38, 6], [9, 41, 7], [13, 35, 5], [15, 49, 7], [18, 43, 7], [20, 40, 7], [24, 45, 7], [29, 36, 6], [30, 27, 3], [31, null, 0]].map(([prn, level, quality]) => ({ prn, level, quality })) },
    rs41: { txPower: 7, referenceTemp: 14, errorFlags: 0, launchHeight: 104, burstKill: 0, mainboard: 'S1234567' },
  };
  // Sonde B: DFM heard without a position fix or weather data: everything unknown is null.
  const b = {
    ser: 'D21001234', id: null, type: 'DFM', ch: 1, freq: 402.7, age: 0, time: null,
    frame: null, vframe: 12, res: 4, rssi: -104.5, afc: null, lat: null, lon: null, alt: null,
    posAge: null, vs: null, hs: null, dir: null, climb: null, sats: null, temp: null, humidity: null,
    pressure: null, batt: null, launchsite: null, launchKT: null, burstKT: null, countKT: null, crefKT: null,
    humidityTemp: null, gnss: null, rs41: null,
  };
  const sdSlot = opts.sdSlot !== false;
  let sdCard = sdSlot && opts.sdCard !== false;
  const trail = [];
  let aLast = 0;   // uptime of A's last frame
  let bLast = 0;
  let aHeard = false;
  let bHeard = false;

  // POST /api/firmware: what runs, and for how many more simulated seconds it is on trial.
  let firmware = { version: '0.2.0-mock', build: '0badc0de', trial: 0 };
  const online = {
    supported: opts.updateSupported ?? false, state: 'idle', available: null, progress: null,
    error: null, checkedAge: null, nextCheck: null, noRelease: false, pagesPending: false,
  };
  let onlineJob = null;

  function setUpdate(patch) {
    onlineJob = null;
    Object.assign(online, patch);
    emit('state', state());
  }

  function stepUpdate() {
    if (!onlineJob) return;
    if (onlineJob === 'check') {
      onlineJob = null;
      Object.assign(online, {
        state: 'available', available: config.update.channel === 'dev' ? 'nightly-mock' : '0.3.0-mock',
        checkedAge: 0, nextCheck: config.update.auto ? (config.update.channel === 'dev' ? 1 : config.update.interval_days) * 86400 : null,
      });
    } else if (online.state === 'waiting') {
      if (receiver.mode === 'receive') return;
      Object.assign(online, { state: 'downloading', progress: 0 });
    } else if (online.state === 'downloading') {
      online.progress += 25;
      if (online.progress === 100) online.state = 'installing';
    } else {
      firmware = { version: online.available, build: 'a070c0de', trial: 0 };
      onlineJob = null;
      Object.assign(online, { state: 'idle', available: null, progress: null });
    }
    emit('state', state());
  }

  /** The checks of firmware/components/ota/src/local_update.cpp. */
  function installFirmware(image) {
    const text = (at) => image.subarray(at, at + 32).toString('latin1').split('\0')[0];
    if (image.length < 352 || image[0] !== 0xe9 || image.readUInt32LE(32) !== 0xabcd5432 || text(80) !== 'cufsonde' || image.readUInt32LE(288) !== 0x54465543) {
      throw new Invalid('file is not a CUFSonde firmware image (firmware.bin)');
    }
    if (text(292) !== 'mock') throw new Invalid(`firmware is for another receiver type (${text(292)}, this is mock)`);
    return { version: text(48), build: image.subarray(176, 180).toString('hex'), trial: opts.trialSeconds ?? 60 };
  }

  /** The head of webui.bin (cuf/local_update.hpp) and its checksum. */
  function installPages(file) {
    if (file.length <= 64 || file.toString('latin1', 0, 4) !== 'CUFW' || file.readUInt32LE(4) !== 1 || file.readUInt32LE(8) !== file.length - 64 || (file.length - 64) % 4096) {
      throw new Invalid('file is not a CUFSonde web page file (webui.bin)');
    }
    const sum = createHash('sha256').update(file.subarray(64)).digest();
    if (!sum.equals(file.subarray(16, 48))) throw new Invalid('the file is damaged; the web pages are unchanged');
    return sum.toString('hex', 0, 4);
  }

  /** A receiver with its own GPS: the test says where it is ({lat, lon, ...}); null: it has none. */
  let gps = opts.gps || null;
  function setGps(p) {
    gps = p && { alt: 100, sats: 9, hs: 1.2, dir: 45, hdop: 0.9, age: 0, gps: 'fix', ...p };
    emit('position', position());
  }

  let appPosition = null;
  function setAppPosition(p) {
    appPosition = p && { lat: p.lat, lon: p.lon, alt: p.alt ?? null, hs: p.hs ?? null, dir: p.dir ?? null, received: uptime };
    emit('position', position());
  }

  /** The power controller of the board: null = it has none. */
  let battery = null;
  let reset = 'power_on';
  let temperature = { cpu: null, power: null };
  function setBattery(b, why = reset, warm = temperature) {
    temperature = warm;
    battery = b && { present: true, external: false, charging: false, percent: null, volts: null, ma: null, minutesLeft: null, ...b };
    reset = why;
    emit('state', state());
  }

  /** What a prediction server answered, for the sonde A: {path, seconds, burst}, {winds, ground} or {error}. */
  let answer = null;
  function setPrediction(p) { answer = p; emit('state', state()); }
  function prediction() {
    const { type } = config.prediction;
    if (!answer || !['open_meteo', 'tawhiri'].includes(type)) return { type, ser: null, error: null, age: null };
    return { type, ser: a.ser, error: null, age: 0, ...answer };
  }

  function position() {
    const s = config.station;
    const none = { sats: null, hs: null, dir: null, hdop: null, age: null, gps: null };
    if (gps) return { ...none, source: 'gnss', ...gps };
    if (appPosition) {
      const { received, ...fix } = appPosition;
      if (uptime - received < 60) return { ...none, ...fix, source: 'app', age: uptime - received };
    }
    if (!num(s.lat) || !num(s.lon)) return { source: 'none', lat: null, lon: null, alt: null, ...none };
    return { source: 'fixed', lat: s.lat, lon: s.lon, alt: s.alt, ...none };
  }

  function sondes() {
    const list = [];
    if (aHeard) list.push({ ...a, age: uptime - aLast, posAge: uptime - aLast, winds: WINDS });
    if (bHeard) list.push({ ...b, age: uptime - bLast });
    list.sort((x, y) => x.age - y.age);
    /* Details only for the sonde heard last, as firmware/main/state_hub.cpp. */
    return list.map((s, i) => { if (i === 0) return s; const { gnss, rs41, humidityTemp, winds, ...rest } = s; return rest; });
  }

  const imports = () => config.scan.mode === 'list' && config.scan.import.enabled;
  /** The import without what an active stored channel covers, as firmware/main/channel_book.cpp. */
  function found() {
    if (!imports()) return [];
    const family = (t) => (['M10', 'M20', 'M10M20'].includes(t) ? 'M' : t);
    return NEARBY.filter((n) => !config.channels.some((c) => c.active && family(c.type) === family(n.type) && Math.abs(c.freq_hz - n.freq * 1e6) <= 3000));
  }

  function state() {
    return {
      seq,
      device: { name: 'CUFSonde', version: firmware.version, target: 'mock', build: firmware.build, trial: firmware.trial > 0, radio: 'none', radioOk: true, board: null, decoders: TYPES, station: config.station.name || null, uptime, bootId, reset },
      receiver: {
        ...receiver, lockLeft: manualLeft(), follow: config.scan.follow, scanAltitude: config.scan.altitude_m,
        finding: { mode: config.scan.mode, import: imports(), found: found().length,
          ...(imports() ? { importResult: 'ok', importCount: NEARBY.length, importAge: uptime % 900 } : { importResult: null, importCount: null, importAge: null }) },
      },
      position: position(),
      battery, temperature,
      network: { wifi: { mode: 'sta', ssid: 'bench', ip: '192.168.1.40', rssi: -61 }, mqtt: { state: config.mqtt.enabled ? 'connected' : 'disabled' } },
      prediction: prediction(),
      feeds: {
        app: config.outputs.rdz_app ? 'waiting' : 'off', chasemapper: config.outputs.chasemapper.enabled ? 'on' : 'off',
        sd: sdSlot ? (config.outputs.sd_card ? (sdCard ? 'ok' : 'no_card') : 'off') : null,
        sdFree: config.outputs.sd_card && sdCard ? 29500 : null,
        orbits: 'off', orbitSats: null, orbitAge: null,
        aprs: 'off',
      },
      update: {
        ...online, channel: config.update.channel, auto: config.update.auto, intervalDays: config.update.interval_days,
      },
      auth: { tokenRequired: !!config.http.token },
      found: found(),
      sondes: sondes(),
    };
  }

  let lastEvent = 0;   // uptime of the latest event: `ping` only fills a silence
  function emit(event, data) {
    lastEvent = uptime;
    seq += 1;
    const frame = `event: ${event}\nid: ${seq}\ndata: ${JSON.stringify(data)}\n\n`;
    for (const res of streams) res.write(frame);
  }

  function tune(channel) {
    const c = config.channels[channel - 1];
    receiver = { ...receiver, channel, freq: c.freq_hz / 1e6, type: c.type };
  }

  function makeSpectrum() {
    const n = 60;
    const rssi = [];
    for (let i = 0; i < n; i++) {
      const f = 402.5 + i * 0.05;
      let level = -121 + 2 * Math.sin(i * 1.7 + uptime);
      if (Math.abs(f - 403.5) < 0.03) level = -78;
      if (Math.abs(f - 402.7) < 0.03) level = -101;
      rssi.push(Math.round(level * 2) / 2);
    }
    rssi[n - 1] = null;
    return { start: 402.5, step: 0.05, rssi, noiseFloor: -122.0, peak: { freq: 403.5, rssi: -78.0 }, age: 0 };
  }

  let manualAt = 0;   // uptime of the last manual choice
  const manualLeft = () => (receiver.lock === 'manual' && config.scan.manual_lock_min > 0 ? Math.max(0, manualAt + config.scan.manual_lock_min * 60 - uptime) : null);

  /** One simulated second. */
  function step() {
    uptime += 1;
    if (appPosition && uptime - appPosition.received >= 60) setAppPosition(null);
    if (firmware.trial > 0) firmware.trial -= 1;
    stepUpdate();
    if (receiver.mode === 'spectrum') {
      spectrum = makeSpectrum();
      emit('spectrum', spectrum);
      return;
    }
    const before = JSON.stringify(receiver);
    if (manualLeft() === 0) receiver = { ...receiver, mode: 'scan', lock: 'none', lockSer: null };
    const landed = a.alt <= 120;
    if (!landed) {
      const hearA = receiver.mode === 'scan' ? uptime % 2 === 0 : receiver.channel === 2;
      // The sonde keeps flying whether or not this second is spent on its channel.
      a.alt = Math.max(120, a.alt + a.vs);
      a.lat += (a.hs * Math.cos(Math.PI / 4)) / 111195;
      a.lon += (a.hs * Math.sin(Math.PI / 4)) / (111195 * Math.cos((a.lat * Math.PI) / 180));
      a.frame += 1; a.vframe += 1; a.time += 1;
      if (hearA) {
        aHeard = true; aLast = uptime; silent = 0;
        if (!trail.length || uptime - trail.at(-1).time >= 10) {
          trail.push({ lat: a.lat, lon: a.lon, time: uptime });
          if (trail.length > 16) trail.shift();
        }
        if (receiver.mode === 'scan') tune(2);
        emit('sonde', { ...a, age: 0, posAge: 0 });
        if (receiver.mode === 'scan' && receiver.lock === 'none' && (config.scan.follow === 'first' || (config.scan.altitude_m > 0 && a.alt <= config.scan.altitude_m))) {
          receiver = { ...receiver, mode: 'receive', lock: 'auto', lockSer: a.ser };   // as the firmware: a lock is a receive mode
        }
      } else if (receiver.mode === 'scan' || receiver.channel === 1) {
        bHeard = true; bLast = uptime; b.vframe += 1;
        if (receiver.mode === 'scan') tune(1);
        emit('sonde', { ...b, age: 0 });
      }
    } else {
      silent += 1;
      if (receiver.lock === 'auto' && silent >= 30) receiver = { ...receiver, mode: 'scan', lock: 'none', lockSer: null };
      if (silent >= 45) {            // next flight
        silent = 0;
        Object.assign(a, { lat: 60.52, lon: 23.8, alt: 1640.0 });
      }
    }
    if (JSON.stringify(receiver) !== before) emit('receiver', state().receiver);
    if (uptime - lastEvent >= 5) emit('ping', {});
  }

  function send(res, status, body, headers = {}) {
    const text = body === undefined ? '' : JSON.stringify(body);
    res.writeHead(status, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store', 'X-Content-Type-Options': 'nosniff', ...headers });
    res.end(text);
  }
  const fail = (res, status, code, message, field, headers) =>
    send(res, status, { error: { code, message, ...(field ? { field } : {}) } }, headers);

  function guard(req, res) {
    if (!hostIsLocal(req.headers.host) || !originMatches(req.headers.origin, req.headers.host)) {
      fail(res, 403, 'cross_origin', "request must come from the receiver's own page");
      return false;
    }
    if (config.http.token) {
      const m = /^Bearer\s+(.+)$/i.exec(req.headers.authorization || '');
      if (!m || m[1].trim() !== config.http.token) {
        fail(res, 401, 'token_required', 'write token required', undefined, { 'WWW-Authenticate': 'Bearer' });
        return false;
      }
    }
    return true;
  }

  function readJson(req, res, limit) {
    return new Promise((resolve) => {
      if (!/^application\/json\s*(;|$)/i.test(req.headers['content-type'] || '')) {
        fail(res, 415, 'content_type', 'Content-Type must be application/json');
        return resolve(undefined);
      }
      if (Number(req.headers['content-length'] || 0) > limit) {
        fail(res, 413, 'too_large', 'request body too large');
        return resolve(undefined);
      }
      const chunks = [];
      let size = 0;
      req.on('data', (c) => { size += c.length; if (size <= limit) chunks.push(c); });
      req.on('end', () => {
        if (size > limit) { fail(res, 413, 'too_large', 'request body too large'); return resolve(undefined); }
        try {
          const body = JSON.parse(Buffer.concat(chunks).toString('utf8'));
          if (!isObj(body)) throw new Error('not an object');
          resolve(body);
        } catch {
          fail(res, 400, 'bad_json', 'body must be one JSON object');
          resolve(undefined);
        }
      });
    });
  }

  function dynamicKml() {
    const point = ({ lat, lon, alt }) => `<Point>${Number.isFinite(alt) ? '<altitudeMode>absolute</altitudeMode>' : ''}<coordinates>${lon},${lat}${Number.isFinite(alt) ? ',' + alt : ''}</coordinates></Point>`;
    const pos = position();
    let body = Number.isFinite(pos.lat) ? `<Placemark><name>Receiver</name>${point(pos)}</Placemark>` : '';
    for (const sonde of sondes()) {
      if (!Number.isFinite(sonde.lat)) continue;
      const name = xml(sonde.ser);
      const age = sonde.posAge ?? sonde.age;
      body += `<Folder><name>${name}</name><Placemark><name>${name}</name><description>${xml(sonde.type)}, ${sonde.alt} m, position ${age} s old</description>${point(sonde)}</Placemark>`;
      if (trail.length && sonde.ser === a.ser) {
        const points = trail.map((p) => `${p.lon},${p.lat}`);
        if (sonde.lat !== trail.at(-1).lat || sonde.lon !== trail.at(-1).lon) points.push(`${sonde.lon},${sonde.lat}`);
        if (points.length > 1) body += `<Placemark><name>Trail</name><LineString><coordinates>${points.join(' ')}</coordinates></LineString></Placemark>`;
      }
      const estimate = prediction();
      if (estimate.ser === sonde.ser && estimate.path?.length) {
        const [lat, lon] = estimate.path.at(-1);
        body += `<Placemark><name>Estimated landing</name>${point({ lat, lon })}</Placemark>`;
      }
      body += '</Folder>';
    }
    return `${KML_HEAD}<Document>${body}</Document></kml>`;
  }

  async function handle(req, res, next) {
    const [path, query] = (req.url || '').split('?', 2);
    if (req.method === 'GET' && (path === '/live.kml' || path === '/dynamic.kml')) {
      const headers = { 'Content-Type': KML_MEDIA, 'Cache-Control': 'no-store', 'X-Content-Type-Options': 'nosniff' };
      if (path === '/dynamic.kml') { res.writeHead(200, headers); return res.end(dynamicKml()); }
      if (!hostIsLocal(req.headers.host) || !/^[a-z0-9.:[\]-]+$/i.test(req.headers.host)) {
        return fail(res, 403, 'cross_origin', "open this link from the receiver's address");
      }
      res.writeHead(200, { ...headers, 'Content-Disposition': 'attachment; filename=live.kml' });
      return res.end(`${KML_HEAD}<NetworkLink><name>CUFSonde</name><Link><href>http://${req.headers.host}/dynamic.kml</href><refreshMode>onInterval</refreshMode><refreshInterval>10</refreshInterval></Link></NetworkLink></kml>`);
    }
    if (path !== '/api' && !path.startsWith('/api/')) return next ? next() : false;
    const route = `${req.method} ${path}`;
    if (route === 'GET /api/state') return send(res, 200, state());
    if (req.method === 'GET' && (path === '/api/files' || path.startsWith('/api/files/'))) {
      if (!guard(req, res)) return true;
      const list = path === '/api/files';
      const encoded = list
        ? (query === undefined ? '/' : query.startsWith('path=') && !query.includes('&') ? query.slice(5) : '')
        : path.slice('/api/files'.length);
      const name = sdPath(encoded, list);
      if (!name || (!list && name === '/')) return fail(res, 400, 'invalid_path', 'invalid SD card path');
      if (!sdCard || !(list ? SD_FOLDERS.has(name) : SD_FILES.has(name))) {
        return fail(res, 404, 'not_found', 'SD card or path not found');
      }
      if (list) return send(res, 200, { entries: SD_FOLDERS.get(name), more: false });
      res.writeHead(200, { 'Content-Type': 'text/csv; charset=utf-8', 'Cache-Control': 'no-store',
        'X-Content-Type-Options': 'nosniff', 'Content-Disposition': `attachment; filename="${name.split('/').at(-1)}"` });
      return res.end(SD_TEXT);
    }
    if (route === 'GET /api/config') return guard(req, res) && send(res, 200, redact(config));
    if (route === 'GET /api/spectrum') {
      if (!spectrum) { res.writeHead(204, { 'Cache-Control': 'no-store' }); return res.end(); }
      return send(res, 200, spectrum);
    }
    if (route === 'GET /api/events') {
      if (streams.size >= 4) return fail(res, 503, 'busy', 'too many event streams', undefined, { 'Retry-After': '5' });
      res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-store', 'X-Content-Type-Options': 'nosniff', Connection: 'close' });
      res.write(`retry: 1000\n\nevent: state\nid: ${seq}\ndata: ${JSON.stringify(state())}\n\n`);
      streams.add(res);
      req.on('close', () => streams.delete(res));
      return true;
    }
    if (route === 'PUT /api/config') {
      if (!guard(req, res)) return true;
      const body = await readJson(req, res, MAX_CONFIG);
      if (body === undefined) return true;
      try {
        const { cfg, restart } = applyPatch(config, body);
        config = cfg;
        configWrites.push(body);
        emit('state', state());
        return send(res, 200, { ok: true, restartRequired: restart, config: redact(config) });
      } catch (e) {
        if (e instanceof Invalid) return fail(res, 422, 'invalid', e.message, e.field);
        throw e;
      }
    }
    if (route === 'POST /api/firmware' || route === 'POST /api/pages') {
      const pages = route.endsWith('pages');
      if (!config.http.token && hostIsLocal(req.headers.host) && originMatches(req.headers.origin, req.headers.host)) {
        return fail(res, 403, 'token_not_set', 'set a write token in the settings first; updates are not accepted without one');
      }
      if (!guard(req, res)) return true;
      if (!/^application\/octet-stream\s*(;|$)/i.test(req.headers['content-type'] || '')) {
        return fail(res, 415, 'content_type', 'Content-Type must be application/octet-stream');
      }
      const size = Number(req.headers['content-length'] || 0);
      if (!size) return fail(res, 400, 'no_body', 'send the file as the request body, with its length');
      if (size > (pages ? MAX_PAGES : MAX_FIRMWARE)) return fail(res, 413, 'too_large', pages ? 'file is too large; send webui.bin' : 'file is too large; send firmware.bin, not the complete installer image');
      if (pages && firmware.trial > 0) { req.resume(); return fail(res, 503, 'busy', 'the running firmware was just updated and is still being checked; try again in a minute'); }
      const chunks = [];
      for await (const c of req) chunks.push(c);
      try {
        if (pages) return send(res, 200, { ok: true, build: installPages(Buffer.concat(chunks)) });
        const next = installFirmware(Buffer.concat(chunks));
        send(res, 200, { ok: true, version: next.version, build: next.build });
        firmware = next;
        appPosition = null;
        bootId = Math.random().toString(16).slice(2, 10).padEnd(8, '0');
        uptime = 0; aHeard = false; bHeard = false;
        for (const s of streams) s.end();
        return true;
      } catch (e) {
        if (e instanceof Invalid) return fail(res, 422, 'invalid', e.message, e.field);
        throw e;
      }
    }
    if (route === 'POST /api/control') {
      if (!guard(req, res)) return true;
      const body = await readJson(req, res, MAX_CONTROL);
      if (body === undefined) return true;
      try {
        const cmd = parseControl(body);
        if (cmd.cmd === 'update_check' || cmd.cmd === 'update_install') {
          if (!online.supported) return fail(res, 501, 'not_supported', 'This build cannot update itself.');
          if (onlineJob) return fail(res, 503, 'busy', 'An update is already in progress. Try again later.');
          const check = cmd.cmd === 'update_check';
          if (!check && !online.available) return fail(res, 422, 'invalid', 'Check for an update before installing.');
          commands.push(JSON.parse(JSON.stringify(body)));
          onlineJob = check ? 'check' : 'install';
          Object.assign(online, {
            state: check ? 'checking' : receiver.mode === 'receive' ? 'waiting' : 'downloading',
            progress: check || receiver.mode === 'receive' ? null : 0, error: null, noRelease: false,
          });
          emit('state', state());
          return send(res, 200, { ok: true });
        }
        if (cmd.channel && !config.channels[cmd.channel - 1]) throw new Invalid('no such channel', 'channel');
        commands.push(JSON.parse(JSON.stringify(body)));
        if (cmd.cmd === 'scan') receiver = { ...receiver, mode: 'scan', lock: 'none', lockSer: null };
        if (cmd.cmd === 'spectrum') receiver = { mode: 'spectrum', channel: null, freq: null, type: null, lock: 'none', lockSer: null };
        if (cmd.cmd === 'receive') {
          manualAt = uptime;
          const listed = cmd.freq ? config.channels.findIndex((c) => c.freq_hz === Math.round(cmd.freq * 1e6) && c.type === cmd.type) : -1;
          if (listed >= 0) cmd.channel = listed + 1;
          if (cmd.channel) { receiver = { ...receiver, mode: 'receive', lock: 'manual', lockSer: null }; tune(cmd.channel); }
          else if (cmd.freq) receiver = { mode: 'receive', channel: null, freq: cmd.freq, type: cmd.type, lock: 'manual', lockSer: null };
          else {
            const active = config.channels.map((c, i) => (c.active ? i + 1 : 0)).filter(Boolean);
            const at = active.indexOf(receiver.channel);
            const nextCh = receiver.mode === 'receive' && at >= 0 ? active[(at + 1) % active.length] : (receiver.channel || active[0]);
            receiver = { ...receiver, mode: 'receive', lock: 'manual', lockSer: null };
            if (nextCh) tune(nextCh);
          }
        }
        emit('receiver', state().receiver);
        return send(res, 200, { ok: true });
      } catch (e) {
        if (e instanceof Invalid) return fail(res, 422, 'invalid', e.message, e.field);
        throw e;
      }
    }
    return fail(res, 404, 'not_found', 'no such API path');
  }

  function start() { if (!timer) { timer = setInterval(step, tickMs); timer.unref?.(); } }
  function stop() {
    if (timer) clearInterval(timer);
    timer = null;
    for (const res of streams) res.end();
    streams.clear();
  }
  if (opts.autoStart !== false) start();

  return {
    handle, start, stop, step, state, commands, configWrites,
    /** Stored configuration including secrets (tests check they never reach the browser). */
    storedConfig: () => structuredClone(config),
    setSonde: (patch) => Object.assign(a, patch),
    setGps,
    setAppPosition,
    setBattery,
    setPrediction,
    setSdCard: (present) => { sdCard = sdSlot && present; emit('state', state()); },
    setUpdate,
  };
}
