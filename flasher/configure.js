// SPDX-License-Identifier: GPL-3.0-or-later
// CUFSonde USB set-up page: the browser end of the console protocols (docs/USB-SETUP.md,
// firmware/components/net/include/cuf/net_provision.hpp).
// CUF2, the whole settings document, read and written like /api/config:
//   !CUF2?                         -> CUF2 READY max=<bytes>
//   !CUF2 GET                      -> CUF2 CONFIG <length> <crc32> <json>
//   !CUF2 PUT <length> <crc32> <json> -> CUF2 OK restart=0|1 | CUF2 ERR <code> [<path> <reason>]
// CUF1, for firmware from before CUF2 (it answers "!CUF2?" with "CUF1 ERR invalid fields"):
//   !CUF?        -> CUF1 READY new|pending|applied
//   !CUF1|...    -> CUF1 STAGED | CUF1 ERR invalid fields | CUF1 ERR storage
//   !CUF REBOOT  -> CUF1 REBOOT, then the receiver restarts and applies what was staged
// The device console also carries log lines; only text from "CUF1 " or "CUF2 " on is a reply.
import {encode, keys, validate, MAX_BACKUPS} from './provision-codec.js';
import {putLine, parseConfig, parseReply} from './cuf2-codec.js';
import {createSettingsForm} from './settings-form.js';

const $ = id => document.getElementById(id);
const form = $('settings'), link = $('link'), result = $('result'), heard = $('heard'), heardText = $('heard-text'),
  connectBtn = $('connect'), disconnectBtn = $('disconnect'), saveBtn = $('save'), rebootBtn = $('reboot'),
  backups = $('backups'), addWifi = $('add-wifi'), browser = $('browser'),
  waitingCard = $('waiting'), configForm = $('config'), outcome = $('outcome'),
  writeBtn = $('write'), rereadBtn = $('reread'), restartBtn = $('restart');
const settings = createSettingsForm($('config-fields'));

const BAUD = 115200;
const HANDSHAKE_TRIES = 6, REPLY_MS = 1500, STAGE_MS = 6000, RESTART_TRIES = 20;
// CUF2: a 4 kB line takes 0.4 s at 115200 baud; a write also waits for the flash.
const GET_MS = 4000, PUT_MS = 8000, LINE_TRIES = 3, BUSY_TRIES = 8;
const supported = window.isSecureContext && 'serial' in navigator;

let port = null, reader = null, writer = null, open = false;
let ready = false, staged = false, busy = false;
let mode = null;               // null until a receiver answered, then 'cuf1' or 'cuf2'
let maxJson = 0, haveConfig = false, restartWanted = false;  // CUF2
let waiting = null;            // {pattern, resolve} of the reply being waited for
let received = 0, lines = [];  // what came from the port since Connect, for the "no answer" case
let sentSsid = '';

function say(el, kind, ...paragraphs) {
  el.className = 'notice' + (kind ? ' ' + kind : '');
  el.replaceChildren(...paragraphs.filter(Boolean).map(t => { const p = document.createElement('p'); p.textContent = t; return p; }));
}
function paint() {
  connectBtn.disabled = !supported || !!port;
  disconnectBtn.disabled = !port;
  saveBtn.disabled = !ready || busy || mode !== 'cuf1';
  rebootBtn.disabled = !ready || !staged || busy || mode !== 'cuf1';
  waitingCard.hidden = mode !== null;
  configForm.hidden = mode !== 'cuf2';
  form.hidden = mode !== 'cuf1';
  writeBtn.disabled = !ready || busy || !haveConfig;
  rereadBtn.disabled = restartBtn.disabled = !ready || busy;
  restartBtn.classList.toggle('primary', restartWanted);
  writeBtn.classList.toggle('primary', !restartWanted);
}
const pause = ms => new Promise(r => setTimeout(r, ms));

// ---- serial line ---------------------------------------------------------------------------

async function send(text) {
  if (!writer) throw Error('not connected');
  await writer.write(new TextEncoder().encode(text));
}

// Sends `text` and resolves with the first reply matching `pattern`, or with null after `ms`,
// when the link drops or when the text cannot be written. The wait starts before the write,
// so an answer that arrives at once is not missed.
function ask(text, pattern, ms) {
  return new Promise(resolve => {
    const timer = setTimeout(() => { waiting = null; resolve(null); }, ms);
    waiting = {pattern, resolve: value => { clearTimeout(timer); waiting = null; resolve(value); }};
    send(text).catch(() => waiting?.resolve(null));
  });
}

function onLine(raw) {
  const line = raw.replace(/[\u0000-\u001f\u007f]/g, ' ').trim();
  if (!line) return;
  lines.push(line.slice(0, 160)); if (lines.length > 12) lines.shift();
  const at = line.search(/CUF[12] /);
  if (at < 0 || !waiting) return;
  const message = line.slice(at).trim();
  if (waiting.pattern.test(message)) waiting.resolve(message);
}

async function readLoop() {
  const decoder = new TextDecoder();
  let pending = '';
  try {
    while (open) {
      const {value, done} = await reader.read();
      if (done) break;
      received += value.length;
      pending += decoder.decode(value, {stream: true});
      let end;
      while ((end = pending.indexOf('\n')) >= 0) { onLine(pending.slice(0, end)); pending = pending.slice(end + 1); }
      if (pending.length > 32768) pending = '';  // room for a full CONFIG line and its framing
    }
  } catch { /* reported below */ }
  if (open) {  // the port went away without Disconnect
    await closePort();
    say(link, 'warn', 'The USB connection ended. If the receiver restarted or the cable moved, press Connect again.');
  }
}

async function closePort() {
  open = false; ready = false; staged = false; busy = false;
  if (waiting) waiting.resolve(null);
  try { if (reader) { await reader.cancel(); reader.releaseLock(); } } catch { /* already gone */ }
  try { if (writer) writer.releaseLock(); } catch { /* already gone */ }
  try { if (port) await port.close(); } catch { /* already gone */ }
  port = reader = writer = null;
  paint();
}

// Asks until the receiver answers; null when it never does.
async function hello(tries) {
  for (let i = 0; i < tries && open; i++) {
    const message = await ask('\n!CUF?\n', /^CUF1 /, REPLY_MS);
    if (message) return message;
  }
  return null;
}

function showHeard() {
  heard.hidden = !lines.length;
  heardText.textContent = lines.join('\n');
}

connectBtn.onclick = async () => {
  if (!supported || port) return;
  say(result, ''); say(outcome, '');
  heard.hidden = true;
  mode = null;
  try {
    port = await navigator.serial.requestPort();
  } catch (e) {
    port = null;
    say(link, e.name === 'NotFoundError' ? '' : 'err', e.name === 'NotFoundError'
      ? 'No port was chosen. Not connected.' : 'The browser did not give access to a serial port. Not connected.');
    return paint();
  }
  try {
    await port.open({baudRate: BAUD});
  } catch {
    port = null;
    say(link, 'err', 'The port could not be opened. Another program or browser tab is probably using it: close that and press Connect again.');
    return paint();
  }
  reader = port.readable.getReader(); writer = port.writable.getWriter();
  open = true; received = 0; lines = [];
  paint();
  readLoop();
  say(link, '', 'Port open. Waiting for the receiver to answer…');
  const message = await hello(HANDSHAKE_TRIES);
  if (!open) return;
  const state = /^CUF1 READY (new|pending|applied)$/.exec(message || '');
  if (state) {
    // Firmware from before CUF2 answers this with "CUF1 ERR invalid fields".
    let second = null;
    for (let i = 0; i < 2 && open && !second; i++) second = await ask('\n!CUF2?\n', /^(CUF2 READY max=\d+$|CUF1 ERR )/, REPLY_MS);
    if (!open) return;
    const max = /^CUF2 READY max=(\d+)$/.exec(second || '');
    ready = true; staged = state[1] === 'pending';
    if (max) {
      mode = 'cuf2'; maxJson = Number(max[1]); haveConfig = false; restartWanted = false;
      say(link, 'ok', 'Connected to a CUFSonde receiver.', staged
        ? 'Settings sent earlier by an older set-up page are stored in it and are applied at its next restart, on top of what is shown below.' : '');
      paint();
      return readSettings('The settings below were read from the receiver.');
    }
    mode = 'cuf1';
    say(link, 'ok', 'Connected to a CUFSonde receiver.', {
      new: 'It has no settings from USB set-up in use.',
      pending: 'Settings sent earlier are stored and wait for a restart. Press Restart receiver to take them into use, or send new ones.',
      applied: 'The settings from the last USB set-up are in use.'}[state[1]]);
    return paint();
  }
  showHeard();
  await closePort();
  if (message === 'CUF1 ERR storage') {
    say(link, 'err', 'A CUFSonde receiver answered, but its settings storage does not work (its answer: storage error).',
      'Install the firmware again and accept the erase option the installer offers.');
  } else if (message) {
    say(link, 'err', 'The device answered, but not in a way this page understands.',
      'Its firmware is probably newer or older than this page. Use the set-up page that belongs to the installed firmware version, or install CUFSonde again.');
  } else if (received) {
    say(link, 'err', 'The device is sending text but did not answer as a CUFSonde receiver.',
      'It probably runs other firmware, for example rdzTTGOsonde or an older build without USB set-up. Install CUFSonde first. If CUFSonde is installed, the receiver may still have been starting: press Connect again.');
  } else {
    say(link, 'err', 'Nothing came from this port.',
      'Check that the chosen port is the receiver, that the receiver has power, and that the cable carries data (some USB cables only charge). A board without CUFSonde, or one waiting in its boot loader, also stays silent.');
  }
};

disconnectBtn.onclick = async () => {
  await closePort();
  say(link, '', 'Disconnected.');
};

// ---- CUF2: the whole settings document -----------------------------------------------------

// The receiver's settings, or null. A line whose length or checksum is wrong is asked again.
async function fetchConfig() {
  for (let i = 0; i < LINE_TRIES && open; i++) {
    const message = await ask('\n!CUF2 GET\n', /^CUF2 (CONFIG|ERR) /, GET_MS);
    const read = message ? parseConfig(message) : {};
    if (read.config) return read.config;
  }
  return null;
}

async function readSettings(done) {
  busy = true; paint();
  say(outcome, '', 'Reading the settings…');
  const config = await fetchConfig();
  busy = false;
  if (!open) return;
  if (config) {
    settings.load(config); haveConfig = true;
    say(outcome, 'ok', done);
  } else {
    say(outcome, 'err', haveConfig ? 'The settings could not be read again: the receiver did not answer, or its answer arrived damaged three times. The form still shows what you had.'
      : 'The settings could not be read: the receiver did not answer, or its answer arrived damaged three times.', 'Press Read again.');
  }
  paint();
  return !!config;
}

rereadBtn.onclick = () => { if (ready && !busy) readSettings('The settings below were read from the receiver. Changes that were not written are gone.'); };

// Sends the line until the receiver gives an answer that is about its content. A line that
// arrived damaged (length, crc) or was not answered is sent again: writing the same settings
// twice does no harm. Returns {reply, unanswered}: reply is null when no try was answered.
async function writeLine(line) {
  let reply = null, unanswered = false;
  for (let lineTries = 0, busyTries = 0; open && lineTries < LINE_TRIES && busyTries < BUSY_TRIES;) {
    const message = await ask('\n' + line, /^CUF2 (OK|ERR) /, PUT_MS);
    reply = message ? parseReply(message) : null;
    if (!reply) { unanswered = true; lineTries++; continue; }
    if (reply.ok) break;
    if (reply.code === 'busy') { busyTries++; await pause(1500); continue; }
    if (reply.code !== 'length' && reply.code !== 'crc') break;
    lineTries++;
  }
  return {reply, unanswered};
}

const REFUSALS = {
  json: ['The receiver could not read what this page sent (its answer: json). Nothing was changed.', 'Its firmware probably has another version than this page. Use the set-up page that belongs to the installed firmware.'],
  'too-large': ['The changes are more than the receiver takes in one write (its answer: too-large). Nothing was changed.', 'Write a part of them first, for example the frequencies, then the rest.'],
  storage: ['The receiver could not store the settings (its answer: storage). Nothing was changed.', 'Press Write to receiver again. If this repeats, install the firmware again with the erase option.'],
  busy: ['The receiver is still starting and does not take settings yet (its answer: busy). Nothing was changed.', 'Wait a few seconds and press Write to receiver again.'],
  length: ['The settings arrived damaged at the receiver three times (its answer: length). Nothing was changed.', 'Press Write to receiver again. If this repeats, use another USB cable or port.'],
  crc: ['The settings arrived damaged at the receiver three times (its answer: crc). Nothing was changed.', 'Press Write to receiver again. If this repeats, use another USB cable or port.'],
};

configForm.addEventListener('submit', async e => {
  e.preventDefault();
  if (!ready || busy || !haveConfig) return;
  settings.clearProblems();
  const {patch, problems, rows} = settings.collect();
  if (problems.length) {
    for (const [input, text] of problems) settings.setProblem(input, text);
    say(outcome, 'err', problems.length === 1 ? 'One field needs a correction. Nothing was sent.' : `${problems.length} fields need a correction. Nothing was sent.`);
    return problems[0][0].focus();
  }
  if (!Object.keys(patch).length) return say(outcome, '', 'Nothing has been changed, so nothing was sent.');
  const {line, bytes} = putLine(patch);
  if (bytes > maxJson) return say(outcome, 'err', ...REFUSALS['too-large']);

  busy = true; paint();
  say(outcome, '', 'Writing…');
  settings.sending(rows);
  const {reply, unanswered} = await writeLine(line);
  busy = false;
  if (!open) return;
  if (!reply) {
    say(outcome, 'err', 'The receiver did not answer, so it is not known whether it stored the settings.',
      'Press Write to receiver again; writing the same settings twice does no harm.');
    return paint();
  }
  if (reply.ok) {
    // After an unanswered try the answer "no restart needed" may belong to a second, empty write.
    const earlier = restartWanted;
    restartWanted ||= reply.restart || unanswered;
    const read = await readSettings('');
    if (!open) return;
    say(outcome, restartWanted ? 'warn' : 'ok', read ? 'The receiver stored the settings. The form now shows what it holds.'
      : 'The receiver stored the settings, but reading them back did not work. Press Read again.',
      reply.restart ? 'Some of them are taken into use only when it restarts: press Restart receiver.'
        : unanswered ? 'One try went unanswered, so restart the receiver to be sure everything is in use: press Restart receiver.'
          : earlier ? 'These are in use. Settings written earlier still wait for a restart: press Restart receiver.' : 'They are all in use.');
    paint();
    return (restartWanted ? restartBtn : writeBtn).focus();
  }
  if (reply.code === 'field') {
    const input = settings.locate(reply.path);
    const reason = reply.reason || 'not acceptable';
    if (input) {
      settings.setProblem(input, `The receiver does not accept this: ${reason}.`);
      say(outcome, 'err', `The receiver refused "${settings.labelOf(input)}": ${reason}. Nothing was changed.`);
      paint();
      return input.focus();
    }
    say(outcome, 'err', `The receiver refused the settings at ${reply.path}: ${reason}. Nothing was changed.`);
  } else {
    say(outcome, 'err', ...(REFUSALS[reply.code] || [`The receiver answered in a way this page does not understand (${reply.code}).`,
      'Its firmware probably has another version than this page. Press Read again to see what it holds.']));
  }
  paint();
});

restartBtn.onclick = async () => {
  if (!ready || busy) return;
  busy = true; paint();
  say(outcome, '', 'Restarting the receiver…');
  const said = await ask('\n!CUF REBOOT\n', /^CUF1 REBOOT$/, 3000);
  if (!said) {
    busy = false; paint();
    if (open) say(outcome, 'err', 'The receiver did not confirm the restart. Unplug it and plug it in again; stored settings are in use after every start.');
    return;
  }
  ready = false; paint();
  say(outcome, '', 'The receiver is restarting…');
  await pause(2000);
  let back = null;
  for (let i = 0; i < RESTART_TRIES && open && !back; i++) back = await ask('\n!CUF2?\n', /^CUF2 READY /, REPLY_MS);
  busy = false;
  if (!open) {
    say(outcome, 'warn', 'The USB connection ended during the restart, which is normal on boards whose USB port is part of the processor.',
      'Press Connect again to see the settings it now uses.');
    return paint();
  }
  if (!back) {
    say(outcome, 'warn', 'The receiver did not answer after the restart.', 'Press Disconnect, then Connect.');
    return paint();
  }
  ready = true; restartWanted = false;
  await readSettings('The receiver restarted. The settings below were read from it after the restart.');
};

// ---- CUF1 form -----------------------------------------------------------------------------

function network(n) {
  // n = 2..9 as the user counts networks; ids are set by renumber().
  const box = document.createElement('div'); box.className = 'network';
  const head = document.createElement('div'); head.className = 'network-head';
  const title = document.createElement('h3'), remove = document.createElement('button');
  remove.type = 'button'; remove.textContent = 'Remove';
  remove.onclick = () => { box.remove(); renumber(); addWifi.focus(); };
  head.append(title, remove);
  const fields = document.createElement('div'); fields.className = 'fields';
  for (const [kind, type, text] of [['ssid', 'text', 'Network name (SSID)'], ['password', 'password', 'Password']]) {
    const field = document.createElement('div'), label = document.createElement('label'),
      input = document.createElement('input'), problem = document.createElement('p');
    field.className = 'field'; label.textContent = text; input.type = type; input.dataset.kind = kind;
    input.autocomplete = type === 'password' ? 'new-password' : 'off'; input.autocapitalize = 'off'; input.spellcheck = false;
    problem.className = 'problem';
    field.append(label, input, problem); fields.append(field);
  }
  box.append(head, fields);
  return box;
}

function renumber() {
  [...backups.children].forEach((box, i) => {
    box.querySelector('h3').textContent = `Network ${i + 2}`;
    box.querySelector('button').setAttribute('aria-label', `Remove network ${i + 2}`);
    for (const input of box.querySelectorAll('input')) {
      const id = `backup${i}.${input.dataset.kind}`, field = input.parentElement;
      input.id = id; field.querySelector('label').htmlFor = id;
      field.querySelector('.problem').id = id + '-problem'; input.setAttribute('aria-describedby', id + '-problem');
    }
  });
  addWifi.disabled = backups.children.length >= MAX_BACKUPS;
}

addWifi.onclick = () => {
  if (backups.children.length >= MAX_BACKUPS) return;
  const box = network();
  backups.append(box); renumber();
  box.querySelector('input').focus();
};

function values() {
  const v = {};
  for (const k of keys) v[k] = k === 'enabled' ? (form.elements[k].checked ? '1' : '0') : form.elements[k].value;
  for (const k of ['name', 'lat', 'lon', 'alt', 'host', 'port']) v[k] = v[k].trim();
  v.backups = [...backups.children].map(box => ({
    ssid: box.querySelector('[data-kind=ssid]').value, password: box.querySelector('[data-kind=password]').value}));
  return v;
}

function mark(problems) {
  let first = null;
  for (const input of form.querySelectorAll('input[type=text], input[type=password]')) {
    const text = problems[input.id] || '', note = $(input.id + '-problem');
    if (note) note.textContent = text;
    if (text) { input.setAttribute('aria-invalid', 'true'); first ||= input; } else input.removeAttribute('aria-invalid');
  }
  return first;
}
form.addEventListener('input', e => {
  if (e.target.getAttribute('aria-invalid')) { e.target.removeAttribute('aria-invalid'); const note = $(e.target.id + '-problem'); if (note) note.textContent = ''; }
});

form.onsubmit = async e => {
  e.preventDefault();
  if (!ready || busy) return;
  const v = values(), problems = validate(v), first = mark(problems);
  if (first) {
    const n = Object.keys(problems).length;
    say(result, 'err', n === 1 ? 'One field needs a correction. Nothing was sent.' : `${n} fields need a correction. Nothing was sent.`);
    return first.focus();
  }
  busy = true; paint();
  say(result, '', 'Sending…');
  const message = await ask('\n' + encode(v), /^CUF1 (STAGED|ERR )/, STAGE_MS);
  busy = false;
  if (message === 'CUF1 STAGED') {
    staged = true; sentSsid = v.ssid;
    for (const input of form.querySelectorAll('input[type=password]')) input.value = '';
    say(result, 'ok', 'The receiver stored the settings. They are not in use yet: press Restart receiver.');
    paint();
    return rebootBtn.focus();
  }
  if (message === 'CUF1 ERR storage') {
    say(result, 'err', 'The receiver could not store the settings (its answer: storage error). Send them again. If this repeats, install the firmware again with the erase option.');
  } else if (message) {
    say(result, 'err', 'The receiver refused the settings (its answer: invalid fields). Nothing was changed.',
      'This page checked the fields before sending, so the installed firmware probably has other rules than this page. Use plain letters and digits in names and try again.');
  } else if (open) {
    say(result, 'err', 'The receiver did not answer. Nothing is known to have changed. Press Disconnect, then Connect, and send again.');
  }
  paint();
};

rebootBtn.onclick = async () => {
  if (!ready || !staged || busy) return;
  busy = true; paint();
  say(result, '', 'Restarting the receiver…');
  const said = await ask('\n!CUF REBOOT\n', /^CUF1 REBOOT$/, 3000);
  if (!said) {
    busy = false; paint();
    if (open) say(result, 'err', 'The receiver did not confirm the restart. Unplug it and plug it in again: the stored settings are taken into use at every start.');
    return;
  }
  // Boards with a USB-to-serial chip keep the port over the restart, so the outcome can be asked.
  staged = false; ready = false; paint();
  say(result, '', 'The receiver is restarting. Checking that it took the settings into use…');
  await pause(2000);
  const message = open ? await hello(RESTART_TRIES) : null;
  busy = false;
  if (!open) {
    say(result, 'warn', 'The USB connection ended during the restart, which is normal on boards whose USB port is part of the processor.',
      'Press Connect again: "The settings from the last USB set-up are in use" confirms the result.');
    return paint();
  }
  ready = !!message && /^CUF1 READY /.test(message);
  if (message === 'CUF1 READY applied') {
    say(link, 'ok', 'Connected to a CUFSonde receiver.', 'The settings from the last USB set-up are in use.');
    say(result, 'ok', `Done. The receiver restarted with the new settings and now joins the network ${sentSsid ? `"${sentSsid}"` : 'you gave'}.`,
      'Its address is on the IP line of its display. Open that address in a browser on the same network to add frequencies under Setup, Frequencies.',
      'If it cannot join the network, it opens its own network CUFSonde again (web pages at http://192.168.4.1).');
  } else if (message === 'CUF1 READY pending') {
    staged = true;
    say(result, 'err', 'The receiver restarted but could not save the settings. They are still stored for the next start: press Restart receiver once more.');
  } else if (message === 'CUF1 READY new') {
    say(result, 'err', 'The receiver restarted but did not take the settings into use: they did not fit together with what it already had. Its earlier settings are unchanged. Send the settings again; if it repeats, remove networks from the list.');
  } else {
    say(result, 'warn', 'The receiver did not answer after the restart, so the result is not known.',
      'Press Disconnect, then Connect: "The settings from the last USB set-up are in use" confirms the result.');
  }
  paint();
};

if (!supported) {
  browser.textContent = window.isSecureContext
    ? 'This browser cannot reach USB serial devices, so USB set-up does not work here. Open this page in Chrome or Edge on a computer. On a phone, join the receiver\'s own Wi-Fi network CUFSonde and open http://192.168.4.1 instead.'
    : 'Browsers allow USB access only on HTTPS or localhost addresses. Open this page through one of those.';
  browser.hidden = false;
  say(link, '', 'USB set-up is not available in this browser.');
}
paint();
