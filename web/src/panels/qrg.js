// Frequencies: the channel list the scan goes round.
import { getJson, putJson, SONDE_TYPES } from '../api.js';
import { getStore, subscribe } from '../live.js';
import { esc, nearbyNote, pageHead, setText } from '../ui.js';

/* The settings document holds at most 24 channels (firmware/components/config). */
const MAX_CHANNELS = 24;

/** Settings document rows ({freq_hz, type, active, name}) to form rows. */
const fromConfig = (list) => (list || []).map((c) => ({ active: c.active !== false, freq: (c.freq_hz / 1e6).toFixed(3), type: c.type, launchsite: c.name || '' }));

export function mountQrg(root, ctx) {
  root.innerHTML = `${pageHead('Frequencies', 'The receiver listens to the ticked channels, 400 to 406 MHz.')}
    <p id="qrg-unused" class="unused" hidden>Not in use now: the receiver goes through the whole band. <a href="#config/finding">Change</a></p>
    <div id="qrg-list"><p class="muted">Loading…</p></div>
    <button type="button" id="qrg-add" class="add" hidden>Add a channel</button>
    <section class="block" id="qrg-nearby" hidden aria-labelledby="qrg-nearby-title">
      <h2 id="qrg-nearby-title">From SondeHub</h2>
      <p id="qrg-nearby-note"></p>
      <ul class="nearby"></ul>
    </section>`;
  const host = root.querySelector('#qrg-list');
  const add = root.querySelector('#qrg-add');
  let alive = true;
  let channels = [];

  const bar = (dirty, status = '', cls = '') => ctx.setSaveBar({ dirty, status, cls, onSave: save });

  /* The frequencies the import added. The receiver keeps them; there is nothing to edit. */
  let drawn = '';
  function paintNearby() {
    const st = getStore().state;
    const f = st && st.receiver.finding;
    if (!f) return;
    root.querySelector('#qrg-unused').hidden = f.mode !== 'sweep';
    root.querySelector('#qrg-nearby').hidden = !f.import;
    if (!f.import) return;
    setText(root.querySelector('#qrg-nearby-note'), `${nearbyNote(f)}${f.found ? ' The receiver listens to these too.' : ''}`);
    const html = [...(st.found || [])].sort((a, b) => a.freq - b.freq).map((c) => `<li><b>${c.freq.toFixed(3)} MHz</b><span>${esc((SONDE_TYPES.find(([v]) => v === c.type) || [, c.type])[1])}</span><span class="ser">${esc(c.ser)}</span></li>`).join('');
    if (html === drawn) return;
    drawn = html;
    const list = root.querySelector('.nearby');
    list.innerHTML = html;
    list.hidden = !html;
  }
  const unsubscribe = subscribe((store, what) => { if (what === 'state' || what === 'receiver') paintNearby(); });
  paintNearby();

  function render() {
    host.innerHTML = channels.map((ch, i) => {
      const n = i + 1;
      return `<div class="channel" data-i="${i}" role="group" aria-label="Channel ${n}">
        <label class="hit"><input data-f="active" type="checkbox" aria-label="Listen to channel ${n}"${ch.active ? ' checked' : ''}></label>
        <input data-f="freq" type="text" inputmode="decimal" autocomplete="off" aria-label="Channel ${n} frequency, MHz" placeholder="MHz" value="${esc(ch.freq)}">
        <select data-f="type" aria-label="Channel ${n} sonde type">${SONDE_TYPES.map(([v, l]) => `<option value="${v}"${v === ch.type ? ' selected' : ''}>${l}</option>`).join('')}</select>
        <span class="ch-no" aria-hidden="true">${n}</span>
        <input data-f="launchsite" type="text" maxlength="16" autocomplete="off" aria-label="Channel ${n} launch site" placeholder="Launch site" value="${esc(ch.launchsite)}">
        <button type="button" class="quiet ch-end" data-remove="${i}" aria-label="Remove channel ${n}">Remove</button>
      </div>`;
    }).join('') || '<p class="muted">No channels yet.</p>';
    add.hidden = channels.length >= MAX_CHANNELS;
  }

  host.addEventListener('input', (e) => {
    const field = e.target.dataset.f;
    if (!field) return;
    channels[Number(e.target.closest('.channel').dataset.i)][field] = e.target.type === 'checkbox' ? e.target.checked : e.target.value;
    e.target.removeAttribute('aria-invalid');
    bar(true, 'Unsaved changes');
  });
  host.addEventListener('click', (e) => {
    const btn = e.target.closest('[data-remove]');
    if (!btn) return;
    channels.splice(Number(btn.dataset.remove), 1);
    render();
    bar(true, 'Unsaved changes');
    add.focus({ preventScroll: true });
  });
  add.onclick = () => {
    channels.push({ active: true, freq: '', type: 'RS41', launchsite: '' });
    render();
    bar(true, 'Unsaved changes');
    host.lastElementChild.querySelector('[data-f="freq"]').focus();
  };

  async function save() {
    const out = [];
    for (const [i, c] of channels.entries()) {
      const freq = Number(c.freq.trim().replace(',', '.'));
      if (!Number.isFinite(freq) || freq < 400 || freq > 406) {
        const field = host.querySelector(`[data-i="${i}"] [data-f="freq"]`);
        field.setAttribute('aria-invalid', 'true');
        field.focus();
        bar(true, c.freq.trim() ? `Channel ${i + 1}: 400.000 to 406.000 MHz` : `Channel ${i + 1}: type a frequency or remove the channel`, 'err');
        return;
      }
      out.push({ freq_hz: Math.round(freq * 1e6), type: c.type, active: c.active, name: c.launchsite.trim() });
    }
    bar(false, 'Saving…');
    try {
      const res = await putJson('/api/config', { channels: out });
      if (!alive) return;
      channels = fromConfig(res.config.channels);
      render();
      bar(false, 'Saved', 'ok');
    } catch (e) {
      if (!alive) return;
      const at = /^channels\[(\d+)\]/.exec(e.field || '');
      bar(true, at ? `Channel ${Number(at[1]) + 1}: ${e.reason}` : e.message, 'err');
    }
  }

  getJson('/api/config').then((data) => {
    if (!alive) return;
    channels = fromConfig(data.channels);
    render();
  }).catch((e) => { if (alive) host.innerHTML = `<p class="err">${esc(e.message)}</p>`; });
  return () => { alive = false; unsubscribe(); };
}
