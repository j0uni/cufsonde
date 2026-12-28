// Sondes: one control description sheet per sonde, newest first.
import { copyCoords, validPoint, coords, distance, bearing, compass } from '../hunt-model.js';
import { canLock, lockTo, toast } from '../api.js';
import { subscribe, getStore, sondeList, receiverPosition, isLost, lockedTo, positionAge, positionLags, positionCurrent } from '../live.js';
import { known, num, whole, metric, span, heard, mhz, esc, symbolOf, symbol, setText } from '../ui.js';

const SHEET = `
  <div class="sheet-head">
    <div class="sheet-sym"></div>
    <h2 class="sheet-ser"></h2>
    <div class="sheet-age"></div>
    <div class="sheet-what"></div>
  </div>
  <div class="cells">
    <div class="cell"><b data-v="alt"></b><span>altitude</span></div>
    <div class="cell"><b data-v="vs"></b><span data-v="vsLabel"></span></div>
    <div class="cell"><b data-v="dist"></b><span data-v="distLabel"></span></div>
  </div>
  <div class="cells cells-small">
    <div class="cell"><b data-v="freq"></b><span data-v="freqLabel"></span></div>
    <div class="cell"><b data-v="rssi"></b><span>dBm signal</span></div>
    <div class="cell"><b data-v="sats"></b><span>satellites</span></div>
  </div>
  <div class="sheet-row"><div><span class="coords"></span><span class="note" data-v="posNote"></span></div><button type="button" class="quiet" data-do="copy">Copy</button></div>
  <div class="actions"><a class="button primary grow" data-do="hunt">Hunt</a><button type="button" class="grow" data-do="lock"></button></div>
  <a class="sheet-more" data-do="more">All details<svg viewBox="0 0 24 24" aria-hidden="true"><path d="m9.5 5.5 6.5 6.5-6.5 6.5"/></svg></a>`;

function newSheet(ser) {
  const el = document.createElement('article');
  el.className = 'sheet';
  el.dataset.ser = ser;
  el.innerHTML = SHEET;
  el.v = {};
  el.querySelectorAll('[data-v]').forEach((n) => { el.v[n.dataset.v] = n; });
  setText(el.querySelector('.sheet-ser'), ser);
  el.querySelector('[data-do="hunt"]').href = `#hunt/${encodeURIComponent(ser)}`;
  const more = el.querySelector('[data-do="more"]');
  more.href = `#sonde/${encodeURIComponent(ser)}`;
  more.setAttribute('aria-label', `All details of ${ser}`);
  return el;
}

function paintSheet(el, s, rx) {
  const lost = isLost(s);
  const point = validPoint(s) ? s : null;
  const own = receiverPosition();
  const b = bearing(own, point);
  const tuned = rx && rx.mode !== 'spectrum' && known(rx.freq) && known(s.freq) && Math.abs(rx.freq - s.freq) < 0.0005;
  el.classList.toggle('current', !!tuned && !lost);
  el.classList.toggle('old', lost);
  el.classList.toggle('old-pos', !!point && !positionCurrent(s));

  const sym = symbolOf(s);
  const host = el.querySelector('.sheet-sym');
  if (host._svg !== sym) { host.innerHTML = sym; host._svg = sym; }
  setText(el.querySelector('.sheet-age'), lost && heard(s) ? `Lost ${heard(s)}` : heard(s));
  setText(el.querySelector('.sheet-what'), `${s.type || 'Unknown type'}${s.launchsite ? ` from ${s.launchsite}` : ''}`);

  const v = el.v;
  setText(v.alt, known(s.alt) ? `${whole(s.alt)} m` : '—');
  setText(v.vs, known(s.vs) ? `${num(s.vs, 1)} m/s` : '—');
  setText(v.vsLabel, !known(s.vs) ? 'vertical speed' : s.vs < -0.5 ? 'coming down' : s.vs > 0.5 ? 'going up' : 'level');
  setText(v.dist, metric(distance(own, point)));
  setText(v.distLabel, Number.isFinite(b) ? `${compass(b)} of receiver` : 'from receiver');
  setText(v.freq, num(s.freq, 3));
  setText(v.freqLabel, known(s.ch) ? `MHz, channel ${s.ch}` : 'MHz');
  setText(v.rssi, num(s.rssi, 1));
  setText(v.sats, num(s.sats));

  setText(el.querySelector('.coords'), point ? coords(point) : '');
  setText(v.posNote, !point ? 'No position received' : positionLags(s) ? ` ${span(positionAge(s))} old` : '');
  el.querySelector('[data-do="copy"]').hidden = !point;
  const hunt = el.querySelector('[data-do="hunt"]');
  hunt.hidden = !point;
  hunt.classList.toggle('primary', !lost);
  const lock = el.querySelector('[data-do="lock"]');
  lock.hidden = !canLock(s) || lockedTo(rx, s);
  setText(lock, `Lock to ${mhz(s.freq)}`);
  el.querySelector('.actions').hidden = [...el.querySelectorAll('.actions > *')].every((n) => n.hidden);
}

export function mountDecoder(root) {
  root.innerHTML = '<h1 class="vh">Sondes</h1><div class="empty" id="empty" hidden></div><div class="sheets" id="sheets"></div>';
  const listEl = root.querySelector('#sheets');
  const emptyEl = root.querySelector('#empty');
  /** @type {Map<string, HTMLElement>} */
  const sheets = new Map();

  listEl.addEventListener('click', async (e) => {
    const btn = e.target.closest('button[data-do]');
    if (!btn) return;
    const s = getStore().sondes.get(btn.closest('.sheet').dataset.ser);
    if (!s) return;
    if (btn.dataset.do === 'copy') { copyCoords(btn, s); return; }
    btn.disabled = true;
    try {
      await lockTo(s);
    } catch (err) {
      toast(err.message, 'err');
    } finally {
      btn.disabled = false;
    }
  });

  function paintEmpty(store) {
    const rx = store.state && store.state.receiver;
    const text = !store.state ? 'Waiting for the receiver.'
      : rx.mode === 'idle' ? (store.state.device.radioOk === false ? !store.state.device.board ? 'The board was not recognised, so the radio was not started. Choose the board in Settings and restart.' : 'The radio chip did not answer when the receiver started. Restart it, and check the board type if this stays.' : 'The receiver has nothing to listen to. Add a frequency or switch on another way of finding sondes.')
        : 'A sonde appears here from its first decoded frame. If none does, check that the frequencies match the launches near you.';
    const html = `${symbol('balloon', true)}<h2>${store.state ? 'No sonde heard yet' : 'Connecting…'}</h2><p>${esc(text)}</p>
      <div class="actions"><a class="button" href="#qrg">Frequencies</a><a class="button" href="#config/finding">Finding sondes</a></div>`;
    if (emptyEl._html !== html) { emptyEl.innerHTML = html; emptyEl._html = html; }
  }

  function render() {
    const store = getStore();
    const rx = store.state ? store.state.receiver : null;
    const list = sondeList();
    emptyEl.hidden = list.length > 0;
    if (!list.length) paintEmpty(store);

    const order = list.map((s) => {
      let el = sheets.get(s.ser);
      if (!el) { el = newSheet(s.ser); sheets.set(s.ser, el); }
      paintSheet(el, s, rx);
      return el;
    });
    /* The sonde on the radio stays first; two sondes heard in turn must not swap places. */
    const rank = (el) => (el.classList.contains('old') ? 1 : 0);
    const now = [...listEl.children].filter((el) => store.sondes.has(el.dataset.ser));
    const kept = now.concat(order.filter((el) => !now.includes(el)));
    kept.sort((a, b) => rank(a) - rank(b) || hasPosition(b) - hasPosition(a));
    if (kept.length !== listEl.children.length || kept.some((el, i) => el !== listEl.children[i])) listEl.replaceChildren(...kept);
    for (const key of sheets.keys()) if (!store.sondes.has(key)) sheets.delete(key);
  }
  const hasPosition = (el) => (validPoint(getStore().sondes.get(el.dataset.ser)) ? 1 : 0);

  const unsubscribe = subscribe((store, what) => { if (what !== 'spectrum' && what !== 'ping') render(); });
  const timer = setInterval(render, 1000);
  render();
  return () => { unsubscribe(); clearInterval(timer); };
}
