// SPDX-License-Identifier: GPL-3.0-or-later
// CUFSonde 0.2 install page. The package list is releases/index.json as written by
// scripts/fw-package.py; which packages can be installed is decided there ("installable"),
// not here. Before ESP Web Tools is offered, the page checks size, SHA-256 and chip of the
// exact bytes it then hands over.
import {BOARDS} from './boards.js';

const $ = id => document.getElementById(id);
const boards = $('boards'), byPackage = $('by-package'), list = $('packages'), listStatus = $('list-status'), chosenText = $('chosen'), agree = $('accept'),
  prepare = $('prepare'), status = $('status'), area = $('install'), installer = $('installer'),
  browser = $('browser'), noWebUi = $('no-webui');

// ESP Web Tools chipFamily -> where the second-stage bootloader image starts in flash and the
// chip id in its image header. Used only to refuse an image built for another chip family.
const CHIPS = {'ESP32': {boot: 0x1000, id: 0x0000}, 'ESP32-S3': {boot: 0x0, id: 0x0009}};
const MAX_IMAGE = 16 * 1024 * 1024;
const INDEX_FORMAT = 2;
const targets = new Map();
let blobs = [], busy = false;

const hex = bytes => Array.from(new Uint8Array(bytes), b => b.toString(16).padStart(2, '0')).join('');
const same = (a, b) => ['variant', 'chip', 'radio', 'crystal_mhz'].every(k => a[k] === b[k]);
const usable = t => t && /^[a-z0-9][a-z0-9-]*$/.test(t.variant) && Object.hasOwn(CHIPS, t.chip) &&
  typeof t.label === 'string' && typeof t.radio === 'string' && Number.isInteger(t.crystal_mhz) &&
  typeof t.installable === 'boolean';

function say(el, text, kind = '') { el.textContent = text; el.className = 'notice' + (kind ? ' ' + kind : ''); }
function release() { blobs.forEach(u => URL.revokeObjectURL(u)); blobs = []; }
const chosen = () => targets.get(list.querySelector('input:checked')?.value);
const chosenBoard = () => BOARDS.find(b => b.id === boards.querySelector('input:checked')?.value);
const canFlash = () => window.isSecureContext && 'serial' in navigator;

// A change of package or of the confirmation withdraws an install offer made earlier.
function reset() {
  area.hidden = true; installer.removeAttribute('manifest'); release(); say(status, '');
  const t = chosen();
  const board = chosenBoard();
  chosenText.textContent = !t ? 'No board chosen yet.' : board ? `Chosen: ${board.name}. Package: ${t.label}, version ${t.version}.`
    : `Chosen: ${t.label}, version ${t.version}.`;
  noWebUi.hidden = !t || t.web_ui !== false;
  prepare.disabled = busy || !t || !agree.checked || !canFlash();
}
agree.onchange = reset;

// The picture chooses the package; the package list below stays the one place the choice is kept.
function pickBoard(board) {
  const input = [...list.querySelectorAll('input')].find(i => i.value === board.variant);
  if (input) input.checked = true;
  reset();
}
function pickPackage(variant) {
  const input = boards.querySelector('input:checked');
  if (input && chosenBoard().variant !== variant) input.checked = false;
  reset();
}

function boardCard(board) {
  const t = targets.get(board.variant);
  const why = board.blocked ? board.blocked : !t ? 'There is no package for this board on this server.'
    : t.installable ? '' : 'Cannot be installed: ' + (t.blocked || 'this package is not usable yet.');
  const label = document.createElement('label'), input = document.createElement('input'), text = document.createElement('span');
  label.className = 'board' + (why ? ' blocked' : '') + (board.picture === false ? ' no-picture' : '');
  input.type = 'radio'; input.name = 'board'; input.value = board.id; input.disabled = !!why; input.onchange = () => pickBoard(board);
  const line = (cls, content) => { const s = document.createElement('span'); s.className = cls; s.textContent = content; text.append(s); return s; };
  line('board-name', board.name); line('board-text', board.marks);
  if (board.note) line('board-text', board.note);
  if (why) { const s = line('board-text blocked-reason', why); s.id = `why-${board.id}`; input.setAttribute('aria-describedby', s.id); }
  label.append(input);
  if (board.picture !== false) {
    const img = document.createElement('img');
    img.src = `boards/${board.id}.svg`; img.alt = '';
    label.append(img);
  }
  label.append(text);
  return label;
}

function row(t, n) {
  const label = document.createElement('label'), input = document.createElement('input'), text = document.createElement('span');
  label.className = 'package'; input.type = 'radio'; input.name = 'package'; input.value = t.variant; input.onchange = () => pickPackage(t.variant);
  const line = (cls, content) => { const s = document.createElement('span'); s.className = cls; s.textContent = content; text.append(s); return s; };
  line('package-name', t.label);
  if (t.description) line('package-text', t.description);
  if (t.installable) {
    const boards = (Array.isArray(t.tested_on) ? t.tested_on : []).filter(b => b && typeof b.board === 'string');
    line('package-text', boards.length
      ? 'Run on: ' + boards.map(b => b.result ? `${b.board} (${b.result})` : b.board).join('; ') + '.'
      : 'Not run on a real board yet.');
  } else {
    // Listed so that owners of such a board see why there is nothing to install.
    label.classList.add('blocked'); input.disabled = true;
    const why = line('package-text blocked-reason', 'Cannot be installed: ' + (t.blocked || 'this package is not usable yet.'));
    why.id = `blocked-${n}`; input.setAttribute('aria-describedby', why.id);
  }
  label.append(input, text);
  return label;
}

// The image must carry a bootloader for the chip family its metadata names.
function builtFor(chip, bytes) {
  const {boot, id} = CHIPS[chip], view = new DataView(bytes);
  return bytes.byteLength >= boot + 24 && view.getUint8(boot) === 0xE9 && view.getUint16(boot + 12, true) === id;
}

prepare.onclick = async () => {
  const pick = chosen();
  if (!pick || !pick.installable) return;
  busy = true; reset(); say(status, 'Downloading and checking the package…');
  const inputs = [...boards.querySelectorAll('input'), ...list.querySelectorAll('input'), agree];
  const locked = inputs.filter(i => !i.disabled); locked.forEach(i => { i.disabled = true; });
  try {
    const base = `./releases/${pick.variant}/`;
    const meta = await fetch(base + 'release.json', {cache: 'no-store'}).then(r => {
      if (!r.ok) throw Error('This package is in the list but its files are missing on the server.'); return r.json(); });
    if (!usable(meta) || meta.offset !== 0 || !Number.isInteger(meta.size) || meta.size <= 0 || meta.size > MAX_IMAGE ||
        typeof meta.version !== 'string' || !/^[a-f0-9]{64}$/.test(meta.sha256))
      throw Error('The package description on the server is not valid. Nothing was installed.');
    if (!same(meta, pick)) throw Error('The package on the server is for another board than the one chosen (processor, radio or crystal differ). Nothing was installed.');
    if (!meta.installable) throw Error('Cannot be installed: ' + (meta.blocked || 'this package is not usable yet.'));
    const bytes = await fetch(base + 'factory.bin', {cache: 'no-store'}).then(r => {
      if (!r.ok) throw Error('The firmware file is missing on the server.'); return r.arrayBuffer(); });
    if (bytes.byteLength !== meta.size || hex(await crypto.subtle.digest('SHA-256', bytes)) !== meta.sha256)
      throw Error('The downloaded firmware does not match its checksum or size. Nothing was installed; reload the page and try again.');
    if (!builtFor(meta.chip, bytes)) throw Error(`The firmware file was not built for ${meta.chip}. Nothing was installed.`);
    // Pin the verified bytes in memory, not a second unverified network fetch.
    const image = URL.createObjectURL(new Blob([bytes], {type: 'application/octet-stream'}));
    const manifest = URL.createObjectURL(new Blob([JSON.stringify({name: 'CUFSonde', version: meta.version,
      new_install_prompt_erase: true, builds: [{chipFamily: meta.chip, parts: [{path: image, offset: 0}]}]})],
      {type: 'application/json'}));
    blobs = [image, manifest];
    await import('./vendor/esp-web-tools/install-button.js'); await customElements.whenDefined('esp-web-install-button');
    installer.setAttribute('manifest', manifest);
    say(status, `Package is intact: CUFSonde ${meta.version} for ${meta.label}, ${meta.size.toLocaleString('en')} bytes.`, 'ok');
    area.hidden = false;
  } catch (e) {
    say(status, e instanceof SyntaxError ? 'The package description on the server is not valid. Nothing was installed.'
      : e instanceof TypeError ? 'The package could not be downloaded. Check the connection to this server and try again.' : e.message, 'err');
    release();
  } finally {
    locked.forEach(i => { i.disabled = false; });
    busy = false; prepare.disabled = !chosen() || !agree.checked || !canFlash();
  }
};

async function loadIndex() {
  const none = 'No firmware packages are on this server yet.';
  try {
    const index = await fetch('./releases/index.json', {cache: 'no-store'}).then(r => {
      if (!r.ok) throw Error(none); return r.json(); });
    if (index.format !== INDEX_FORMAT)
      throw Error('The package list on this server was made by another version of the packaging script than this page expects.');
    for (const t of Array.isArray(index.targets) ? index.targets : []) {
      if (!usable(t) || targets.has(t.variant)) continue;
      targets.set(t.variant, t);
      list.append(row(t, targets.size));
    }
    if (!targets.size) throw Error(none);
    boards.append(...BOARDS.map(boardCard));
    // A server with packages for none of these boards: show the list at once.
    byPackage.open = !boards.querySelector('input:enabled');
    say(listStatus, '');
  } catch (e) {
    say(listStatus, e instanceof SyntaxError ? 'The package list on this server is not valid.'
      : e instanceof TypeError ? 'The package list could not be downloaded.' : e.message, 'err');
  }
  reset();
}

if (!canFlash()) {
  browser.textContent = window.isSecureContext
    ? 'This browser cannot reach USB serial devices, so it cannot install. Open this page in Chrome or Edge on a computer. Phones, tablets and several other browsers do not have this feature.'
    : 'Browsers allow USB access only on HTTPS or localhost addresses. Open this page through one of those.';
  browser.hidden = false;
}
loadIndex();
