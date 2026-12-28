// Map view on the locally bundled Leaflet. The default layer asks nothing from anywhere: it draws
// north lines and distance rings around the receiver. An online basemap exists only as an explicit
// choice in the layer menu and is never remembered.
import * as L from 'leaflet';
import 'leaflet/dist/leaflet.css';
import '../vendor/leaflet-slideto.js';
import { subscribe, getStore, sondeList, receiverPosition, positionCurrent, phoneGpsState, phonePosition, togglePhoneGps } from '../live.js';
import { landingOf, landingTime } from '../landing.js';
import { validPoint, positionFresh, distance, bearing, compass, rad, minuteTrail } from '../hunt-model.js';
import { known, whole, metric, freshness, roundLength, lengthLabel, symbolOf, setText } from '../ui.js';

const MAX_TRAIL = 600;
const M_PER_DEG = 111195;

export function mountMap(root) {
  root.innerHTML = `<h1 class="vh">Map</h1><div class="cuf-map" id="cuf-map" role="application" aria-label="Map of sondes and receiver"></div>
    <div class="map-foot"><div><button type="button" id="map-gps">Use phone GPS</button>
      <span class="note" id="map-gps-note" role="status" hidden></span></div></div>
    <div class="map-foot"><div><b id="map-ser"></b><br><span id="map-info" class="note"></span></div><a class="button primary" id="map-hunt">Hunt</a></div>`;

  const map = L.map(root.querySelector('#cuf-map'), { zoomControl: false, attributionControl: true, worldCopyJump: true });
  L.control.zoom({ position: 'bottomright' }).addTo(map);
  map.attributionControl.setPrefix(false).setPosition('topleft');
  const offline = L.layerGroup().addTo(map);
  const osm = L.tileLayer('https://tile.openstreetmap.org/{z}/{x}/{y}.png', { maxZoom: 19, attribution: '© OpenStreetMap contributors' });
  const menu = L.control.layers({ 'Rings and north lines (offline)': offline, 'OpenStreetMap (needs internet)': osm }, {}, { collapsed: true }).addTo(map);
  /* Open by tap or Enter, close by a tap on the map. Leaflet also follows the hover, and on touch
   * screens the made-up "mouse left" can close the menu at once. (leaflet is pinned to 1.9.4) */
  L.DomEvent.off(menu.getContainer(), { mouseenter: menu._expandSafely, mouseleave: menu.collapse }, menu);
  L.control.scale({ imperial: false }).addTo(map);
  map.setView([55, 15], 4);

  /** @type {Map<string, {marker: any, trail: any, ahead: any, land: any, points: Array<[number, number]>, svg: string}>} */
  const tracks = new Map();
  let rxMarker = null;
  let phoneMarker = null;
  const gpsButton = root.querySelector('#map-gps');
  const gpsNote = root.querySelector('#map-gps-note');
  gpsButton.onclick = togglePhoneGps;
  let rx = null;
  let framed = false;

  /* Point `m` metres from `from` in direction `deg`; plenty exact for a label. */
  const offset = (from, m, deg) => [from.lat + (m * Math.cos(deg * rad)) / M_PER_DEG, from.lon + (m * Math.sin(deg * rad)) / (M_PER_DEG * Math.cos(from.lat * rad))];

  function drawGrid() {
    offline.clearLayers();
    if (!map.hasLayer(offline)) return;
    const view = map.getBounds().pad(0.15);
    const center = map.getCenter().wrap();
    const cos = Math.max(0.05, Math.cos(center.lat * rad));
    const step = roundLength((90 * 156543 * cos) / 2 ** map.getZoom());
    if (step > 500000) return;
    const anchor = rx || center;
    const dLon = step / (M_PER_DEG * cos);
    const lines = [];
    for (let lon = anchor.lon ?? anchor.lng, k = Math.ceil((view.getWest() - lon) / dLon); lon + k * dLon < view.getEast(); k += 1) {
      lines.push([[view.getSouth(), lon + k * dLon], [view.getNorth(), lon + k * dLon]]);
    }
    L.polyline(lines, { className: 'north', interactive: false }).addTo(offline);
    if (!rx) return;

    const inner = map.getBounds().pad(-0.08);
    const nearest = { lat: Math.min(view.getNorth(), Math.max(view.getSouth(), rx.lat)), lon: Math.min(view.getEast(), Math.max(view.getWest(), rx.lon)) };
    const corners = [view.getNorthWest(), view.getNorthEast(), view.getSouthWest(), view.getSouthEast()];
    const far = Math.max(...corners.map((c) => distance(rx, { lat: c.lat, lon: c.lng }) || 0));
    const toCenter = bearing(rx, { lat: center.lat, lon: center.lng }) ?? 90;
    for (let k = Math.max(1, Math.floor((distance(rx, nearest) || 0) / step)); k * step < far; k += 1) {
      L.circle([rx.lat, rx.lon], { radius: k * step, className: 'ring', fill: false, interactive: false }).addTo(offline);
      const spot = [90, 270, 180, 0, toCenter].map((deg) => offset(rx, k * step, deg)).find((ll) => inner.contains(ll));
      if (spot) L.marker(spot, { interactive: false, keyboard: false, icon: L.divIcon({ className: 'ring-tag', html: `<span>${lengthLabel(k * step)}</span>`, iconSize: [0, 0] }) }).addTo(offline);
    }
  }

  function paintFoot() {
    const s = sondeList().find(validPoint);
    const link = root.querySelector('#map-hunt');
    link.hidden = !s;
    root.querySelector('#map-ser').classList.toggle('plain', !s);
    setText(root.querySelector('#map-ser'), s ? s.ser : 'No sonde with a position yet');
    if (!s) { setText(root.querySelector('#map-info'), rx ? '' : 'The receiver position is not known either.'); return; }
    const b = bearing(rx, s);
    const landing = landingOf(s);
    setText(root.querySelector('#map-info'), [known(s.alt) && `${whole(s.alt)} m up`, Number.isFinite(b) && `${metric(distance(rx, s))} ${compass(b)}`, freshness(s), landing && `landing ${landingTime(landing.left)}`].filter(Boolean).join(', '));
    link.href = `#hunt/${encodeURIComponent(s.ser)}`;
  }

  /* The receiver's own GPS: its last minute. */
  const phoneLine = L.polyline([], { className: 'map-own-trail map-phone-trail', interactive: false }).addTo(map);
  const ownLine = L.polyline([], { className: 'map-own-trail', interactive: false }).addTo(map);

  function update() {
    const store = getStore();
    const focus = [];
    const receiver = receiverPosition();
    const gps = phoneGpsState();
    const phone = phonePosition();
    const pos = phone && (!receiver || phone.age <= 15) ? phone : receiver;
    setText(gpsButton, gps.active ? 'Stop phone GPS' : 'Use phone GPS');
    setText(gpsNote, gps.note);
    gpsNote.hidden = !gps.note;
    const moved = !!pos !== !!rx || (pos && rx && distance(pos, rx) > 5);
    rx = pos;
    if (receiver) {
      const ll = [receiver.lat, receiver.lon];
      if (!rxMarker) rxMarker = L.circleMarker(ll, { radius: 7, className: 'map-own', fillOpacity: 1 }).bindTooltip('').addTo(map);
      else rxMarker.setLatLng(ll);
      rxMarker.setTooltipContent(receiver.source);
      focus.push(ll);
    } else if (rxMarker) {
      rxMarker.remove();
      rxMarker = null;
    }

    if (phone) {
      const ll = [phone.lat, phone.lon];
      if (!phoneMarker) {
        phoneMarker = L.circleMarker(ll, { radius: 7, className: 'map-own', fillOpacity: 1 }).bindTooltip('Phone GPS').addTo(map);
        if (framed) map.panTo(ll);
      } else phoneMarker.setLatLng(ll);
      focus.push(ll);
    } else if (phoneMarker) {
      phoneMarker.remove();
      phoneMarker = null;
    }

    phoneLine.setLatLngs(minuteTrail(gps.trail, null).map((q) => [q.lat, q.lon]));
    ownLine.setLatLngs(minuteTrail(store.ownTrail, null).map((q) => [q.lat, q.lon]));

    for (const s of sondeList()) {
      if (!validPoint(s)) continue;   /* no position decoded: nothing to draw, never (0, 0) */
      const ll = [s.lat, s.lon];
      const svg = symbolOf(s);
      const icon = () => L.divIcon({ className: 'map-sym', html: svg, iconSize: [32, 44], iconAnchor: [16, 36] });
      let t = tracks.get(s.ser);
      if (!t) {
        t = { trail: L.polyline([], { className: 'map-trail', interactive: false }).addTo(map), ahead: L.polyline([], { className: 'map-ahead', interactive: false }).addTo(map), land: null, marker: L.marker(ll, { keyboard: false, icon: icon() }).addTo(map), points: [], svg };
        t.marker.on('click', () => { location.hash = `#hunt/${encodeURIComponent(s.ser)}`; });
        t.marker.bindTooltip('', { permanent: true, direction: 'right', offset: [14, -16], className: 'cuf-map-label' });
        tracks.set(s.ser, t);
      }
      if (t.svg !== svg) {
        t.svg = svg;
        t.marker.setIcon(icon());
      }
      const last = t.points.at(-1);
      if (!last || last[0] !== ll[0] || last[1] !== ll[1]) {
        if (positionFresh(s)) {
          t.points.push(ll);
          if (t.points.length > MAX_TRAIL) t.points.shift();
          t.trail.setLatLngs(t.points);
        }
        if (last) t.marker.slideTo(ll, { duration: 800 });
        else t.marker.setLatLng(ll);
      }
      t.marker.getElement().classList.toggle('old', !positionCurrent(s));
      t.marker.setTooltipContent(s.ser);
      const landing = landingOf(s);
      t.ahead.setLatLngs(landing ? [ll, ...landing.path] : []);
      if (landing) {
        const down = [landing.lat, landing.lon];
        if (t.land) t.land.setLatLng(down);
        else t.land = L.marker(down, { interactive: false, keyboard: false, icon: L.divIcon({ className: 'map-land', html: '<svg viewBox="0 0 20 20" aria-hidden="true"><path d="M3 3l14 14M17 3 3 17"/></svg>', iconSize: [20, 20], iconAnchor: [10, 10] }) }).addTo(map);
        focus.push(down);
      } else if (t.land) {
        t.land.remove();
        t.land = null;
      }
      focus.push(ll);
    }
    for (const [ser, t] of tracks) {
      if (!store.sondes.has(ser)) {
        t.marker.remove();
        t.trail.remove();
        t.ahead.remove();
        if (t.land) t.land.remove();
        tracks.delete(ser);
      }
    }

    if (!framed && focus.length) {
      framed = true;
      if (focus.length === 1) map.setView(focus[0], 11);
      else map.fitBounds(L.latLngBounds(focus).pad(0.3), { maxZoom: 14 });
    } else if (moved) {
      drawGrid();
    }
    paintFoot();
  }

  map.on('moveend baselayerchange', drawGrid);
  const unsubscribe = subscribe((store, what) => { if (!['spectrum', 'ping', 'receiver'].includes(what)) update(); });
  const timer = setInterval(update, 5000);
  /* The panel was hidden while Leaflet measured it. */
  const frame = requestAnimationFrame(() => {
    map.invalidateSize({ animate: false });
    update();
    drawGrid();
  });

  return () => {
    cancelAnimationFrame(frame);
    unsubscribe();
    clearInterval(timer);
    map.remove();
    root.textContent = '';
  };
}
