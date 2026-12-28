// Receiver: what the radio does, the spectrum it measured, and tuning by hand.
import { canLock, control, getJson, lockTo, SONDE_TYPES } from '../api.js';
import { ageOf, getStore, lockedTo, lockLeft, setSpectrum, sondeList, subscribe } from '../live.js';
import { esc, heard, known, mhz, nearbyNote, num, span, setText } from '../ui.js';

const SPAN_DB = 64;   /* shown above the noise floor, as on the device display */
const LABEL_W = 42;
const HEARD_SEC = 15 * 60;

function modeNote(st) {
  const rx = st.receiver;
  const until = rx.follow === 'first' ? 'It locks on the first sonde it hears.'
    : rx.scanAltitude > 0 ? `It locks on a sonde that is coming down below ${rx.scanAltitude} m.` : 'It never locks on a sonde by itself.';
  if (rx.lock === 'auto') return `Following ${rx.lockSer || 'a sonde'} until its signal is gone.`;
  if (rx.mode === 'scan') return `${rx.finding?.mode === 'sweep' ? 'Stepping through the band' : 'Going round the frequencies'}. ${until}`;
  if (rx.mode === 'receive') return lockLeft(rx) === null ? `Locked to ${mhz(rx.freq)} until you scan again.` : `Locked to ${mhz(rx.freq)}. Scanning goes on in ${span(lockLeft(rx) + 59)}.`;
  if (rx.mode === 'spectrum') return 'Measuring the band for 10 seconds, then scanning again.';
  if (st.device.radioOk === false && !st.device.board) return 'The board was not recognised, so the radio was not started. Choose the board in Settings and restart.';
  return st.device.radioOk === false ? 'The radio chip did not answer when the receiver started.' : 'No frequency to listen to. Add one, or let the receiver go through the whole band.';
}

function findingRows(st) {
  const f = st.receiver.finding;
  if (!f) return '';
  if (f.mode === 'sweep') return 'Scanning goes through the whole band, step by step. The frequency list is not used.';
  if (!f.import) return 'Scanning uses your frequency list.';
  return `Scanning uses your frequency list and SondeHub. ${nearbyNote(f)}`;
}

export function mountControl(root) {
  root.innerHTML = `
    <h1 class="vh">Receiver</h1>
    <div class="seg" id="ctl-modes" role="group" aria-label="What the radio does">
      <button type="button" data-cmd="scan">Scan</button>
      <button type="button" data-cmd="spectrum">Spectrum</button>
    </div>
    <p class="mode-note" id="ctl-note"></p>
    <button type="button" id="ctl-next" hidden>Next channel</button>
    <p id="ctl-status" role="status"></p>

    <section class="block" id="ctl-heard">
      <h2>Heard in the last 15 minutes</h2>
      <ul class="heard"></ul>
      <p class="note"></p>
    </section>

    <section class="block" id="spectrum" hidden aria-labelledby="spectrum-title">
      <h2 id="spectrum-title">Spectrum</h2>
      <div class="spectrum"><canvas role="img" aria-label="Signal level over the band"></canvas></div>
      <div class="spectrum-peak"><div class="spectrum-label"></div><button type="button" id="ctl-peak">Use it</button></div>
    </section>

    <form class="block" id="ctl-tune">
      <h2>Another frequency</h2>
      <div class="tune">
        <div class="field"><label for="ctl-freq">MHz, 400 to 406</label><input id="ctl-freq" type="text" inputmode="decimal" autocomplete="off" placeholder="403.500"></div>
        <div class="field"><label for="ctl-type">Sonde type</label><select id="ctl-type">${SONDE_TYPES.map(([v, l]) => `<option value="${v}">${l}</option>`).join('')}</select></div>
        <button type="submit">Lock</button>
      </div>
      <p id="tune-status" class="err" role="alert"></p>
    </form>

    <section class="block">
      <h2>Finding sondes</h2>
      <p id="ctl-finding"></p>
      <div class="actions"><a class="button" href="#qrg">Frequencies</a><a class="button" href="#config/finding">Change</a></div>
    </section>`;
  const $ = (s) => root.querySelector(s);
  const status = $('#ctl-status');
  const canvas = $('canvas');
  let asked = false;

  function say(text, cls) {
    status.textContent = text;
    status.className = cls;
  }

  async function run(command, btn) {
    btn.disabled = true;
    say('Sending…', 'muted');
    try {
      await control(command);
      say('', '');
      return true;
    } catch (e) {
      say(e.message, 'err');
      return false;
    } finally {
      btn.disabled = false;
    }
  }

  root.querySelectorAll('#ctl-modes button').forEach((btn) => {
    btn.onclick = () => {
      run({ cmd: btn.dataset.cmd }, btn);
    };
  });
  $('.heard').onclick = async (e) => {
    const btn = e.target.closest('button');
    const s = btn && getStore().sondes.get(btn.dataset.ser);
    if (!s) return;
    btn.disabled = true;
    say('Sending…', 'muted');
    try { await lockTo(s); say('', ''); } catch (err) { say(err.message, 'err'); } finally { btn.disabled = false; }
  };
  $('#ctl-next').onclick = (e) => run({ cmd: 'receive' }, e.currentTarget);

  $('#ctl-tune').onsubmit = (e) => {
    e.preventDefault();
    const field = $('#ctl-freq');
    const freq = Number(field.value.trim().replace(',', '.'));
    const bad = !Number.isFinite(freq) || freq < 400 || freq > 406;
    field.setAttribute('aria-invalid', String(bad));
    $('#tune-status').textContent = bad ? 'Type a frequency from 400.000 to 406.000 MHz.' : '';
    if (bad) { field.focus(); return; }
    run({ cmd: 'receive', freq, type: $('#ctl-type').value }, $('#ctl-tune button'));
  };

  $('#ctl-peak').onclick = () => {
    const sp = getStore().spectrum;
    if (!sp || !sp.peak) return;
    $('#ctl-freq').value = sp.peak.freq.toFixed(3);
    $('#ctl-freq').setAttribute('aria-invalid', 'false');
    $('#tune-status').textContent = '';
    $('#ctl-type').focus();
    $('#ctl-tune').scrollIntoView({ block: 'center' });
  };

  function paintSpectrum(sp) {
    const usable = !!sp && Array.isArray(sp.rssi) && sp.rssi.length > 0;
    $('#spectrum').hidden = !usable;
    if (!usable) return;
    const { rssi } = sp;
    const n = rssi.length;
    const levels = rssi.filter(known);
    const floor = known(sp.noiseFloor) ? sp.noiseFloor : (levels.length ? Math.min(...levels) : -125);
    const peak = sp.peak && known(sp.peak.freq) ? sp.peak : null;
    const axis = known(sp.start) && known(sp.step) && sp.step > 0;

    const dpr = window.devicePixelRatio || 1;
    const [w, h] = [canvas.clientWidth, canvas.clientHeight];
    if (!w) return;
    canvas.width = Math.round(w * dpr);
    canvas.height = Math.round(h * dpr);
    const css = getComputedStyle(root);
    const color = (name) => css.getPropertyValue(name).trim();
    const c = canvas.getContext('2d');
    c.scale(dpr, dpr);
    c.font = `12px ${css.fontFamily}`;
    const top = 22;
    const base = h - 24;
    const y = (db) => base - (Math.max(0, Math.min(SPAN_DB, db - floor)) / SPAN_DB) * (base - top);
    const barW = (w - LABEL_W - 8) / n;
    const x = (i) => LABEL_W + i * barW;

    c.strokeStyle = color('--rule');
    c.fillStyle = color('--ink-2');
    c.textBaseline = 'middle';
    c.textAlign = 'right';
    for (let db = Math.ceil(floor / 20) * 20; db < floor + SPAN_DB; db += 20) {
      c.beginPath();
      c.moveTo(LABEL_W, y(db));
      c.lineTo(w, y(db));
      c.stroke();
      c.fillText(num(db), LABEL_W - 5, y(db));
    }
    if (axis) {
      c.textBaseline = 'alphabetic';
      const end = sp.start + sp.step * (n - 1);
      [[sp.start, 'left', LABEL_W], [(sp.start + end) / 2, 'center', x(n / 2)], [end, 'right', w - 8]].forEach(([f, align, px]) => {
        c.textAlign = align;
        c.fillText(f.toFixed(2), px, h - 7);
      });
    }
    c.fillStyle = color('--contour');
    rssi.forEach((level, i) => {
      if (!known(level)) return;   /* no reading: leave the column empty */
      c.fillRect(x(i), y(level), Math.max(1, barW - (barW > 4 ? 1 : 0)), base - y(level));
    });
    if (peak && axis) {
      const px = x((peak.freq - sp.start) / sp.step + 0.5);
      c.fillStyle = color('--overprint-ink');
      c.beginPath();
      c.moveTo(px - 6, 6);
      c.lineTo(px + 6, 6);
      c.lineTo(px, 16);
      c.fill();
    }
    const text = peak ? `Strongest: ${mhz(peak.freq)}${known(peak.rssi) ? `, ${num(peak.rssi, 1)} dBm` : ''}` : 'No clear peak';
    canvas.setAttribute('aria-label', `Signal level over the band. ${text}`);
    $('#ctl-peak').hidden = !peak;
    $('.spectrum-label').dataset.text = text;
    paintAge();
  }

  function paintAge() {
    const store = getStore();
    if (!store.spectrum) return;
    const live = store.state && store.state.receiver.mode === 'spectrum';
    const el = $('.spectrum-label');
    setText(el, `${el.dataset.text || ''}${live ? '' : ` (${span((Date.now() - store.spectrum._at) / 1000)} ago)`}`);
  }

  function paint() {
    const { state: st, spectrum } = getStore();
    if (!st) return;
    const rx = st.receiver;
    /* An automatic lock is a receive mode that belongs to the scan: it lets go by itself. */
    const mode = rx.lock === 'auto' ? 'scan' : rx.mode;
    root.querySelectorAll('#ctl-modes button').forEach((b) => b.setAttribute('aria-pressed', String(b.dataset.cmd === mode)));
    setText($('#ctl-note'), modeNote(st));
    setText($('#ctl-finding'), findingRows(st));
    $('#ctl-next').hidden = mode !== 'receive' || !known(rx.channel);
    if (rx.mode !== 'spectrum') asked = false;
    else if (!spectrum && !asked) {
      asked = true;
      getJson('/api/spectrum').then((sp) => {
        if (sp && !getStore().spectrum) setSpectrum(sp);
        if (root.contains(canvas)) paintSpectrum(getStore().spectrum);
      }).catch(() => { /* the first sweep follows on the stream */ });
    }
  }

  /* One line per frequency, named after the sonde heard there last. Kept in the order of
   * frequency: a button must not move under the finger when another sonde is heard. */
  function paintHeard() {
    const st = getStore().state;
    if (!st) return;
    const byFreq = new Map();
    for (const s of sondeList()) if (canLock(s) && (ageOf(s) ?? 1e9) <= HEARD_SEC && !byFreq.has(s.freq)) byFreq.set(s.freq, s);
    const list = [...byFreq.values()].sort((a, b) => a.freq - b.freq);
    const ul = $('.heard');
    const key = list.map((s) => `${s.freq} ${s.ser}`).join();
    if (ul._key !== key) {
      ul._key = key;
      ul.innerHTML = list.map((s) => `<li><button type="button" data-ser="${esc(s.ser)}">Lock to ${mhz(s.freq)}</button><b>Locked to ${mhz(s.freq)}</b><span>${esc(`${s.type}, ${s.ser}`)}<br><i></i></span></li>`).join('');
    }
    list.forEach((s, i) => {
      const li = ul.children[i];
      const here = lockedTo(st.receiver, s);
      li.querySelector('button').hidden = here;
      li.querySelector('b').hidden = !here;
      setText(li.querySelector('i'), `heard ${heard(s)}`);
    });
    ul.hidden = !list.length;
    setText($('#ctl-heard .note'), list.length ? '' : 'No sonde. You can lock to a frequency below.');
  }

  const redraw = () => paintSpectrum(getStore().spectrum);
  const unsubscribe = subscribe((store, what) => {
    if (what === 'spectrum') redraw();
    else if (what === 'state' || what === 'receiver') { paint(); paintAge(); }
    if (what === 'state' || what === 'receiver' || what === 'sonde') paintHeard();
  });
  const timer = setInterval(() => { paint(); paintAge(); paintHeard(); }, 1000);
  const scheme = matchMedia('(prefers-color-scheme: dark)');
  scheme.addEventListener('change', redraw);
  window.addEventListener('resize', redraw);
  paint();
  paintHeard();
  redraw();
  return () => {
    unsubscribe();
    clearInterval(timer);
    scheme.removeEventListener('change', redraw);
    window.removeEventListener('resize', redraw);
  };
}
