// Small shared pieces of the pages: number formats, the sonde symbols and label/value lines.
import { ageOf, isLost, positionAge, positionLags } from './live.js';

export const known = (v) => typeof v === 'number' && Number.isFinite(v);

export const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

/** A real minus sign; '—' when unknown. */
export const num = (v, digits = 0) => (known(v) ? v.toFixed(digits).replace('-', '−') : '—');

/** Whole number with thin spaces: 31 250. */
export const whole = (v) => num(v).replace(/\B(?=(\d{3})+$)/g, '\u202f');

export function metric(m) {
  if (!known(m)) return '—';
  return m < 1000 ? `${Math.round(m)} m` : `${(m / 1000).toFixed(m < 10000 ? 2 : 1)} km`;
}

export function span(sec) {
  if (!known(sec)) return '';
  if (sec < 60) return `${Math.floor(sec)} s`;
  if (sec < 3600) return `${Math.floor(sec / 60)} min`;
  if (sec < 86400) return `${Math.floor(sec / 3600)} h`;
  return `${Math.floor(sec / 86400)} d`;
}

/** What the latest SondeHub fetch brought; `f` is `receiver.finding`. */
export function nearbyNote(f) {
  if (f.importResult !== 'ok') return f.importResult ? `Nothing fetched from SondeHub: ${f.importResult}.` : 'SondeHub has not been asked yet.';
  const added = f.found < f.importCount ? `, ${f.found} not on your list` : '';
  return `${f.importCount} sonde${f.importCount === 1 ? '' : 's'} nearby${added}, asked ${span(f.importAge)} ago.`;
}

export const mhz = (f) => (known(f) ? `${f.toFixed(3)} MHz` : '');

/** Round length (1, 2 or 5 times a power of ten) that is at least `m` metres. */
export function roundLength(m) {
  const p = 10 ** Math.floor(Math.log10(m));
  return [1, 2, 5, 10].map((k) => k * p).find((v) => v >= m * 0.999);
}

/** "500 m", "2 km": for round lengths only. */
export const lengthLabel = (m) => (m < 1000 ? `${m} m` : `${m / 1000} km`);

/* Sonde symbols: readable without a legend. */
const SYMBOLS = {
  balloon: ['-12 -31 24 39', '<path d="M0 -8Q-2.5 -4.5 0 -1"/><ellipse cy="-19" rx="9" ry="11" class="f"/><rect x="-3.5" y="-1" width="7" height="7" class="f"/>'],
  chute: ['-14 -28 28 36', '<path d="M-13 -14 0 -2M0 -14V-2M13 -14 0 -2"/><path d="M-13 -14A13 10 0 0 1 13 -14Z" class="f"/><rect x="-3.5" y="-2" width="7" height="7" class="f"/>'],
};

/** Balloon going up, parachute coming down, open outline when the direction is not known. */
export function symbolOf(s) {
  const kind = known(s.vs) && s.vs < -0.5 ? 'chute' : 'balloon';
  return symbol(kind, !known(s.vs));
}

export function symbol(kind, open = false) {
  const [box, body] = SYMBOLS[kind];
  return `<svg class="sym${open ? ' sym-open' : ''}" viewBox="${box}" aria-hidden="true"><g class="halo">${body}</g>${body}</svg>`;
}

/** "3 s ago"; empty when the age is not known. */
export function heard(s) {
  const age = ageOf(s);
  return age == null ? '' : `${span(age)} ago`;
}

/** How old the shown values are: "3 s ago", "lost 4 min ago", "position 2 min old". */
export function freshness(s) {
  if (positionLags(s)) return `position ${span(positionAge(s))} old`;
  return isLost(s) && ageOf(s) != null ? `lost ${heard(s)}` : heard(s);
}

/** Fill a <dl class="lines">. Only text that changed is touched, so a selection survives. */
export function fillLines(dl, rows) {
  const names = rows.map((r) => r[0]).join('\n');
  if (dl._names !== names) {
    dl._names = names;
    dl.innerHTML = rows.map(([name]) => `<div><dt>${esc(name)}</dt><dd></dd></div>`).join('');
  }
  dl.querySelectorAll('dd').forEach((dd, i) => setText(dd, rows[i][1]));
}

export function setText(el, text) {
  if (el.textContent !== text) el.textContent = text;
}

export const back = (href, name) => `<a class="back" href="${href}"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="m14.5 5.5-6.5 6.5 6.5 6.5"/></svg>${name}</a>`;

/** Head of a page under Setup. `intro` is trusted markup. */
export const pageHead = (title, intro = '') =>
  `${back('#home', 'Setup')}<div class="page-head"><h1>${esc(title)}</h1>${intro ? `<p>${intro}</p>` : ''}</div>`;
