// Setup: the way to every settings page, and how the receiver is doing.
import { applyTheme, storedTheme } from '../theme.js';
import { subscribe, getStore, sondeList } from '../live.js';
import { coords } from '../hunt-model.js';
import { known, esc, mhz, num, span, fillLines, setText } from '../ui.js';

const CHEVRON = '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="m9.5 5.5 6.5 6.5-6.5 6.5"/></svg>';

const MQTT = {
  disabled: 'Off',
  connecting: 'Connecting…',
  connected: 'Connected to broker',
  auth_failed: 'The broker rejected the user name or password',
  unreachable: 'The broker cannot be reached',
};

const APP = { waiting: 'Waiting for the app', connected: 'Connected', failed: 'Not running, no memory' };
const APRS = { off: 'Off', waiting: 'Waiting for a connection', connected: 'Connected', rejected: 'The server refused the call sign or passcode', failed: 'Connection failed' };
const SD = { no_card: 'No card', failed: 'Writing fails' };
const ORBITS = { waiting: 'Not loaded yet', failed: 'Loading failed, tried again in 10 minutes' };

const MENU = [
  ['qrg', 'Frequencies', () => 'The channels the receiver listens to'],
  ['wifi', 'Wi-Fi', (st) => (st ? wifiText(st.network.wifi) : 'Own access point and known networks')],
  ['config', 'Settings', () => 'Position, scanning, landing prediction, outputs, write token'],
  ['firmware', 'Firmware and restart', (st) => (st ? `Version ${st.device.version}` : 'Update over Wi-Fi')],
  ['files', 'Files', () => 'Browse the SD card'],
];

function wifiText(w) {
  if (w.mode === 'off') return 'Off';
  const name = w.ssid || 'no network';
  return `${w.mode === 'ap' ? `Own access point ${name}` : `Connected to ${name}`}${known(w.rssi) ? `, ${num(w.rssi)} dBm` : ''}`;
}

function uptime(sec) {
  if (!known(sec)) return 'unknown';
  const [d, h, m] = [Math.floor(sec / 86400), Math.floor((sec % 86400) / 3600), Math.floor((sec % 3600) / 60)];
  return `${d ? `${d} d ` : ''}${d || h ? `${h} h ` : ''}${m} min`;
}

/** Charge and time are estimates of the receiver. */
function battery(b) {
  if (!b.present) return b.external ? 'None, runs on USB' : 'None';
  const current = known(b.ma) && b.ma !== 0 ? `${num(Math.abs(b.ma))} mA` : '';
  const how = b.charging ? ['charging', current && `with ${current}`] : b.external ? ['on USB power'] : [current && `uses ${current}`];
  return [known(b.percent) && `About ${num(b.percent)} %`, known(b.volts) && `${num(b.volts, 2)} V`, how.filter(Boolean).join(' ')].filter(Boolean).join(', ');
}

/** Only what the user should know about: a restart by the user or by power is normal. */
const RESET = {
  crash: 'After a program error',
  watchdog: 'After the program had stopped',
  brownout: 'After the supply voltage dropped',
};

/** Unknown stays "unknown". */
function statusRows(store) {
  const { device: dev, receiver: rx, position: pos, network: net, auth, battery: bat, temperature: warm = {}, feeds = {}, prediction = {} } = store.state;
  const where = pos.source === 'none' ? 'unknown'
    : `${coords(pos)}${known(pos.alt) ? `, ${num(pos.alt)} m` : ''} (${pos.source === 'gnss' ? `GPS${known(pos.sats) ? `, ${pos.sats} satellites` : ''}` : pos.source === 'app' ? 'Android app GPS' : 'typed in Settings'})`;
  const rows = [
    ['Receiver', `${dev.name} ${dev.version}`],
    ['Board', [dev.board, dev.target, dev.radio !== 'none' && dev.radio].filter(Boolean).join(', ')],
    ['Station name', dev.station || 'not named'],
    ['Running for', uptime(dev.uptime)],
    RESET[dev.reset] && ['Last start', RESET[dev.reset]],
    bat && ['Battery', battery(bat)],
    bat && known(bat.minutesLeft) && ['Battery lasts', `about ${uptime(bat.minutesLeft * 60)} more`],
    known(warm.cpu) && ['Processor temperature', `${num(warm.cpu)} °C`],
    known(warm.power) && ['Power chip temperature', `${num(warm.power)} °C`],
    ['Radio', dev.radioOk === false ? 'did not answer at start' : known(rx.freq) ? [mhz(rx.freq), rx.type].filter(Boolean).join(', ') : 'not tuned'],
    ['Sondes heard', String(sondeList().length)],
    ['Receiver position', where],
    pos.gps && pos.gps !== 'fix' && ['GPS', pos.gps === 'searching' ? `searching${known(pos.sats) ? `, ${pos.sats} satellites` : ''}` : 'gives no data'],
    ['Wi-Fi', wifiText(net.wifi)],
    ['Address', net.wifi.ip || 'none'],
    ['MQTT', MQTT[net.mqtt.state] || net.mqtt.state],
    ['Who may change', auth.tokenRequired ? 'Those with the write token' : 'Anyone on this network'],
  ];
  if (APP[feeds.app]) rows.push(['Android app', APP[feeds.app]]);
  if (Object.hasOwn(APRS, feeds.aprs)) rows.push(['APRS', APRS[feeds.aprs]]);
  if (feeds.chasemapper === 'on') rows.push(['Chasemapper', 'Sending']);
  if (feeds.chasemapper === 'no_address') rows.push(['Chasemapper', 'The computer was not found']);
  if (feeds.sd === 'ok') rows.push(['SD card', `Logging, ${num(feeds.sdFree)} MB free`]);
  else if (SD[feeds.sd]) rows.push(['SD card', SD[feeds.sd]]);
  if (feeds.orbits === 'ok') rows.push(['RS92 orbit data', `${feeds.orbitSats} satellites, loaded ${span(feeds.orbitAge)} ago`]);
  else if (ORBITS[feeds.orbits]) rows.push(['RS92 orbit data', ORBITS[feeds.orbits]]);
  if (prediction.error) rows.push(['Prediction server', `Failed: ${prediction.error}`]);
  else if (prediction.path || prediction.winds) rows.push(['Prediction server', 'Answers']);
  if (rx.finding && rx.finding.import) rows.push(['SondeHub', rx.finding.importResult === 'ok' ? `${rx.finding.importCount} nearby, ${span(rx.finding.importAge)} ago` : rx.finding.importResult || 'not fetched yet']);
  return rows.filter(Boolean);
}

export function mountHome(root) {
  root.innerHTML = `
    <div class="page-head"><h1>Setup</h1></div>
    <nav class="menu" aria-label="Setup pages">${MENU.map(([page, name]) => `<a href="#${page}"><b>${esc(name)}</b>${CHEVRON}<span data-menu="${page}"></span></a>`).join('')}
      <a href="/live.kml" download><b>Live KML</b>${CHEVRON}<span>Live positions for Google Earth</span></a>
      <a href="#credits"><b>Credits</b>${CHEVRON}<span>Whose work this is built on</span></a>
    </nav>
    <section class="block">
      <h2>Look</h2>
      <div class="field"><label for="theme">Colours</label><select id="theme"><option value="auto">Same as this device</option><option value="light">Light</option><option value="dark">Dark</option></select></div>
    </section>
    <section class="block">
      <h2>Status</h2>
      <p id="status-wait" class="muted">Waiting for the receiver…</p>
      <dl class="lines" id="status-body"></dl>
    </section>`;

  const files = root.querySelector('[href="#files"]');
  files.style.display = 'none';
  const theme = root.querySelector('#theme');
  theme.value = storedTheme();
  theme.onchange = () => applyTheme(theme.value);

  function render() {
    const store = getStore();
    for (const [page, , summary] of MENU) setText(root.querySelector(`[data-menu="${page}"]`), summary(store.state));
    files.style.display = store.state?.feeds?.sd == null ? 'none' : '';
    root.querySelector('#status-wait').hidden = !!store.state;
    if (store.state) fillLines(root.querySelector('#status-body'), statusRows(store));
  }
  const unsubscribe = subscribe((store, what) => { if (what !== 'spectrum' && what !== 'ping') render(); });
  render();
  return unsubscribe;
}
