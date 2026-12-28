// Wi-Fi: the receiver's own access point and the networks it knows.
import { getJson, putJson } from '../api.js';
import { esc, pageHead } from '../ui.js';

const MAX_NETWORKS = 9;

/**
 * Passwords are write-only (docs/API.md): the receiver only says whether one is stored.
 * An untouched password field is not sent, which keeps the stored secret.
 * Slot 0 is the access point, the rest are the networks in the order they are tried.
 */
const slotOf = (net) => ({ ssid: net.ssid || '', stored: net.ssid || '', passwordSet: !!net.password_set, password: '', clear: false });
const fromConfig = (wifi) => [slotOf(wifi.ap), ...(wifi.networks || []).map(slotOf)];

export function mountWifi(root, ctx) {
  root.innerHTML = `${pageHead('Wi-Fi', 'The receiver tries the known networks in this order. Its own access point is there when none answers.')}
    <div id="wifi-list"><p class="muted">Loading…</p></div>
    <button type="button" id="wifi-add" class="add" hidden>Add a network</button>`;
  const host = root.querySelector('#wifi-list');
  const add = root.querySelector('#wifi-add');
  let alive = true;
  let slots = [];

  const bar = (dirty, status = '', cls = '', restart = false) => ctx.setSaveBar({ dirty, status, cls, restart, onSave: save });

  function render() {
    host.innerHTML = slots.map((s, i) => {
      const title = i ? `Network ${i}` : 'Own access point';
      return `<section class="network" aria-label="${title}">
        <div class="network-head"><h2>${title}</h2>${i ? `<button type="button" class="quiet" data-remove="${i}" aria-label="Remove network ${i}">Remove</button>` : ''}</div>
        <div class="field"><label for="ssid-${i}">Name (SSID)</label><input id="ssid-${i}" data-i="${i}" data-f="ssid" type="text" maxlength="32" value="${esc(s.ssid)}" autocomplete="off" autocapitalize="off" spellcheck="false"></div>
        <div class="field"><label for="pass-${i}">Password</label><div class="secret"><input id="pass-${i}" data-i="${i}" data-f="password" type="password" maxlength="63" placeholder="${!s.passwordSet ? 'none' : renamed(s) ? 'type it again' : 'unchanged'}" value="${esc(s.password)}" autocomplete="new-password"><button type="button" data-show aria-label="Show password">Show</button></div></div>
        ${s.passwordSet ? `<label class="remove"><input data-i="${i}" data-f="clear" type="checkbox"${s.clear ? ' checked' : ''}> Remove the stored password</label>` : ''}
      </section>`;
    }).join('');
    add.hidden = slots.length > MAX_NETWORKS;
  }

  host.addEventListener('input', (e) => {
    const { i, f } = e.target.dataset;
    if (!f) return;
    const s = slots[Number(i)];
    s[f] = f === 'clear' ? e.target.checked : e.target.value;
    if (f === 'ssid' && s.passwordSet) host.querySelector(`#pass-${i}`).placeholder = renamed(s) ? 'type it again' : 'unchanged';
    e.target.removeAttribute('aria-invalid');
    bar(true, 'Unsaved changes');
  });
  host.addEventListener('click', (e) => {
    const show = e.target.closest('[data-show]');
    if (show) { toggleSecret(show); return; }
    const btn = e.target.closest('[data-remove]');
    if (!btn) return;
    slots.splice(Number(btn.dataset.remove), 1);
    render();
    bar(true, 'Unsaved changes');
    add.focus({ preventScroll: true });
  });
  add.onclick = () => {
    slots.push(slotOf({}));
    render();
    bar(true, 'Unsaved changes');
    host.querySelector(`#ssid-${slots.length - 1}`).focus();
  };

  /* A password belongs to its SSID: a renamed network does not inherit the old secret. */
  const renamed = (s) => s !== slots[0] && !!s.stored && s.stored !== s.ssid.trim();

  function reject(i, f, text) {
    const field = host.querySelector(`[data-i="${i}"][data-f="${f}"]`);
    field.setAttribute('aria-invalid', 'true');
    field.focus();
    bar(true, `${i ? `Network ${i}` : 'Access point'}: ${text}`, 'err');
  }

  function withSecret(s) {
    const out = { ssid: s.ssid.trim() };
    if (s.password) out.password = s.password;
    else if (s.clear || renamed(s)) out.password = '';
    return out;
  }

  async function save() {
    const bad = slots.findIndex((s) => !s.ssid.trim());
    if (bad >= 0) {
      reject(bad, 'ssid', bad ? 'type its name or remove it' : 'type its name');
      return;
    }
    const size = (text) => new TextEncoder().encode(text).length;
    const short = slots.findIndex((s) => s.password && (size(s.password) < 8 || size(s.password) > 63));
    if (short >= 0) {
      reject(short, 'password', 'a password has 8 to 63 characters');
      return;
    }
    bar(false, 'Saving…');
    try {
      const res = await putJson('/api/config', { wifi: { ap: withSecret(slots[0]), networks: slots.slice(1).map(withSecret) } });
      if (!alive) return;
      slots = fromConfig(res.config.wifi);
      render();
      if (res.restartRequired) bar(false, 'Saved. Used after a restart.', 'ok', true);
      else bar(false, 'Saved', 'ok');
    } catch (e) {
      if (!alive) return;
      const at = /^wifi\.(?:ap|networks\[(\d+)\])\.(ssid|password)$/.exec(e.field || '');
      if (at) reject(at[1] === undefined ? 0 : Number(at[1]) + 1, at[2], `${at[2] === 'ssid' ? 'name' : 'password'}, ${e.reason}`);
      else bar(true, e.message, 'err');
    }
  }

  getJson('/api/config').then((data) => {
    if (!alive) return;
    slots = fromConfig(data.wifi);
    render();
  }).catch((e) => { if (alive) host.innerHTML = `<p class="err">${esc(e.message)}</p>`; });
  return () => { alive = false; };
}

/** Show or hide what was typed in the secret field before this button. */
export function toggleSecret(btn) {
  const field = btn.previousElementSibling;
  const show = field.type === 'password';
  field.type = show ? 'text' : 'password';
  btn.textContent = show ? 'Hide' : 'Show';
  btn.setAttribute('aria-label', show ? 'Hide password' : 'Show password');
}
