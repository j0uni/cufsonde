// SPDX-License-Identifier: GPL-3.0-or-later
// The settings form of the USB set-up page for receivers that speak CUF2: every key of the
// settings document (firmware/components/config/src/settings.cpp, table in docs/API.md).
//
// The form checks only what it must to build the document (a number is a number). Ranges and
// formats are in the hints and are judged by the receiver, whose answer names the field; that
// keeps one set of rules, the firmware's. Secrets are write-only: the receiver reports
// *_set flags. An empty input keeps the stored secret, a tick box removes it.
export const MAX_NETWORKS = 9, MAX_CHANNELS = 24;

const SONDE_TYPES = [['RS41', 'RS41'], ['RS92', 'RS92'], ['DFM', 'DFM'], ['M10', 'M10'], ['M20', 'M20'],
  ['M10M20', 'M10 or M20'], ['MP3H', 'MP3H']];
const FAMILIES = [['rs41', 'RS41'], ['rs92', 'RS92'], ['dfm', 'DFM'], ['m10m20', 'M10 and M20'], ['mp3h', 'MP3H']];
const BOARD_TYPES = [
  ['auto', 'Automatic'], ['tbeam', 'T-Beam 1.x'], ['tbeam_07', 'T-Beam 0.7'],
  ['lora32_v21', 'LoRa32 V2.1'], ['m5_core', 'M5Stack Core'], ['m5_core2', 'M5Stack Core2'],
  ['cyd', 'CYD'], ['custom', 'Custom'],
];
const BOARD_PINS = [
  ['radio_sck', 'Radio SCK'], ['radio_miso', 'Radio MISO'], ['radio_mosi', 'Radio MOSI'],
  ['radio_cs', 'Radio CS'], ['radio_reset', 'Radio reset'], ['oled_sda', 'OLED SDA'],
  ['oled_scl', 'OLED SCL'], ['oled_reset', 'OLED reset'], ['button', 'Button'], ['gps_rx', 'GPS RX'],
].map(([key, label]) => [`board.pins.${key}`, label, 'int', {signed: true}]);
const UPDATE = [
  ['update.channel', 'Update channel', 'select', {options: [['prod', 'Stable'], ['dev', 'Nightly']]}],
  ['update.auto', 'Update by itself', 'bool', {}],
  ['update.interval_days', 'Stable update interval, days', 'int', {hint: '1 to 30 days. Nightly builds are checked every day.'}],
];

// [path, label, kind, options]. Kinds: text, int, float? (empty = not set), bool, select, secret,
// types (sonde type names separated by commas, an array in the document).
const STATION = [
  ['station.name', 'Station name', 'text', {hint: '1 to 14 letters, digits or hyphens, no hyphen first or last. It is the host name on the network and the MQTT client name. A new name is used after a restart.'}],
  ['station.lat', 'Latitude, degrees', 'float?', {hint: '-90 to 90, south negative. Empty: no fixed position.', placeholder: '60.1699'}],
  ['station.lon', 'Longitude, degrees', 'float?', {hint: '-180 to 180, west negative. Given together with the latitude.', placeholder: '24.9384'}],
  ['station.alt', 'Altitude, metres', 'float?', {hint: '-500 to 9000. Empty: not set.'}],
  ['station.gps', 'Use the GPS of the board', 'bool', {note: 'On boards that have one, such as the T-Beam. Used after a restart.'}],
  ['station.battery_mah', 'Battery capacity, mAh', 'int', {hint: '0 to 50000, as printed on the battery. Used for the time left on a T-Beam. 0: not known.'}],
];
const ACCESS_POINT = [
  ['wifi.ap.ssid', 'Name of the receiver\'s own network (SSID)', 'text', {hint: '1 to 32 bytes. The receiver opens this network when it cannot join any of the networks above.'}],
  ['wifi.ap.password', 'Password of the receiver\'s own network', 'secret', {flag: 'wifi.ap.password_set', hint: '8 to 63 characters.', remove: 'Remove the password: anyone nearby can then join the receiver\'s network'}],
];
const MQTT = [
  ['mqtt.enabled', 'Send received data to an MQTT broker', 'bool', {}],
  ['mqtt.host', 'Broker address', 'text', {hint: 'Host name or IPv4 address, without mqtt:// and without a port. Needed when sending is on.', placeholder: 'mqtt.example.org'}],
  ['mqtt.port', 'Port', 'int', {hint: '1 to 65535. MQTT normally uses 1883.'}],
  ['mqtt.user', 'User name', 'text', {hint: 'At most 63 bytes. Also sent as the user in the data.'}],
  ['mqtt.password', 'Password', 'secret', {flag: 'mqtt.password_set', hint: 'At most 63 bytes.', remove: 'Remove the stored password'}],
  ['mqtt.prefix', 'Topic prefix', 'text', {hint: 'Ends with a slash, no + or #. {station} stands for the station name. Topics are the prefix plus packet, uptime, status and gps.'}],
  ['mqtt.report_interval_s', 'Uptime report interval, seconds', 'int', {hint: '1 to 86400. Takes effect at once.'}],
  ['mqtt.position_interval_s', 'Own position interval, seconds', 'int', {hint: '0 to 3600, 0: not sent. The topic gps tells where the receiver is.'}],
];
const OUTPUTS = [
  ['outputs.rdz_app', 'Serve the rdzSonde Android app', 'bool', {note: 'The app finds the receiver on the same network by itself. Everyone on that network can then read the sonde data.'}],
  ['outputs.chasemapper.enabled', 'Send to Chasemapper', 'bool', {}],
  ['outputs.chasemapper.host', 'Computer Chasemapper runs on', 'text', {hint: 'Host name or IPv4 address. Needed when sending is on.'}],
  ['outputs.chasemapper.port', 'Port', 'int', {hint: 'The Horus UDP port of Chasemapper, usually 55672.'}],
  ['outputs.sd_card', 'Log to the SD card', 'bool', {note: 'On the TTGO LoRa32 v2.1. The card is never formatted.'}],
  ['outputs.aprs.enabled', 'Send to radiosondy.info', 'bool', {note: 'Sends every sonde to radiosondy.info with your call sign. Everyone can see it.'}],
  ['outputs.aprs.host', 'APRS server', 'text', {}],
  ['outputs.aprs.port', 'APRS port', 'int', {}],
  ['outputs.aprs.callsign', 'Call sign', 'text', {}],
  ['outputs.aprs.passcode', 'APRS passcode', 'secret', {flag: 'outputs.aprs.passcode_set', hint: '1 to 5 digits.', remove: 'Remove the stored passcode'}],
];
const PREDICTION = [
  ['prediction.type', 'Work out the landing place from', 'select', {options: [['sonde', 'The wind the sonde has met, no Internet needed'], ['open_meteo', 'The same and a wind forecast from Open-Meteo'], ['tawhiri', 'A Tawhiri server'], ['off', 'Nothing, no prediction']], hint: 'Open-Meteo is sent the place of the sonde, rounded to 0.1 degrees. A Tawhiri server is sent its place, height and speed.'}],
  ['prediction.url', 'Address of the server', 'text', {hint: 'At most 127 characters, as http://192.0.2.10:8000/api/v1/. Needed for Tawhiri. With Open-Meteo, empty means the public server.'}],
];
const SCAN = [
  ['scan.follow', 'Do not lock on sondes above a set altitude', 'bool', {values: ['first', 'descending'], note: 'Used with the frequency list and with the whole band. On: locks only on a sonde that is coming down below the altitude. Off: locks on the first sonde heard, at any altitude. Both let go after 30 seconds of silence.'}],
  ['scan.altitude_m', 'Altitude, metres', 'int', {hint: 'Used when the box above is ticked. 0 to 40000. 0 means never lock, always scan.'}],
  ['scan.manual_lock_min', 'Your own lock ends after, minutes', 'int', {hint: '0 to 1440. When you lock to a frequency yourself, scanning goes on after this time. 0: never.'}],
];
const FIND = [
  ['scan.mode', 'Listen to', 'select', {options: [['list', 'The frequencies above, in turn'], ['sweep', 'The whole band, step by step']], hint: 'One or the other. The channels can be chosen by hand in both.'}],
];
const ORBITS = [
  ['scan.rs92_orbits', 'Fetch orbit data for the RS92', 'bool', {note: 'An RS92 can be placed on the map only with it. Loaded from NOAA every two hours while an RS92 is listened for.'}],
];
const FIND_SWEEP = [
  ['scan.sweep.start_khz', 'First frequency, kHz', 'int', {hint: '400000 to 406000.'}],
  ['scan.sweep.end_khz', 'Last frequency, kHz', 'int', {hint: '400000 to 406000, above the first.'}],
  ['scan.sweep.step_khz', 'Step, kHz', 'int', {hint: '10 to 1000, at most 1000 steps. With 100 kHz one round takes about a minute per sonde type, and only sondes on whole 100 kHz frequencies are heard.'}],
  ['scan.sweep.types', 'Sonde types to listen for', 'types', {hint: 'One to four of RS41, RS92, DFM, M10M20, M10, M20, MP3H, separated by commas. Each type is one more listen on every step.'}],
];
const FIND_IMPORT = [
  ['scan.import.enabled', 'Add the frequencies of the sondes SondeHub sees nearby', 'bool', {note: 'A frequency already on the list is not added twice. Needs Internet and the station position above. The position, rounded to 0.01 degrees (about 1 km), is sent to api.v2.sondehub.org; nothing else is.'}],
  ['scan.import.distance_km', 'Within this distance, km', 'int', {hint: '1 to 700.'}],
  ['scan.import.max_age_h', 'Heard by anyone within, hours', 'int', {hint: '1 to 48.'}],
  ['scan.import.interval_min', 'Fetch every, minutes', 'int', {hint: '5 to 1440.'}],
];
const RADIO = [
  ['radio.freq_offset_hz', 'Receive frequency correction, Hz', 'int', {hint: '-100000 to 100000. Corrects the error of this board\'s crystal.'}],
];
const SPECTRUM = [
  ['spectrum.start_mhz', 'First frequency of the sweep, MHz', 'int', {hint: 'Whole number, 395 to 410.'}],
  ['spectrum.channel_khz', 'Measurement step, kHz', 'int', {hint: '1 to 100. Below 3 kHz the sweep covers only the lower part of the band.'}],
  ['spectrum.noise_floor_dbm', 'Bottom of the plot on the display, dBm', 'int', {hint: '-150 to 0.'}],
  ['spectrum.marker', 'Frequency markers in the plot', 'bool', {note: 'Stored; firmware 0.2 does not use it yet.'}],
];
const DISPLAY = [
  ['display.saver_mode', 'Switch the display off', 'select', {options: [[0, 'Never'], [1, 'After the time below'], [2, 'After the time below, when nothing is received']]}],
  ['display.saver_s', 'Time before the display goes off, seconds', 'int', {hint: '0 to 3600.'}],
  ['display.contrast', 'OLED contrast', 'int', {hint: '0 to 255, or -1 for the panel\'s own default.'}],
  ['display.tft_orient', 'Orientation of a TFT display', 'select', {options: [[0, '0'], [1, '1 (default)'], [2, '2'], [3, '3']]}],
  ['history.mode', 'Keep the last reception', 'select', {options: [[0, 'Off'], [1, 'Last reception'], [2, 'Last reception and a sampled track']]}],
];
const ACCESS = [
  ['http.token', 'Write token of the web pages', 'secret', {flag: 'http.token_set', hint: '12 to 64 letters, digits or symbols without spaces. When set, the web pages ask for it before they change settings or control the receiver.', remove: 'Remove the token: everyone on the same network can then change settings'}],
];

const at = (obj, path) => path.split('.').reduce((o, k) => (o == null ? undefined : o[k]), obj);
function put(obj, path, value) {
  const keys = path.split('.');
  let o = obj;
  for (const k of keys.slice(0, -1)) o = o[k] ||= {};
  o[keys.at(-1)] = value;
}
// Text shown for a stored value: null (not set) is empty, never "0".
const shown = value => (value == null ? '' : String(value));
// 403500000 -> "403.500", 403512500 -> "403.5125"
const mhz = hz => { const fixed = (hz / 1e6).toFixed(6).replace(/0{1,3}$/, ''); return fixed; };

function make(tag, props = {}, ...children) {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(props)) {
    if (k === 'class') e.className = v; else if (k in e) e[k] = v; else e.setAttribute(k, v);
  }
  e.append(...children);
  return e;
}

// One labelled control with its hint and its problem line. setId() names the parts, so list
// rows can be renumbered.
function control(input, label, {hint = '', check = false} = {}) {
  const labelEl = make('label', {}, check ? '' : label), hintEl = make('p', {class: 'hint'}, hint), problem = make('p', {class: 'problem'});
  let box;
  if (check) {
    labelEl.className = 'check';
    labelEl.append(input, make('span', {}, label));
    box = make('div', {class: 'field'}, labelEl, hintEl, problem);
  } else {
    box = make('div', {class: 'field'}, labelEl, input, hintEl, problem);
  }
  const part = {box, input, hint: hintEl, problem, setId(id) {
    input.id = id; if (!check) labelEl.htmlFor = id;
    hintEl.id = id + '-hint'; problem.id = id + '-problem';
    input.setAttribute('aria-describedby', `${id}-hint ${id}-problem`);
  }};
  return part;
}
const textInput = (numeric, placeholder = '') => make('input', {type: 'text', autocomplete: 'off', spellcheck: false,
  autocapitalize: 'off', placeholder, ...(numeric ? {inputMode: 'decimal'} : {})});
const passwordInput = () => make('input', {type: 'password', autocomplete: 'new-password'});
const selectInput = options => make('select', {}, ...options.map(([value, text]) => make('option', {value: String(value)}, text)));

// A number typed by a person: decimal comma accepted. NaN when it is not one.
const number = text => (/^[-+]?(\d+([.,]\d*)?|[.,]\d+)$/.test(text) ? Number(text.replace(',', '.')) : NaN);

export function createSettingsForm(root) {
  let loaded = null;
  const scalars = [];          // {path, kind, flag, part, clear, values}; values: what a tick box stores for off and on
  const networks = [], channels = [];  // rows as shown
  let sent = {networks: [], channels: []};  // rows in the order last put into a document
  const lists = {};

  // ---- building ----------------------------------------------------------------------------
  function scalar([path, label, kind, o]) {
    let part, clear = null;
    if (kind === 'bool') part = control(make('input', {type: 'checkbox'}), label, {check: true, hint: o.note || ''});
    else if (kind === 'select') part = control(selectInput(o.options), label, {hint: o.hint});
    else if (kind === 'secret') {
      part = control(passwordInput(), label, {hint: o.hint});
      part.state = make('p', {class: 'hint'});
      clear = make('input', {type: 'checkbox', id: path + '.clear'});
      part.clearBox = make('label', {class: 'check'}, clear, make('span', {}, o.remove));
      part.box.insertBefore(part.state, part.hint);
      part.box.append(part.clearBox);
      clear.onchange = () => { part.input.disabled = clear.checked; if (clear.checked) part.input.value = ''; };
    } else part = control(textInput(!o.signed && kind !== 'text' && kind !== 'types', o.placeholder), label, {hint: o.hint});
    part.setId(path);
    if (kind === 'secret') { part.state.id = path + '-state'; part.input.setAttribute('aria-describedby', `${path}-state ${path}-hint ${path}-problem`); }
    scalars.push({path, kind, flag: o.flag, part, clear, values: o.values || [false, true]});
    return part.box;
  }
  const grid = fields => make('div', {class: 'fields'}, ...fields.map(scalar));

  function group(title, note, ...content) {
    return make('fieldset', {}, make('legend', {}, title), note ? make('p', {class: 'hint'}, note) : '', ...content);
  }
  function folded(title, note, ...content) {
    return make('details', {class: 'group'}, make('summary', {}, title),
      make('div', {role: 'group', 'aria-label': title}, note ? make('p', {class: 'hint'}, note) : '', ...content));
  }

  function list(key, addText, problemId) {
    const rows = make('div', {id: key + '-rows'}), add = make('button', {type: 'button', id: 'add-' + key}, addText),
      problem = make('p', {class: 'problem', id: problemId});
    add.setAttribute('aria-describedby', problemId);
    lists[key] = {rows, add, problem};
    return make('div', {class: 'field'}, rows, make('div', {class: 'actions'}, add), problem);
  }

  function rowShell(what, remove) {
    const title = make('h3'), button = make('button', {type: 'button'}, 'Remove');
    button.onclick = remove;
    const box = make('div', {class: 'network', role: 'group'}, make('div', {class: 'network-head'}, title, button));
    return {box, name(n) { title.textContent = `${what} ${n}`; box.setAttribute('aria-label', `${what} ${n}`); button.setAttribute('aria-label', `Remove ${what.toLowerCase()} ${n}`); }};
  }

  function renumber() {
    networks.forEach((r, i) => {
      r.shell.name(i + 1);
      r.ssid.setId(`net${i}.ssid`); r.password.setId(`net${i}.password`); r.clear.id = `net${i}.clear`;
    });
    channels.forEach((r, i) => {
      r.shell.name(i + 1);
      r.freq.setId(`ch${i}.freq`); r.type.setId(`ch${i}.type`); r.name.setId(`ch${i}.name`); r.active.setId(`ch${i}.active`);
    });
    lists.networks.add.disabled = networks.length >= MAX_NETWORKS;
    lists.channels.add.disabled = channels.length >= MAX_CHANNELS;
  }
  function removeRow(rows, row, key) {
    rows.splice(rows.indexOf(row), 1); row.shell.box.remove(); renumber(); lists[key].add.focus();
  }

  // `stored`: the entry as the receiver has it ({ssid, password_set}), or null for a new row.
  function networkRow(stored) {
    const row = {stored: stored ? stored.ssid : '', passwordSet: !!(stored && stored.password_set)};
    row.shell = rowShell('Network', () => removeRow(networks, row, 'networks'));
    row.ssid = control(textInput(false), 'Network name (SSID)', {hint: '1 to 32 bytes.'});
    row.password = control(passwordInput(), 'Password');
    row.clear = make('input', {type: 'checkbox'});
    row.clearBox = make('label', {class: 'check'}, row.clear, make('span', {}, 'Remove the stored password: the network is open'));
    row.password.box.append(row.clearBox);
    row.ssid.input.value = row.stored;
    // A password belongs to its network name: a renamed row does not inherit the stored one.
    row.kept = () => row.passwordSet && row.ssid.input.value.trim() === row.stored;
    const state = () => {
      row.password.hint.textContent = row.kept() ? 'A password is stored. Leave this empty to keep it.' : '8 to 63 characters. Empty for an open network.';
      row.clearBox.hidden = !row.kept();
      if (!row.kept()) row.clear.checked = false;
      row.password.input.disabled = row.clear.checked;
    };
    row.ssid.input.addEventListener('input', state);
    row.clear.onchange = () => { if (row.clear.checked) row.password.input.value = ''; state(); };
    state();
    row.shell.box.append(make('div', {class: 'fields'}, row.ssid.box, row.password.box));
    networks.push(row); lists.networks.rows.append(row.shell.box);
    return row;
  }

  function channelRow(stored) {
    const row = {};
    row.shell = rowShell('Channel', () => removeRow(channels, row, 'channels'));
    row.freq = control(textInput(true, '403.500'), 'Frequency, MHz', {hint: '395 to 410.'});
    row.type = control(selectInput(SONDE_TYPES), 'Sonde type');
    row.name = control(textInput(false), 'Launch site or note', {hint: 'At most 16 bytes.'});
    row.active = control(make('input', {type: 'checkbox'}), 'Scan this channel', {check: true});
    row.freq.input.value = stored ? mhz(stored.freq_hz) : '';
    row.type.input.value = stored ? stored.type : 'RS41';
    row.name.input.value = stored ? stored.name || '' : '';
    row.active.input.checked = stored ? stored.active !== false : true;
    row.shell.box.append(make('div', {class: 'fields narrow'}, row.freq.box, row.type.box, row.name.box, row.active.box));
    channels.push(row); lists.channels.rows.append(row.shell.box);
    return row;
  }

  const bandwidths = make('div', {}, ...FAMILIES.map(([key, name]) => make('div', {class: 'fields narrow'},
    scalar([`radio.bandwidth.${key}.rx_hz`, `${name} receive filter, Hz`, 'int', {}]),
    scalar([`radio.bandwidth.${key}.afc_hz`, `${name} AFC filter, Hz`, 'int', {}]))));

  // Only the settings of the chosen way of finding are shown.
  const findImport = grid(FIND_IMPORT), findSweep = grid(FIND_SWEEP);
  function showFinding() {
    const sweep = scalars.find(f => f.path === 'scan.mode').part.input.value === 'sweep';
    findImport.hidden = sweep; findSweep.hidden = !sweep;
  }
  const boardType = scalar(['board.type', 'Board type', 'select', {options: BOARD_TYPES}]);
  const boardTypeInput = scalars.find(f => f.path === 'board.type').part.input;
  const boardPins = group('Custom pins', 'Use GPIO numbers. Enter -1 for an unused pin. Radio SCK, MISO, MOSI and CS are required.', grid(BOARD_PINS));
  function showBoardPins() { boardPins.hidden = boardTypeInput.value !== 'custom'; }

  root.replaceChildren(
    group('Station', '', grid(STATION)),
    group('Board', 'Used after a restart.', boardType, boardPins),
    group('Wi-Fi networks', 'The receiver joins the strongest of these that is in range. Up to nine. Changes are used after a restart.',
      list('networks', 'Add a network', 'networks-problem')),
    group('Receiver\'s own network', 'Used after a restart.', grid(ACCESS_POINT)),
    group('MQTT', 'The connection to the broker is not encrypted. Use a broker on your own network or one you trust. Changes are used after a restart.', grid(MQTT)),
    group('Outputs', 'Used after a restart.', grid(OUTPUTS)),
    group('Frequencies', 'The channels the receiver scans, with the sonde type expected on each. Up to 24. A row with an empty frequency is left out. A new list is taken into use at once.',
      list('channels', 'Add a channel', 'channels-problem')),
    group('Finding sondes', 'Takes effect at once.', grid(FIND), findImport, findSweep, grid(ORBITS)),
    group('Locking on a sonde', 'Takes effect at once.', grid(SCAN)),
    group('Landing prediction', 'Takes effect at once.', grid(PREDICTION)),
    group('Web pages', '', grid(ACCESS)),
    group('Firmware updates', 'Takes effect at once.', grid(UPDATE)),
    folded('Radio', 'Used after a restart. The filter widths are 2600 to 250000 Hz; the radio uses the nearest width it has.', grid(RADIO), bandwidths),
    folded('Spectrum', 'Takes effect at once.', grid(SPECTRUM)),
    folded('Display and history', 'Stored in the receiver; firmware 0.2 does not use these yet.', grid(DISPLAY)));

  scalars.find(f => f.path === 'scan.mode').part.input.addEventListener('change', showFinding);
  boardTypeInput.addEventListener('change', showBoardPins);
  lists.networks.add.onclick = () => { const row = networkRow(null); renumber(); row.ssid.input.focus(); };
  lists.channels.add.onclick = () => { const row = channelRow(null); renumber(); row.freq.input.focus(); };

  // ---- problems ----------------------------------------------------------------------------
  function clearProblem(input) {
    input.removeAttribute('aria-invalid');
    for (const id of (input.getAttribute('aria-describedby') || '').split(' ')) {
      if (id.endsWith('-problem')) { const note = document.getElementById(id); if (note) note.textContent = ''; }
    }
  }
  function clearProblems() {
    for (const input of root.querySelectorAll('[aria-invalid]')) clearProblem(input);
    for (const note of root.querySelectorAll('.problem')) note.textContent = '';
  }
  function setProblem(input, text) {
    const id = (input.getAttribute('aria-describedby') || '').split(' ').find(i => i.endsWith('-problem'));
    const note = id && document.getElementById(id);
    if (note) note.textContent = text;
    input.setAttribute('aria-invalid', 'true');
    const fold = input.closest('details');
    if (fold) fold.open = true;
  }
  root.addEventListener('input', e => { if (e.target.getAttribute('aria-invalid')) clearProblem(e.target); });
  root.addEventListener('change', e => { if (e.target.getAttribute('aria-invalid')) clearProblem(e.target); });

  // The control a settings path of the receiver's answer belongs to, or null.
  function locate(path) {
    let m;
    if ((m = /^wifi\.networks\[(\d+)\](?:\.(ssid|password))?$/.exec(path))) {
      const row = sent.networks[Number(m[1])];
      return row ? row[m[2] || 'ssid'].input : lists.networks.add;
    }
    if ((m = /^channels\[(\d+)\](?:\.(freq_hz|type|name|active))?$/.exec(path))) {
      const row = sent.channels[Number(m[1])];
      return row ? row[{freq_hz: 'freq'}[m[2]] || m[2] || 'freq'].input : lists.channels.add;
    }
    if (path === 'wifi.networks') return lists.networks.add;
    if (path === 'channels') return lists.channels.add;
    if (path === 'station') path = 'station.lat';            // "lat and lon go together"
    if (path === 'mqtt') path = 'mqtt.host';                  // "enabled needs host and prefix"
    if (/^radio\.bandwidth\.\w+$/.test(path)) path += '.rx_hz';  // either width of that family
    const found = scalars.find(f => f.path === path);
    return found ? found.part.input : null;
  }

  // ---- values ------------------------------------------------------------------------------
  function load(config) {
    loaded = config;
    clearProblems();
    for (const f of scalars) {
      const value = at(config, f.path), input = f.part.input;
      if (f.kind === 'bool') input.checked = value === f.values[1];
      else if (f.kind === 'select') input.value = String(value ?? 0);
      else if (f.kind === 'secret') {
        const stored = !!at(config, f.flag);
        input.value = ''; input.disabled = false; f.clear.checked = false;
        f.part.state.textContent = stored ? 'Set. The receiver does not show it. Leave this empty to keep it.' : 'Not set.';
        f.part.clearBox.hidden = !stored;
      } else if (f.kind === 'types') input.value = (value || []).join(', ');
      else input.value = shown(value);
    }
    showFinding();
    showBoardPins();
    networks.length = 0; channels.length = 0;
    lists.networks.rows.replaceChildren(); lists.channels.rows.replaceChildren();
    for (const n of config.wifi?.networks || []) networkRow(n);
    for (const c of config.channels || []) channelRow(c);
    renumber();
    sent = {networks: [...networks], channels: [...channels]};
  }

  // What differs from the receiver's document, as a partial document for PUT.
  // problems: [[input, text]] for values that cannot be put into a document at all.
  function collect() {
    const patch = {}, problems = [];
    for (const f of scalars) {
      if (f.path.startsWith('board.pins.') && boardPins.hidden) continue;
      const old = at(loaded, f.path), input = f.part.input;
      if (f.kind === 'bool') { if (input.checked !== (old === f.values[1])) put(patch, f.path, f.values[+input.checked]); continue; }
      if (f.kind === 'select') { if (old !== undefined && input.value !== String(old)) put(patch, f.path, typeof old === 'number' ? Number(input.value) : input.value); continue; }
      if (f.kind === 'secret') {
        if (input.value) put(patch, f.path, input.value); else if (f.clear.checked) put(patch, f.path, '');
        continue;
      }
      const text = input.value.trim();
      if (f.kind === 'types') {
        const list = text.split(/[\s,]+/).filter(Boolean).map(t => t.toUpperCase());
        if (list.join() !== (old || []).join()) put(patch, f.path, list);
        continue;
      }
      if (text === shown(old)) continue;
      if (f.kind === 'text') { put(patch, f.path, text); continue; }
      if (text === '' && f.kind === 'float?') { put(patch, f.path, null); continue; }
      const n = number(text);
      if (text === '') problems.push([input, 'A number is needed here.']);
      else if (!Number.isFinite(n)) problems.push([input, 'This is not a number.']);
      else if (f.kind === 'int' && !Number.isInteger(n)) problems.push([input, 'A whole number is needed here.']);
      else put(patch, f.path, n);
    }

    const netRows = [], netList = [];
    for (const row of networks) {
      const ssid = row.ssid.input.value.trim(), password = row.password.input.value;
      if (!ssid) { if (password) problems.push([row.ssid.input, 'Give the name of this network, or remove the row.']); continue; }
      const entry = {ssid};
      if (password) entry.password = password;
      else if (row.clear.checked || ssid !== row.stored) entry.password = '';  // removed, or a new or renamed network
      netRows.push(row); netList.push(entry);
    }
    const before = (loaded.wifi?.networks || []).map(n => n.ssid);
    if (netList.some(n => 'password' in n) || JSON.stringify(netList.map(n => n.ssid)) !== JSON.stringify(before))
      put(patch, 'wifi.networks', netList);

    const chRows = [], chList = [];
    for (const row of channels) {
      const text = row.freq.input.value.trim();
      if (!text) continue;
      const f = number(text);
      if (!Number.isFinite(f)) { problems.push([row.freq.input, 'Give the frequency in MHz, for example 403.500.']); continue; }
      chRows.push(row);
      chList.push({freq_hz: Math.round(f * 1e6), type: row.type.input.value, active: row.active.input.checked, name: row.name.input.value.trim()});
    }
    const chBefore = (loaded.channels || []).map(c => ({freq_hz: c.freq_hz, type: c.type, active: c.active !== false, name: c.name || ''}));
    if (JSON.stringify(chList) !== JSON.stringify(chBefore)) patch.channels = chList;

    return {patch, problems, rows: {networks: netRows, channels: chRows}};
  }

  return {
    load, collect, locate, setProblem, clearProblems,
    // Call when `patch` of collect() goes to the receiver: its answer counts rows as sent.
    sending(rows) { sent = rows; },
    labelOf(input) { return input.labels?.[0]?.textContent.trim() || input.textContent.trim(); },
  };
}
