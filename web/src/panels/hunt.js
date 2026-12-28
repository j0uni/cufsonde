// Hunt: which way and how far, first; then a north-up diagram that needs no basemap.
import { subscribe, getStore, ageOf, sondeList, receiverPosition, positionAge, positionCurrent, phoneGpsState, phonePosition, togglePhoneGps } from '../live.js';
import { landingOf, landingTime } from '../landing.js';
import { validPoint, distance, bearing, compass, phase, addTrail, minuteTrail, coords, copyCoords, positionFresh, rad } from '../hunt-model.js';
import { esc, known, metric, whole, heard, span, roundLength, lengthLabel, setText } from '../ui.js';

const W = 360;
const H = 300;
const PAD = 46;

/* The sonde the user picked: kept from page to page, and when the receiver restarts. */
let chosen = '';

const TICKS = Array.from({ length: 24 }, (_, i) => `<path class="tick" d="M64 ${i % 6 ? 7 : 5}V${i % 6 ? 11 : 14}" transform="rotate(${i * 15} 64 64)"/>`).join('');

export function mountHunt(root, ctx, wanted) {
  root.innerHTML = `
    <div class="hunt-side">
      <h1 class="vh">Hunt</h1>
      <div class="field"><label for="hunt-target">Sonde</label><select id="hunt-target"><option value="">No sonde heard yet</option></select></div>
      <p id="hunt-status" class="hunt-status"></p>
      <div class="hunt-nav">
        <svg class="hunt-compass" viewBox="0 0 128 128" aria-hidden="true"><circle cx="64" cy="64" r="60"/>${TICKS}<text x="64" y="27" text-anchor="middle">N</text><g id="hunt-arrow" visibility="hidden"><path d="M64 32 81 98 64 86 47 98Z"/></g></svg>
        <div>
          <div id="hunt-distance" class="hunt-distance">—</div>
          <div id="hunt-bearing" class="hunt-bearing"></div>
          <div id="hunt-own" class="note"></div>
        </div>
      </div>
    </div>
    <figure class="hunt-map"><svg id="hunt-map" viewBox="0 0 ${W} ${H}" role="img" aria-label="Positions, north up"></svg><figcaption id="hunt-scale" class="note"></figcaption></figure>
    <div class="hunt-side">
      <section class="hunt-last" aria-labelledby="hunt-last-title">
        <div class="hunt-last-head"><h2 id="hunt-last-title">Last position received</h2><p class="note" id="hunt-posage"></p></div>
        <div class="sheet-row"><span id="hunt-coords" class="coords">—</span><button type="button" class="quiet" id="hunt-copy" disabled>Copy</button></div>
        <div class="actions" id="hunt-links">
          <a id="hunt-geo" class="button grow">Map app</a>
          <a id="hunt-navlink" class="button grow" rel="noopener" target="_blank">Directions</a>
          <a id="hunt-website" class="button grow" rel="noopener" target="_blank">sond.cuf.fi</a>
        </div>
      </section>
      <section class="hunt-last" id="hunt-landing" aria-labelledby="hunt-landing-title" hidden>
        <div class="hunt-last-head"><h2 id="hunt-landing-title">Estimated landing</h2><p id="hunt-landing-when"></p><p class="note" id="hunt-landing-basis"></p></div>
        <div class="sheet-row"><span id="hunt-landing-coords" class="coords"></span><button type="button" class="quiet" id="hunt-landing-copy">Copy</button></div>
        <div class="actions"><a id="hunt-landing-geo" class="button grow">Map app</a><a id="hunt-landing-nav" class="button grow" rel="noopener" target="_blank">Directions</a></div>
      </section>
      <div class="hunt-tools">
        <div class="actions"><button type="button" id="hunt-gps">Use phone GPS</button></div>
        <p id="hunt-gps-note" class="note" role="status" hidden></p>
      </div>
    </div>`;
  const $ = (s) => root.querySelector(s);
  const sel = $('#hunt-target');
  const svg = $('#hunt-map');
  const arrow = $('#hunt-arrow');
  if (wanted) chosen = wanted;
  let target = chosen;
  let own = null;
  let rx = null;
  let phone = null;
  let trail = [];
  let sondeTrail = [];
  let trailId = '';

  const current = () => getStore().sondes.get(target) || null;

  function paint() {
    const s = current();
    const point = validPoint(s) ? s : null;
    const age = ageOf(s);
    const b = bearing(own, point);
    setText($('#hunt-status'), !s && target ? `${target} has not been heard since the receiver started.`
      : !s ? 'The arrow appears when a sonde with a position is heard.'
      : [`${phase(s, age)}, heard ${heard(s) || 'at an unknown time'}`, known(s.alt) && `last altitude ${whole(s.alt)} m`].filter(Boolean).join(', '));
    setText($('#hunt-distance'), metric(distance(own, point)));
    setText($('#hunt-bearing'), Number.isFinite(b) ? `${compass(b)}, ${Math.round(b)}° true` : !point ? 'Sonde position unknown' : 'Own position unknown');
    arrow.setAttribute('visibility', Number.isFinite(b) ? 'visible' : 'hidden');
    if (Number.isFinite(b)) arrow.setAttribute('transform', `rotate(${b.toFixed(1)} 64 64)`);
    const apart = own && own === phone && rx && rx.moving ? distance(own, rx) : null;
    setText($('#hunt-own'), own
      ? [`From: ${own.source}`, known(own.accuracy) && `±${Math.round(own.accuracy)} m`, known(own.sats) && `${own.sats} satellites`,
        known(own.heading) && `moving ${compass(own.heading)}`, own.age > 5 && `position ${span(own.age)} old`,
        apart > 25 && `receiver ${metric(apart)} away`].filter(Boolean).join(', ')
      : 'Set the receiver position in Settings or use phone GPS to see the distance.');
    $('#hunt-distance').classList.toggle('old', !!point && !positionCurrent(s));
    setText($('#hunt-posage'), point ? `Received ${span(positionAge(s)) || 'an unknown time'} ago. The landing place may be some way off.` : 'None yet.');
    setText($('#hunt-coords'), point ? coords(point) : '—');
    $('#hunt-copy').disabled = !point;
    $('#hunt-links').hidden = !s;
    $('#hunt-geo').hidden = $('#hunt-navlink').hidden = !point;
    if (point) {
      const at = `${point.lat},${point.lon}`;
      $('#hunt-geo').href = `geo:${at}?q=${at}`;
      $('#hunt-navlink').href = `https://www.google.com/maps/dir/?api=1&destination=${at}`;
    }
    if (s) $('#hunt-website').href = `https://sond.cuf.fi/sondi/${encodeURIComponent(target)}`;
    const landing = point && landingOf(s);
    $('#hunt-landing').hidden = !landing;
    if (landing) {
      const far = distance(own, landing);
      const time = landingTime(landing.left);
      setText($('#hunt-landing-when'), [time[0].toUpperCase() + time.slice(1), known(far) && `${metric(far)} ${compass(bearing(own, landing))} of you`].filter(Boolean).join(', '));
      setText($('#hunt-landing-basis'), landing.basis);
      setText($('#hunt-landing-coords'), coords(landing));
      const at = `${landing.lat.toFixed(5)},${landing.lon.toFixed(5)}`;
      $('#hunt-landing-geo').href = `geo:${at}?q=${at}`;
      $('#hunt-landing-nav').href = `https://www.google.com/maps/dir/?api=1&destination=${at}`;
    }
    draw(point, landing);
  }

  /* Blue north lines and brown rings at one round spacing: measure by eye, as on a map. */
  function draw(p, landing) {
    const base = own || p;
    if (!base) {
      svg.innerHTML = `<path class="north" d="M60 0V${H}M180 0V${H}M300 0V${H}"/><text x="180" y="${H / 2}" text-anchor="middle">No positions yet</text>`;
      setText($('#hunt-scale'), '');
      return;
    }
    const local = (q) => [(q.lon - base.lon) * rad * 6371000 * Math.cos(base.lat * rad), (q.lat - base.lat) * rad * 6371000];
    /* Both positions, when the phone gives one and the receiver has its own GPS. */
    const second = own && own === phone && rx && rx.moving ? rx : null;
    const rxTrail = getStore().ownTrail;
    const pts = [...trail, ...rxTrail, ...sondeTrail, own, second, p, landing].filter(validPoint).map(local);
    const xs = pts.map((q) => q[0]);
    const ys = pts.map((q) => q[1]);
    const [x0, x1, y0, y1] = [Math.min(...xs), Math.max(...xs), Math.min(...ys), Math.max(...ys)];
    const scale = Math.min((W - 2 * PAD) / Math.max(x1 - x0, 60), (H - 2 * PAD) / Math.max(y1 - y0, 60));
    const px = ([x, y]) => [W / 2 + (x - (x0 + x1) / 2) * scale, H / 2 - (y - (y0 + y1) / 2) * scale];
    const at = (q) => px(local(q)).map((n) => n.toFixed(1));
    const [ox, oy] = px([0, 0]);
    const step = roundLength(52 / scale);
    const gap = step * scale;

    let north = '';
    for (let x = ox - Math.floor(ox / gap) * gap; x < W; x += gap) north += `M${x.toFixed(1)} ${H}V9m-3.5 7 3.5-7 3.5 7`;

    let rings = '';
    const far = Math.max(...[[0, 0], [W, 0], [0, H], [W, H]].map(([x, y]) => Math.hypot(x - ox, y - oy)));
    const away = bearing(own, p);
    for (let r = gap, k = 1; r < far && k < 14; r += gap, k += 1) {
      rings += `<circle class="ring" cx="${ox.toFixed(1)}" cy="${oy.toFixed(1)}" r="${r.toFixed(1)}"/>`;
      if (k > 1 && gap < 60 && k % 2) continue;
      for (const turn of [90, -90, 180, 135, -135]) {
        const a = ((away ?? 0) + turn) * rad;
        const [x, y] = [ox + Math.sin(a) * r, oy - Math.cos(a) * r];
        if (x < 26 || x > W - 26 || y < 26 || y > H - 12) continue;
        rings += `<text class="ring-label" x="${x.toFixed(1)}" y="${(y + 4).toFixed(1)}" text-anchor="middle">${lengthLabel(k * step)}</text>`;
        break;
      }
    }
    const line = (points, cls) => (points.length > 1 ? `<polyline class="${cls}" points="${points.map((q) => at(q).join()).join(' ')}"/>` : '');
    const ahead = landing ? [p, ...landing.path.map(([lat, lon]) => ({ lat, lon }))] : [];
    const name = (q, other, text) => {
      const [x, y] = at(q).map(Number);
      const below = other && at(other)[1] < y;
      return `<text x="${Math.min(W - 34, Math.max(34, x))}" y="${below ? y + 26 : y - 17}" text-anchor="middle">${text}</text>`;
    };
    /* A name only where it does not land on another one. */
    const clear = (q) => [own, p].filter(Boolean).every((o) => { const [a, b] = [at(q).map(Number), at(o).map(Number)]; return Math.hypot(a[0] - b[0], a[1] - b[1]) > 40; });
    /* The leg stops at the edge of the control circle. */
    let leg = '';
    if (own && p) {
      const [a, b] = [at(own).map(Number), at(p).map(Number)];
      const len = Math.hypot(b[0] - a[0], b[1] - a[1]);
      if (len > 24) leg = `<path class="hunt-leg" d="M${a} L${b.map((n, i) => (n - ((n - a[i]) / len) * 12).toFixed(1))}"/>`;
    }
    svg.innerHTML = `<path class="north" d="${north}"/>${rings}${line(ahead, 'hunt-ahead')}${line(sondeTrail, 'hunt-sonde-trail')}${line(rxTrail, 'hunt-own-trail')}${line(trail, 'hunt-own-trail')}${leg}`
      + (second ? `<circle class="hunt-own-dot second" cx="${at(second)[0]}" cy="${at(second)[1]}" r="6"/>${clear(second) ? name(second, own, 'Receiver') : ''}` : '')
      + (landing ? `<path class="hunt-land" d="M${at(landing).join(' ')}m-6-6 12 12m0-12-12 12"/>${clear(landing) ? name(landing, p, 'Landing') : ''}` : '')
      + (own ? `<circle class="hunt-own-dot" cx="${at(own)[0]}" cy="${at(own)[1]}" r="7"/>${name(own, p, own === phone ? 'You' : 'Receiver')}` : '')
      + (p ? `<circle class="hunt-target-dot" cx="${at(p)[0]}" cy="${at(p)[1]}" r="11"/><circle class="hunt-target-mid" cx="${at(p)[0]}" cy="${at(p)[1]}" r="2"/>${name(p, own, 'Sonde')}` : '');
    setText($('#hunt-scale'), `North up. Lines and rings every ${lengthLabel(step)}.${trail.length > 1 || rxTrail.length > 1 ? ' Blue line: the last minute.' : ''}${landing ? ' Dashed line to the cross: the estimated way down.' : ''}`);
  }

  function update() {
    const list = sondeList();
    const sondes = getStore().sondes;
    if (!chosen && !sondes.has(target)) {
      const lock = getStore().state && getStore().state.receiver.lockSer;
      target = sondes.has(lock) ? lock : list.length ? (list.find(validPoint) || list[0]).ser : '';
    }
    /* Sorted by serial: an open menu must not reorder itself under the finger. */
    const absent = target && !sondes.has(target) ? `<option value="${esc(target)}">${esc(target)}, not heard</option>` : '';
    const opts = absent + list.map((s) => `<option value="${esc(s.ser)}">${esc(s.ser)}${s.type ? `, ${esc(s.type)}` : ''}</option>`).sort().join('');
    if (sel.dataset.options !== opts) {
      sel.innerHTML = opts || '<option value="">No sonde heard yet</option>';
      sel.dataset.options = opts;
    }
    sel.value = target;
    if (trailId !== target) { sondeTrail = []; trailId = target; }
    const s = current();
    if (s && positionFresh(s)) sondeTrail = addTrail(sondeTrail, s);
    rx = receiverPosition();
    const gps = phoneGpsState();
    phone = phonePosition();
    trail = minuteTrail(gps.trail, null);
    own = phone && (!rx || phone.age <= 15) ? phone : rx;
    setText($('#hunt-gps'), gps.active ? 'Stop phone GPS' : 'Use phone GPS');
    setText($('#hunt-gps-note'), gps.note);
    $('#hunt-gps-note').hidden = !gps.note;
    paint();
  }

  sel.onchange = () => { chosen = target = sel.value; update(); };
  $('#hunt-copy').onclick = () => copyCoords($('#hunt-copy'), current());
  $('#hunt-landing-copy').onclick = () => copyCoords($('#hunt-landing-copy'), landingOf(current()));
  $('#hunt-gps').onclick = togglePhoneGps;

  const unsubscribe = subscribe((store, what) => { if (!['spectrum', 'ping', 'receiver'].includes(what)) update(); });
  const timer = setInterval(update, 1000);
  update();
  return () => {
    unsubscribe();
    clearInterval(timer);
  };
}
