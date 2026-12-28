// Where a sonde is expected to come down, for the pages. Either the receiver has asked a Tawhiri
// server (`prediction.path` of the state), or it is worked out here (predict.js) from the wind
// the sonde has met and, if the receiver has fetched one, a forecast (`prediction.winds`).
import { getStore, ageOf, receiverPosition } from './live.js';
import { validPoint, distance } from './hunt-model.js';
import { predict, mixWind, BURST_M } from './predict.js';

const BURST = `Still going up: a burst at ${BURST_M / 1000} km is assumed.`;
/* Worked out once for a position and an answer of the server, not once a second. */
const results = new Map();

function own(s, forecast, answer) {
  const known = getStore().winds.get(s.ser) || { rows: new Map(), v0: null };
  const key = [s._posAt, answer, getStore().winds.get(s.ser)?.rows.size].join();
  let r = results.get(s.ser);
  if (!r || r.key !== key) {
    const rx = receiverPosition();
    const height = getStore().state.position.alt;
    /* The ground there: as the forecast has it, else as high as the receiver stands. */
    const ground = forecast ? forecast.ground : rx && Number.isFinite(height) ? Math.max(0, height) : 0;
    const rows = [...known.rows.values()].sort((x, y) => x[0] - y[0]);
    r = { key, ground, low: rows.length ? rows[0][0] : Infinity, place: predict(s, mixWind(rows, forecast ? forecast.winds : []), { ground, v0: known.v0 ?? undefined }) };
    results.set(s.ser, r);
  }
  return r;
}

/**
 * @returns {null | {lat: number, lon: number, path: Array<[number, number]>, left: number, basis: string}}
 *   `left`: seconds until the landing, negative when it should be down already;
 *   `basis`: what it is worked out from, in words. Null: nothing can be said.
 */
export function landingOf(s) {
  const state = getStore().state;
  const p = state && state.prediction;
  if (!p || p.type === 'off' || !validPoint(s)) return null;
  const mine = p.ser === s.ser;
  if (mine && p.path && p.path.length > 1) {
    const [lat, lon] = p.path.at(-1);
    /* Asked once a minute: leave out the part the sonde has done since. */
    const away = p.path.map(([a, b]) => distance(s, { lat: a, lon: b }));
    const path = p.path.slice(Math.min(away.indexOf(Math.min(...away)) + 1, p.path.length - 1));
    return { lat, lon, path, left: p.seconds - p.age - (Date.now() - p._at) / 1000,
      basis: `From the Tawhiri server.${p.burst ? ` ${BURST}` : ''}` };
  }
  const forecast = mine && p.winds && p.winds.length ? p : null;
  const r = own(s, forecast, forecast ? p._at : 0);
  if (!r.place) return null;
  const since = s._posAt == null ? ageOf(s) ?? 0 : (Date.now() - s._posAt) / 1000;
  const words = [forecast ? 'From the Open-Meteo wind forecast and the wind this sonde has met.'
    : r.low - r.ground > 1500 ? 'Rough: from the wind this sonde has met higher up. Nearer the ground it is not known yet.'
      : 'From the wind this sonde has met.'];
  if (mine && p.error) words.unshift(`The prediction server failed (${p.error}).`);
  if (r.place.burst) words.push(BURST);
  return { ...r.place, left: r.place.seconds - since, basis: words.join(' ') };
}

/** "in 12 min", "about now", "should be down since 5 min" */
export function landingTime(left) {
  if (left > 90) return `in ${left < 5400 ? `${Math.round(left / 60)} min` : `${(left / 3600).toFixed(1)} h`}`;
  return left > -90 ? 'about now' : `${left > -5400 ? `${Math.round(-left / 60)} min` : `${(-left / 3600).toFixed(1)} h`} ago, if it went as expected`;
}
