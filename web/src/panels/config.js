// Settings: everything in the settings document that has no page of its own.
import { getJson, putJson, setToken, SONDE_TYPES } from '../api.js';
import { esc, num, pageHead } from '../ui.js';
import { toggleSecret } from './wifi.js';

const on = (v, yes) => (v ? yes : 'Off');
const BOARD_TYPES = [
  ['auto', 'Automatic'], ['tbeam', 'T-Beam 1.x'], ['tbeam_07', 'T-Beam 0.7'],
  ['lora32_v21', 'LoRa32 V2.1'], ['m5_core', 'M5Stack Core'], ['m5_core2', 'M5Stack Core2'],
  ['cyd', 'CYD'], ['custom', 'Custom'],
];
const BOARD_PINS = [
  ['radio_sck', 'Radio SCK'], ['radio_miso', 'Radio MISO'], ['radio_mosi', 'Radio MOSI'],
  ['radio_cs', 'Radio CS'], ['radio_reset', 'Radio reset'], ['oled_sda', 'OLED SDA'],
  ['oled_scl', 'OLED SCL'], ['oled_reset', 'OLED reset'], ['button', 'Button'], ['gps_rx', 'GPS RX'],
];

/**
 * Field: [path, label, kind, {help, unit, flag, when}]. Kinds: text, int, float? (empty = null,
 * "not set"), bool (`values` = what is stored for off and on, if not false and true), secret (write-only; `flag` = path of its *_set member), types (1 to 4 sonde
 * types), choice (one of `options`: [value, label, help, fields that belong to it]).
 * `when` = the switches that bring the field into use, each a path or "path=chosen value" (or
 * "path=one|another").
 * Paths are those of GET/PUT /api/config (docs/API.md). Wi-Fi and the channels have own pages.
 */
const SECTIONS = [
  ['station', 'Station and position', (c) => `${c.station.name}, ${c.station.lat == null ? 'no fixed position' : `${num(c.station.lat, 4)}, ${num(c.station.lon, 4)}`}`, [
    ['station.name', 'Station name', 'text', { help: '1 to 14 letters, digits or hyphens. Used after a restart.' }],
    ['station.lat', 'Latitude', 'float?', { help: 'Used until the receiver\'s own GPS gives a position. Leave all three empty when it is not known.' }],
    ['station.lon', 'Longitude', 'float?'],
    ['station.alt', 'Altitude', 'float?', { unit: 'm' }],
    ['station.gps', 'Use the board\'s GPS', 'bool', { help: 'On boards that have one, such as the T-Beam. Off saves power. Used after a restart.' }],
    ['station.battery_mah', 'Battery capacity', 'int', { unit: 'mAh', help: 'Printed on the battery. Used for the time left on a T-Beam. With 0, the receiver learns it while the battery runs down.' }],
  ]],
  ['board', 'Board', (c) => BOARD_TYPES.find(([type]) => type === c.board?.type)?.[1] || 'Automatic', [
    ['board.type', 'Board type', 'choice', { options: BOARD_TYPES.map(([type, label]) => [
      type, label, type === 'auto' ? 'Board changes take effect after a restart.' : type === 'custom' ?
        'Use GPIO numbers. Enter -1 for an unused pin. Radio SCK, MISO, MOSI and CS are required.' : '',
      type === 'custom' ? BOARD_PINS.map(([key, name]) => [`board.pins.${key}`, name, 'int']) : [],
    ]) }],
  ]],
  ['finding', 'Finding sondes', (c) => (c.scan.mode === 'sweep' ? `The whole band, ${num(c.scan.sweep.start_khz / 1000, 1)} to ${num(c.scan.sweep.end_khz / 1000, 1)} MHz` : `Frequency list${c.scan.import.enabled ? ' and SondeHub' : ''}`), [
    ['scan.mode', 'Listen to', 'choice', { options: [
      ['list', 'The frequency list', 'The ticked channels on the Frequencies page, in turn.', [
        ['scan.import.enabled', 'Add what SondeHub sees nearby', 'bool', { help: 'A frequency already on your list is not added twice. Needs internet. Sends the station position, rounded to 0.01°, to sondehub.org.' }],
        ['scan.import.distance_km', 'Within', 'int', { unit: 'km', when: ['scan.import.enabled'] }],
        ['scan.import.max_age_h', 'Heard in the last', 'int', { unit: 'h', when: ['scan.import.enabled'] }],
        ['scan.import.interval_min', 'Ask every', 'int', { unit: 'min', when: ['scan.import.enabled'], help: '5 or more.' }],
      ]],
      ['sweep', 'The whole band, step by step', 'The frequency list and SondeHub are not used.', [
        ['scan.sweep.start_khz', 'From', 'int', { unit: 'kHz' }],
        ['scan.sweep.end_khz', 'To', 'int', { unit: 'kHz', help: '400000 to 406000.' }],
        ['scan.sweep.step_khz', 'Step', 'int', { unit: 'kHz', help: 'With 100 kHz one round takes about a minute for each sonde type.' }],
        ['scan.sweep.types', 'Sonde types to try, 1 to 4', 'types'],
      ]],
    ] }],
    ['scan.rs92_orbits', 'Fetch orbit data for the RS92', 'bool', { help: 'An RS92 can be placed on the map only with it. Loaded from NOAA every two hours while an RS92 is listened for. Tells NOAA nothing about you.' }],
  ]],
  ['lock', 'Locking on a sonde', (c) => (c.scan.follow === 'first' ? 'The first one heard' : c.scan.altitude_m > 0 ? `Not above ${c.scan.altitude_m} m` : 'Never, always scanning'), [
    ['scan.follow', 'Do not lock on sondes above a set altitude', 'bool', { values: ['first', 'descending'], help: 'Works with the list and with the whole band. When on, waits for a sonde that is coming down below the altitude. When off, locks on the first sonde heard. Lets go after 30 seconds of silence.' }],
    ['scan.altitude_m', 'Altitude', 'int', { unit: 'm', when: ['scan.follow'], help: '0 means never lock, always scan.' }],
    ['scan.manual_lock_min', 'Your own lock ends after', 'int', { unit: 'min', help: 'When you lock to a frequency yourself. 0 means never.' }],
  ]],
  ['prediction', 'Landing prediction', (c) => ({ off: 'Off', sonde: 'From the wind the sonde has met', open_meteo: 'With the Open-Meteo wind forecast', tawhiri: 'From a Tawhiri server' }[c.prediction.type]), [
    ['prediction.type', 'Work it out from', 'choice', { options: [
      ['sonde', 'The wind the sonde itself has met', 'Needs no Internet. Best when the sonde was heard on its way up too.', []],
      ['open_meteo', 'The same and a wind forecast from Open-Meteo', 'Knows the wind below the sonde. The receiver sends the place of the sonde, rounded to about 10 km.', []],
      ['tawhiri', 'A Tawhiri server', 'Your own, or one you may use. The receiver sends the place, height and speed of the sonde.', []],
      ['off', 'No prediction', 'Nothing is shown.', []],
    ] }],
    ['prediction.url', 'Address of the server', 'text', { when: ['prediction.type=open_meteo|tawhiri'], help: 'As http://192.0.2.10:8000/api/v1/. With Open-Meteo, leave empty for the public server.' }],
  ]],
  ['radio', 'Radio', (c) => `Offset ${num(c.radio.freq_offset_hz)} Hz, filter widths`, [
    ['radio.freq_offset_hz', 'Frequency offset', 'int', { unit: 'Hz', help: 'Corrects the crystal of this board. Used after a restart, like the filter widths.' }],
  ]],
  ['spectrum', 'Spectrum', (c) => `From ${c.spectrum.start_mhz} MHz, ${c.spectrum.channel_khz} kHz steps`, [
    ['spectrum.start_mhz', 'Start', 'int', { unit: 'MHz' }],
    ['spectrum.channel_khz', 'Step', 'int', { unit: 'kHz' }],
    ['spectrum.noise_floor_dbm', 'Bottom of the plot', 'int', { unit: 'dBm' }],
  ]],
  ['mqtt', 'MQTT', (c) => on(c.mqtt.enabled, c.mqtt.host || 'On'), [
    ['mqtt.enabled', 'Send to an MQTT broker', 'bool', { help: 'These are used after a restart, except the two intervals.' }],
    ['mqtt.host', 'Server', 'text'],
    ['mqtt.port', 'Port', 'int'],
    ['mqtt.user', 'User name', 'text'],
    ['mqtt.password', 'Password', 'secret', { flag: 'mqtt.password_set' }],
    ['mqtt.prefix', 'Topic prefix', 'text', { help: 'Ends with /. {station} stands for the station name, so every receiver has topics of its own.' }],
    ['mqtt.report_interval_s', 'Report interval', 'int', { unit: 's' }],
    ['mqtt.position_interval_s', 'Send own position every', 'int', { unit: 's', help: 'Topic gps: place, speed, course, altitude and satellites. 0: not sent. Everyone who reads the broker sees where you are.' }],
  ]],
  ['outputs', 'Outputs', (c) => [c.outputs.rdz_app && 'App', c.outputs.chasemapper.enabled && 'Chasemapper', c.outputs.sd_card && 'SD card', c.outputs.aprs?.enabled && 'APRS upload'].filter(Boolean).join(', ') || 'Off', [
    ['outputs.rdz_app', 'Serve the rdzSonde Android app', 'bool', { help: 'The app finds the receiver on the same network by itself. Everyone on that network can then read the sonde data. All of these are used after a restart.' }],
    ['outputs.chasemapper.enabled', 'Send to Chasemapper', 'bool'],
    ['outputs.chasemapper.host', 'Computer', 'text', { when: ['outputs.chasemapper.enabled'], help: 'Name or address of the computer Chasemapper runs on.' }],
    ['outputs.chasemapper.port', 'Port', 'int', { when: ['outputs.chasemapper.enabled'], help: 'The Horus UDP port of Chasemapper, usually 55672.' }],
    ['outputs.sd_card', 'Log to the SD card', 'bool', { help: 'On the TTGO LoRa32 v2.1. One file for each sonde, in a folder for each month. The card is never formatted.' }],
    ['outputs.aprs.enabled', 'Send sonde reports over APRS', 'bool', { help: 'Uses radiosondy.info by default. Everyone can see the reports and your call sign. Used after a restart.' }],
    ['outputs.aprs.host', 'APRS server', 'text', { when: ['outputs.aprs.enabled'] }],
    ['outputs.aprs.port', 'APRS port', 'int', { when: ['outputs.aprs.enabled'] }],
    ['outputs.aprs.callsign', 'Call sign', 'text', { when: ['outputs.aprs.enabled'] }],
    ['outputs.aprs.passcode', 'APRS passcode', 'secret', { flag: 'outputs.aprs.passcode_set', when: ['outputs.aprs.enabled'], help: '1 to 5 digits.' }],
  ]],
  ['access', 'Write token', (c) => (c.http.token_set ? 'Set' : 'Not set, anyone on this network can change settings'), [
    ['http.token', 'Write token', 'secret', { flag: 'http.token_set', help: '12 to 64 characters. Asked before anything is changed, and needed for firmware updates. It cannot be read back, so keep a copy.' }],
  ]],
];

/* Phone number pads have no minus sign, so these get the full keyboard. */
const SIGNED = new Set(['station.lat', 'station.lon', 'station.alt', 'radio.freq_offset_hz', 'spectrum.noise_floor_dbm']);
for (const [key] of BOARD_PINS) SIGNED.add(`board.pins.${key}`);

const FAMILIES = [['rs41', 'RS41'], ['rs92', 'RS92'], ['dfm', 'DFM'], ['m10m20', 'M10/M20'], ['mp3h', 'MP3H']];
const WIDTHS = FAMILIES.flatMap(([id, name]) => [
  [`radio.bandwidth.${id}.rx_hz`, `${name} receive width`, 'int'],
  [`radio.bandwidth.${id}.afc_hz`, `${name} AFC width`, 'int'],
]);
/** The fields of one option apply only while it is chosen. */
const within = (path, value, fields) => fields.map(([p, label, kind, o = {}]) => [p, label, kind, { ...o, when: [`${path}=${value}`, ...(o.when || [])] }]);
const flat = (field) => [field, ...(field[3]?.options || []).flatMap(([value, , , fields]) => within(field[0], value, fields))];
const FIELDS = [...SECTIONS.flatMap((s) => s[3].flatMap(flat)), ...WIDTHS];

const at = (obj, path) => path.split('.').reduce((o, k) => (o == null ? undefined : o[k]), obj);

function put(obj, path, value) {
  const keys = path.split('.');
  let o = obj;
  for (const k of keys.slice(0, -1)) o = o[k] || (o[k] = {});
  o[keys.at(-1)] = value;
}

/** Text shown for a stored value; null/undefined (unknown / not set) is empty, never "0". */
const shown = (value) => (value == null ? '' : String(value));

function fieldHtml(cfg, [path, label, kind, { help = '', unit = '', flag = '', when = [], options = [], values = [false, true] } = {}]) {
  const id = `cfg-${path.replace(/\./g, '-')}`;
  const note = help ? `<p class="note" id="${id}-note">${esc(help)}</p>` : '';
  const desc = help ? ` aria-describedby="${id}-note"` : '';
  const cond = when.length ? ` data-when="${when.join(' ')}"` : '';
  if (kind === 'bool') return `<div class="check"${cond}><input id="${id}" type="checkbox" data-key="${path}"${desc}${at(cfg, path) === values[1] ? ' checked' : ''}><label for="${id}">${esc(label)}</label>${note}</div>`;
  if (kind === 'choice') {
    return `<fieldset class="choice" data-key="${path}" tabindex="-1"${cond}><legend>${esc(label)}</legend>${options.map(([value, name, about, fields]) => `<div class="check"><input id="${id}-${value}" type="radio" name="${path}" value="${value}"${about ? ` aria-describedby="${id}-${value}-note"` : ''}${at(cfg, path) === value ? ' checked' : ''}><label for="${id}-${value}">${esc(name)}</label>${about ? `<p class="note" id="${id}-${value}-note">${esc(about)}</p>` : ''}</div>
      ${fields.length ? `<div class="choice-more" data-when="${path}=${value}">${within(path, value, fields).map((f) => fieldHtml(cfg, f)).join('')}</div>` : ''}`).join('')}</fieldset>`;
  }
  if (kind === 'types') {
    const list = at(cfg, path) || [];
    return `<fieldset class="types" data-key="${path}" tabindex="-1"${cond}><legend>${esc(label)}</legend>${SONDE_TYPES.map(([v, l]) => `<label><input type="checkbox" value="${v}"${list.includes(v) ? ' checked' : ''}> ${l}</label>`).join('')}</fieldset>`;
  }
  if (kind === 'secret') {
    const stored = !!at(cfg, flag);
    return `<div class="field"${cond}><label for="${id}">${esc(label)}</label><div class="secret"><input id="${id}" type="password" data-key="${path}" maxlength="64" autocomplete="new-password" placeholder="${stored ? 'unchanged' : 'not set'}"${desc}><button type="button" data-show aria-label="Show password">Show</button></div>${note}
      ${stored ? `<label class="remove"><input type="checkbox" data-clear="${path}"> Remove the stored one</label>` : ''}</div>`;
  }
  const input = `<input id="${id}" type="text" data-key="${path}" autocomplete="off" ${kind === 'text' || SIGNED.has(path) ? 'autocapitalize="off" spellcheck="false"' : 'inputmode="decimal"'}${desc} value="${esc(shown(at(cfg, path)))}">`;
  return `<div class="field"${cond}><label for="${id}">${esc(label)}</label>${unit || kind !== 'text' ? `<div class="with-unit">${input}<span>${unit}</span></div>` : input}${note}</div>`;
}

const widthsHtml = (cfg) => `<div class="bw"><b>Filter</b><b>Receive, Hz</b><b>AFC, Hz</b>${FAMILIES.map(([id, name]) => `<span>${name}</span>${['rx_hz', 'afc_hz'].map((k) => {
  const path = `radio.bandwidth.${id}.${k}`;
  return `<input type="text" inputmode="numeric" autocomplete="off" data-key="${path}" aria-label="${name} ${k === 'rx_hz' ? 'receive' : 'AFC'} width, Hz" value="${esc(shown(at(cfg, path)))}">`;
}).join('')}`).join('')}</div>`;

export function mountConfig(root, ctx, part) {
  root.innerHTML = `${pageHead('Settings')}<div id="config-body"><p class="muted">Loading…</p></div>`;
  const body = root.querySelector('#config-body');
  let alive = true;
  let config = null;
  let open = new Set(part ? [part] : []);

  const input = (path) => body.querySelector(`[data-key="${path}"]`);
  const chosen = (path) => input(path).querySelector(`input[name="${path}"]:checked`)?.value;
  const inUse = (when) => when.every((cond) => {
    const [path, value] = cond.split('=');
    return value === undefined ? input(path).checked : value.split('|').includes(chosen(path));
  });
  const bar = (dirty, status = '', cls = '', restart = false) => ctx.setSaveBar({ dirty, status, cls, restart, onSave: save });

  /** @returns {{patch: object, error: string, path?: string}} only what differs from the receiver's. */
  function changes() {
    const patch = {};
    for (const [path, label, kind, { when = [], values = [false, true] } = {}] of FIELDS) {
      if (!inUse(when)) continue;   /* switched off and out of sight: keep the stored value */
      const el = input(path);
      const old = at(config, path);
      if (kind === 'bool') {
        if (el.checked !== (old === values[1])) put(patch, path, values[+el.checked]);
        continue;
      }
      if (kind === 'choice') {
        if (chosen(path) !== undefined && chosen(path) !== old) put(patch, path, chosen(path));
        continue;
      }
      if (kind === 'types') {
        const ticked = [...el.querySelectorAll('input:checked')].map((i) => i.value);
        const list = [...(old || []).filter((t) => ticked.includes(t)), ...ticked.filter((t) => !(old || []).includes(t))];
        if (list.join() === (old || []).join()) continue;
        if (!list.length || list.length > 4) return { patch, path, error: 'Choose 1 to 4 sonde types' };
        put(patch, path, list);
        continue;
      }
      if (kind === 'secret') {
        const clear = body.querySelector(`[data-clear="${path}"]`);
        if (el.value) put(patch, path, el.value);
        else if (clear && clear.checked) put(patch, path, '');
        continue;
      }
      const text = el.value.trim();
      if (text === shown(old)) continue;
      if (kind === 'text') { put(patch, path, text); continue; }
      if (text === '' && kind === 'float?') { put(patch, path, null); continue; }
      const n = Number(text.replace(',', '.').replace('−', '-'));
      if (text === '' || !Number.isFinite(n) || (kind === 'int' && !Number.isInteger(n))) {
        return { patch, path, error: `${label}: type a ${kind === 'int' ? 'whole number' : 'number'}` };
      }
      put(patch, path, n);
    }
    return { patch, error: '' };
  }

  function mark() {
    const { patch, error, path } = changes();
    body.querySelectorAll('[aria-invalid]').forEach((el) => el.removeAttribute('aria-invalid'));
    if (error) input(path).setAttribute('aria-invalid', 'true');
    const dirty = !!error || Object.keys(patch).length > 0;
    bar(dirty, error || (dirty ? 'Unsaved changes' : ''), error ? 'err' : '');
  }

  function showConditional() {
    body.querySelectorAll('[data-when]').forEach((el) => { el.hidden = !inUse(el.dataset.when.split(' ')); });
  }

  /** Open the section of a field and go to it. The path may be a group, as "radio.bandwidth.dfm". */
  function goTo(path) {
    const el = input(path) || [...body.querySelectorAll('[data-key]')].find((n) => n.dataset.key.startsWith(`${path}.`));
    if (!el) return;
    el.closest('details').open = true;
    el.setAttribute('aria-invalid', 'true');
    el.focus();
  }

  function render(data) {
    config = data;
    body.innerHTML = SECTIONS.map(([id, title, summary, fields]) => `<details class="group" id="sec-${id}"${open.has(id) ? ' open' : ''}>
      <summary><span><b>${title}</b><small>${esc(summary(data))}</small></span></summary>
      <div class="group-body">${fields.map((f) => fieldHtml(data, f)).join('')}${id === 'radio' ? widthsHtml(data) : ''}</div>
    </details>`).join('');
    showConditional();
  }

  body.addEventListener('input', () => { showConditional(); mark(); });
  body.addEventListener('click', (e) => {
    const show = e.target.closest('[data-show]');
    if (show) toggleSecret(show);
  });

  async function save() {
    const { patch, error, path } = changes();
    if (error) { goTo(path); return; }
    bar(false, 'Saving…');
    try {
      const res = await putJson('/api/config', patch);
      /* A token just set is the one this tab needs from now on; the form never shows it again. */
      if (patch.http && typeof patch.http.token === 'string') setToken(patch.http.token);
      if (!alive) return;
      open = new Set([...body.querySelectorAll('details[open]')].map((d) => d.id.slice(4)));
      render(res.config);
      if (res.restartRequired) bar(false, 'Saved. Used after a restart.', 'ok', true);
      else bar(false, 'Saved', 'ok');
    } catch (e) {
      if (!alive) return;
      const field = FIELDS.find((f) => f[0] === e.field);
      bar(true, field ? `${field[1]}: ${e.reason}` : e.message, 'err');
      if (e.field) goTo(e.field);
    }
  }

  getJson('/api/config').then((data) => {
    if (!alive) return;
    render(data);
    const target = part && body.querySelector(`#sec-${CSS.escape(part)}`);
    if (target) target.scrollIntoView({ block: 'start' });
  }).catch((e) => { if (alive) body.innerHTML = `<p class="err">${esc(e.message)}</p>`; });
  return () => { alive = false; };
}
