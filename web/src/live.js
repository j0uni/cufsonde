// One shared live connection (GET /api/events, Server-Sent Events) for every panel.
// The store holds the last `state` document, the latest frame per sonde serial, the receiver
// position and the last spectrum sweep. Unknown values stay null; nothing is defaulted to 0.

import { validPoint, positionFresh, minuteTrail, rad } from './hunt-model.js';
import { groundSpeed, FALL_MOST } from './predict.js';

const store = {
  connected: false,
  /** The page was out of sight and let its stream go; true until the first event after that. */
  paused: false,
  state: null,
  /** @type {Map<string, object>} */
  sondes: new Map(),
  spectrum: null,
  /** Where the receiver's own GPS has been during the last minute. */
  ownTrail: [],
  /** Per serial, what a landing estimate needs: `rows` of wind by height, `v0` of its fall.
   *  @type {Map<string, {rows: Map<number, [number, number, number]>, v0: number | null}>} */
  winds: new Map(),
};

const listeners = new Set();
let source = null;
let lastHeard = 0;      /* any event, or the start of a connection attempt */
let hiddenTimer = null;

/* The receiver sends something at least every 5 s. A receiver without power closes nothing, so
 * silence is the only sign of it. */
const SILENCE_MS = 13000;
/* A page nobody sees gives its stream back: the receiver has four. */
const HIDDEN_MS = 60000;

function notify(what) {
  for (const fn of [...listeners]) fn(store, what);
}

/* As firmware/main/state_hub.cpp: one row for every 500 m the sonde has been through. */
const WIND_STEP = 500;

/** What this frame tells about the wind and the fall. */
function noteWind(s) {
  let w = store.winds.get(s.ser);
  if (!w) store.winds.set(s.ser, (w = { rows: new Map(), v0: null }));
  for (const row of s.winds || []) if (!w.rows.has(row[0])) w.rows.set(row[0], row);
  if (!positionFresh(s) || !Number.isFinite(s.alt) || s.alt < 0) return;
  if (Number.isFinite(s.hs) && Number.isFinite(s.dir)) {
    const mid = (Math.floor(s.alt / WIND_STEP) + 0.5) * WIND_STEP;
    w.rows.set(mid, [mid, s.hs * Math.sin(s.dir * rad), s.hs * Math.cos(s.dir * rad)]);
  }
  /* The speed swings from frame to frame under a parachute: a slow mean of it. */
  if (!(s.vs < -0.5)) { w.v0 = null; return; }
  const v = groundSpeed(s.vs, s.alt);
  if (v > FALL_MOST) return;
  w.v0 = w.v0 == null ? v : w.v0 + (v - w.v0) * 0.1;
}

/** Remember when a frame arrived so ages keep counting between events. */
function stamp(s) {
  const now = Date.now();
  s._rxAt = Number.isFinite(s.age) ? now - s.age * 1000 : null;
  s._posAt = Number.isFinite(s.posAge) ? now - s.posAge * 1000 : null;
  return s;
}

function applyState(doc) {
  const reboot = store.state && doc.device && store.state.device && doc.device.bootId !== store.state.device.bootId;
  if (reboot) {
    store.sondes.clear();
    store.spectrum = null;
    store.ownTrail = [];
    store.winds.clear();
  }
  store.state = doc;
  if (doc.prediction) doc.prediction._at = Date.now();
  noteOwn();
  if (doc.receiver) doc.receiver._at = Date.now();
  for (const s of doc.sondes || []) {
    if (!s || !s.ser) continue;
    /* The state gives the details of the latest sonde only; keep what its own events told. */
    const old = store.sondes.get(s.ser);
    if (old && s.gnss === undefined) Object.assign(s, { gnss: old.gnss, rs41: old.rs41, humidityTemp: old.humidityTemp });
    store.sondes.set(s.ser, stamp(s));
    noteWind(s);
  }
}

/** Keep the latest sweep with the time it was made. */
export function setSpectrum(sp) {
  sp._at = Date.now() - (Number.isFinite(sp.age) ? sp.age * 1000 : 0);
  store.spectrum = sp;
}

function open() {
  if (source || typeof EventSource === 'undefined') return;
  lastHeard = Date.now();
  source = new EventSource('/api/events');
  source.onopen = () => {
    store.connected = true;
    notify('connection');
  };
  source.onerror = () => {
    /* EventSource retries by itself; a fresh `state` follows every reconnect. */
    store.connected = false;
    notify('connection');
    /* Refused (503: too many streams) has no retry of its own; watch() opens a new one. */
  };
  const on = (name, fn) => source.addEventListener(name, (ev) => {
    let data;
    try { data = JSON.parse(ev.data); } catch { return; }
    lastHeard = Date.now();
    store.connected = true;
    store.paused = false;
    fn(data);
    notify(name);
  });
  on('state', applyState);
  on('receiver', (rx) => { rx._at = Date.now(); if (store.state) store.state.receiver = rx; });
  on('ping', () => {});
  on('sonde', (s) => { if (s && s.ser) { store.sondes.set(s.ser, stamp(s)); noteWind(s); } });
  on('position', (p) => { if (store.state) { store.state.position = p; noteOwn(); } });
  on('spectrum', setSpectrum);
}

function close() {
  if (source) source.close();
  source = null;
  store.connected = false;
}

function watch() {
  if (store.paused || Date.now() - lastHeard < SILENCE_MS) return;
  close();
  notify('connection');
  open();
}

function onVisibility() {
  clearTimeout(hiddenTimer);
  if (document.hidden) {
    hiddenTimer = setTimeout(() => { store.paused = true; close(); notify('connection'); }, HIDDEN_MS);
  } else if (!source) {
    open();
  }
}

let started = false;
function start() {
  if (started) return;
  started = true;
  open();
  setInterval(watch, 1000);
  document.addEventListener('visibilitychange', onVisibility);
}

/**
 * @param {(store: typeof store, what: string) => void} fn called after every change;
 *   `what` is 'state', 'receiver', 'sonde', 'position', 'spectrum', 'ping' or
 *   'connection'.
 * @returns {() => void} unsubscribe
 */
export function subscribe(fn) {
  listeners.add(fn);
  start();
  return () => listeners.delete(fn);
}

export function getStore() {
  return store;
}

/** Seconds since the last frame of this sonde, counted locally; null when unknown. */
export function ageOf(s) {
  return s && s._rxAt != null ? Math.max(0, (Date.now() - s._rxAt) / 1000) : null;
}

/** Seconds without a frame after which a sonde counts as lost. */
const LOST_SEC = 30;

export function isLost(s) {
  const age = ageOf(s);
  return age == null || age > LOST_SEC;
}

/** Seconds until a lock made by hand ends; null when there is none or it has no end. */
export const lockLeft = (rx) => (rx && rx.lock === 'manual' && Number.isFinite(rx.lockLeft) ? Math.max(0, rx.lockLeft - (Date.now() - rx._at) / 1000) : null);

/** The receiver was locked by hand to the frequency of this sonde. */
export const lockedTo = (rx, s) => !!rx && rx.mode === 'receive' && rx.lock === 'manual' && Math.abs(rx.freq - s.freq) < 0.0005;

/** Seconds since the shown position was received; null when there is none. */
export function positionAge(s) {
  return s && s._posAt != null ? Math.max(0, (Date.now() - s._posAt) / 1000) : null;
}

/** Frames still come but the position in them stopped: the shown one is older than the signal. */
export function positionLags(s) {
  const pos = positionAge(s);
  return pos != null && pos - (ageOf(s) ?? 0) > 5;
}

/** True while the shown position is where the sonde is now. */
export const positionCurrent = (s) => positionAge(s) != null && !isLost(s) && !positionLags(s);

/** Sondes sorted newest first. */
export function sondeList() {
  return [...store.sondes.values()].sort((a, b) => (ageOf(a) ?? 1e9) - (ageOf(b) ?? 1e9));
}

/**
 * Receiver position from the state document, or null. A GPS fix moves; a configured position is
 * labelled as such. Source "none" (null coordinates) is no position at all.
 */
export function receiverPosition() {
  const pos = store.state && store.state.position;
  if (!pos || pos.source === 'none' || !validPoint(pos)) return null;
  const gnss = pos.source === 'gnss';
  const app = pos.source === 'app';
  const moving = gnss || app;
  return {
    lat: pos.lat, lon: pos.lon, moving, heading: moving ? pos.dir : null,
    speed: moving ? pos.hs : null, sats: gnss ? pos.sats : null, age: moving ? pos.age : null,
    source: gnss ? 'Receiver GPS' : app ? 'Android app GPS' : 'Receiver configured position',
  };
}

/** Keeps the line of the receiver's last minute, whichever page is open. */
function noteOwn() {
  const own = receiverPosition();
  store.ownTrail = minuteTrail(store.ownTrail, own && own.moving && !own.age ? own : null);
}

const PHONE_GPS_HELPER = 'https://cuf.fi/cufsonde/locate.html';
const helperOrigin = new URL(PHONE_GPS_HELPER).origin;
let phoneGps = { active: false, note: '', fix: null, trail: [] };
let popup = null;
let closeTimer = null;
let phoneWatch = null;

export const phoneGpsState = () => phoneGps;
export function phonePosition() {
  const fix = phoneGps.fix;
  return fix ? { ...fix, age: (Date.now() - fix.at) / 1000 } : null;
}

function stopPhoneGps(note = '', close = true) {
  if (phoneWatch !== null) navigator.geolocation.clearWatch(phoneWatch);
  if (close && popup && !popup.closed) popup.close();
  clearInterval(closeTimer);
  window.removeEventListener('message', phoneMessage);
  window.removeEventListener('pagehide', hidePhoneGps);
  popup = closeTimer = phoneWatch = null;
  phoneGps = { active: false, note, fix: null, trail: [] };
  notify('phone');
}

function hidePhoneGps() { stopPhoneGps(); }

function takePhoneFix(data) {
  const { lat, lon, alt, heading, speed, accuracy } = data;
  const number = (value, min, max = Infinity) => Number.isFinite(value) && value >= min && value <= max;
  if (!validPoint({ lat, lon }) || !number(accuracy, 0) ||
      (alt !== null && !Number.isFinite(alt)) ||
      (heading !== null && (!number(heading, 0) || heading >= 360)) ||
      (speed !== null && !number(speed, 0))) return;
  const fix = { lat, lon, alt, heading, speed, accuracy, at: Date.now(), source: 'Phone GPS', moving: true };
  phoneGps = { active: true, note: '', fix, trail: minuteTrail(phoneGps.trail, fix) };
  notify('phone');
}

function phoneMessage(event) {
  if (!popup || event.source !== popup || event.origin !== helperOrigin) return;
  const data = event.data;
  if (!data || data.type !== 'cuf-phone-gps') return;
  if (data.error === 'denied') stopPhoneGps('Location permission was denied.');
  else if (data.error === 'unavailable') phoneGap();
  else if (data.error === 'unsupported') stopPhoneGps('This browser could not get a position.');
  else if (data.error === 'stopped') stopPhoneGps();
  else takePhoneFix(data);
}

/* A lost fix is normal in the field: the watch goes on and the next fix clears the note. */
function phoneGap() {
  phoneGps = { ...phoneGps, note: 'The phone gives no position now. Still trying.' };
  notify('phone');
}

export function togglePhoneGps() {
  if (phoneGps.active) { stopPhoneGps(); return; }
  phoneGps = { active: true, note: 'Waiting for the phone position.', fix: null, trail: [] };
  window.addEventListener('pagehide', hidePhoneGps);
  if (window.isSecureContext && navigator.geolocation) {
    phoneWatch = navigator.geolocation.watchPosition(({ coords: c }) => {
      if (phoneWatch === null) return;
      takePhoneFix({ lat: c.latitude, lon: c.longitude, accuracy: c.accuracy,
        alt: c.altitude ?? null, speed: c.speed ?? null, heading: Number.isFinite(c.heading) ? c.heading : null });
    }, (error) => {
      if (phoneWatch === null) return;
      if (error.code === 1) stopPhoneGps('Location permission was denied.');
      else phoneGap();
    }, { enableHighAccuracy: true, maximumAge: 1000, timeout: 15000 });
  } else if (location.protocol === 'http:') {
    const url = new URL(PHONE_GPS_HELPER);
    url.hash = encodeURIComponent(location.origin);
    window.addEventListener('message', phoneMessage);
    try {
      popup = window.open(url.href, '_blank', 'popup,width=420,height=380');
    } catch {
      popup = null;
    }
    if (!popup) { stopPhoneGps('The phone GPS window was blocked.'); return; }
    phoneGps.note = 'Tap Share position in the phone GPS window.';
    closeTimer = setInterval(() => {
      if (popup?.closed) stopPhoneGps('The phone GPS window was closed.', false);
    }, 500);
  } else {
    stopPhoneGps('This browser could not get a position.');
    return;
  }
  notify('phone');
}
