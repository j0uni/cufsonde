import { mountHunt } from './panels/hunt.js';
import { mountFiles } from './panels/files.js';
import { mountHome } from './panels/home.js';
import { mountDecoder } from './panels/decoder.js';
import { mountSonde } from './panels/sonde.js';
import { mountQrg } from './panels/qrg.js';
import { mountWifi } from './panels/wifi.js';
import { mountControl } from './panels/control.js';
import { mountConfig } from './panels/config.js';
import { mountMap } from './panels/map.js';
import { mountFirmware } from './panels/firmware.js';
import { mountCredits } from './panels/credits.js';
import { subscribe, getStore, lockLeft } from './live.js';
import { control, toast } from './api.js';
import { applyTheme } from './theme.js';
import { known, mhz, setText, span } from './ui.js';
import './style.css';   /* last: it restyles Leaflet's own sheet */

applyTheme();

const $ = (id) => document.getElementById(id);

/** name: [mount, page title, tab]. */
const PAGES = {
  decoder: [mountDecoder, 'Sondes', 'decoder'],
  sonde: [mountSonde, 'Sonde', 'decoder'],
  hunt: [mountHunt, 'Hunt', 'hunt'],
  map: [mountMap, 'Map', 'map'],
  control: [mountControl, 'Receiver', 'control'],
  home: [mountHome, 'Setup', 'home'],
  files: [mountFiles, 'Files', 'home'],
  qrg: [mountQrg, 'Frequencies', 'home'],
  wifi: [mountWifi, 'Wi-Fi', 'home'],
  config: [mountConfig, 'Settings', 'home'],
  firmware: [mountFirmware, 'Firmware', 'home'],
  credits: [mountCredits, 'Credits', 'home'],
};

// ---- save bar: only there when a form has something to say ----------------------------------

let saveAction = null;
let unsaved = false;
let barTimer = null;

const ctx = {
  /**
   * @param {null|{dirty?: boolean, status?: string, cls?: string, restart?: boolean, onSave: Function}} opts
   *   null when the form goes away. `restart`: the saved values wait for a restart.
   */
  setSaveBar(opts) {
    clearTimeout(barTimer);
    const { dirty = false, status = '', cls = '', restart = false, onSave = null } = opts || {};
    unsaved = dirty;
    saveAction = onSave;
    $('savebar').hidden = !dirty && !status;
    $('bar-save').disabled = !dirty;
    $('bar-save').hidden = !dirty && restart;
    const line = $('bar-right');
    line.className = `savebar-status ${cls}`;
    line.textContent = status;
    if (restart) {
      const link = document.createElement('a');
      link.href = '#firmware/restart';
      link.textContent = 'Restart now';
      line.append(' ', link);
    } else if (status && cls === 'ok') {
      barTimer = setTimeout(() => { $('savebar').hidden = true; }, 4000);
    }
  },
};

$('bar-save').onclick = () => { if (saveAction) saveAction(); };
window.addEventListener('beforeunload', (e) => { if (unsaved) e.preventDefault(); });

// ---- radio band: what the radio does now, and the one thing to do about it ------------------

const LOCK = { label: 'Lock', href: '#control' };   /* the frequencies to choose from are there */
const SCAN = { label: 'Scan', cmd: 'scan' };
const BOARD = { label: 'Choose board', href: '#config/board' };

/** `say` is what a screen reader hears: the state without the frequency, which changes all the time. */
function bandOf(store) {
  const st = store.state;
  if (!store.connected) {
    return st && !store.paused
      ? { state: 'lost', lamp: 'off', title: 'Connection lost', sub: 'Trying again. The values below are old.' }
      : { state: 'wait', lamp: 'wait', title: 'Connecting…', sub: '' };
  }
  if (!st) return { state: 'wait', lamp: 'wait', title: 'Connecting…', sub: '' };
  const rx = st.receiver;
  const freq = mhz(rx.freq);
  const channel = known(rx.channel) && `channel ${rx.channel}`;
  const rest = (...parts) => parts.filter(Boolean).join(', ');
  if (rx.lock === 'auto') return { state: 'lock', title: rx.lockSer ? `Locked on ${rx.lockSer}` : 'Locked on a sonde', sub: rest(freq, rx.type, channel), action: SCAN };
  if (rx.mode === 'scan') return { state: 'scan', title: `Scanning ${freq}`, say: 'Scanning', sub: rest('No sonde locked', rx.type, channel), action: location.hash === LOCK.href ? null : LOCK };
  if (rx.mode === 'receive') return { state: 'hold', title: `Locked to ${freq}`, sub: rest(rx.type, lockLeft(rx) === null ? 'until you scan' : `${span(lockLeft(rx) + 59)} left`), action: SCAN };
  if (rx.mode === 'spectrum') return { state: 'sweep', title: 'Measuring the spectrum', sub: 'No sonde is decoded meanwhile', action: SCAN };
  if (st.device.radioOk === false && !st.device.board) return { state: 'idle', title: 'Not receiving', sub: 'The board was not recognised', action: BOARD };
  return { state: 'idle', title: 'Not receiving', sub: st.device.radioOk === false ? 'The radio chip did not answer at start' : 'No frequency to listen to' };
}

let bandAction = null;

function paintBand() {
  const { state, title, sub, action, say = title, lamp = 'on' } = bandOf(getStore());
  const band = $('radio');
  if (band.dataset.state !== state) band.dataset.state = state;
  const light = $('radio-lamp');
  if (light.dataset.on !== lamp) light.dataset.on = lamp;
  if (lamp !== 'on') light.getAnimations().forEach((a) => a.cancel());
  setText($('radio-title'), title);
  setText($('radio-sub'), sub);
  setText($('radio-say'), say);
  const btn = $('radio-action');
  bandAction = action || null;
  btn.hidden = !action;
  if (action) setText(btn, action.label);
}

/* The lamp flashes when something arrived from the receiver, and only then. */
let flashed = 0;
const calm = matchMedia('(prefers-reduced-motion: reduce)');
function flash() {
  const now = Date.now();
  if (calm.matches || now - flashed < 900) return;
  flashed = now;
  $('radio-lamp').animate([{ backgroundColor: '#a6ff7d' }, { backgroundColor: '#a6ff7d', offset: 0.3 }, {}], { duration: 700, easing: 'ease-out' });
}

$('radio-action').onclick = async (e) => {
  if (!bandAction) return;
  if (bandAction.href) { location.hash = bandAction.href; return; }
  const btn = e.currentTarget;
  btn.disabled = true;
  try {
    await control({ cmd: bandAction.cmd });
  } catch (err) {
    toast(err.message, 'err');
  } finally {
    btn.disabled = false;
  }
};

// ---- pages ----------------------------------------------------------------------------------

let unmount = null;
let shownHash = null;
let shownPage = null;

function route() {
  const hash = location.hash || '#decoder';
  if (hash === shownHash) return;
  if (unsaved && !confirm('Leave without saving the changes?')) {
    history.replaceState(null, '', shownHash);
    return;
  }
  const [wanted, ...rest] = hash.slice(1).split('/');
  const name = PAGES[wanted] ? wanted : 'decoder';
  const [mount, title, tab] = PAGES[name];
  if (unmount) unmount();
  unmount = null;
  ctx.setSaveBar(null);
  shownHash = hash;

  for (const key of Object.keys(PAGES)) $(`panel-${key}`).hidden = key !== name;
  const main = $('main');
  main.classList.toggle('main-fixed', name === 'map');
  main.scrollTop = 0;
  document.title = `${title}, CUFSonde`;
  document.querySelectorAll('#nav a').forEach((a) => {
    if (a.dataset.tab === tab) a.setAttribute('aria-current', 'page');
    else a.removeAttribute('aria-current');
  });

  let part = rest.join('/');
  try { part = decodeURIComponent(part); } catch { /* as typed */ }
  paintBand();
  const first = shownPage === null;
  shownPage = name;
  unmount = mount($(`panel-${name}`), ctx, part) || null;
  /* The link that was followed is gone from sight: continue from the new page's name. */
  const heading = $(`panel-${name}`).querySelector('h1');
  if (!first && heading) {
    heading.tabIndex = -1;
    heading.focus({ preventScroll: true });
  }
}

window.addEventListener('hashchange', route);
route();
setInterval(() => { if (getStore().state?.receiver.lock === 'manual') paintBand(); }, 5000);
subscribe((store, what) => {
  if (what === 'connection' || what === 'state' || what === 'receiver') paintBand();
  if (what !== 'connection') {
    if ($('radio-lamp').dataset.on !== 'on') paintBand();
    flash();
  }
});
paintBand();
