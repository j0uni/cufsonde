// Where a sonde comes down: an estimate made here, from its own movement and the wind.
// Pure functions, tested by test/cuf_predict_test.mjs. Heights are metres above the sea.
//
// Going down, a parachute falls at the speed at which drag and weight balance, so the speed
// follows the density of the air: v(h) = v0 * sqrt(rho0 / rho(h)). One measured speed gives v0,
// the speed at the ground. Sideways it drifts with the wind of each height.
import { rad, validPoint } from './hunt-model.js';

const M_PER_DEG = 111195;
const RHO0 = 1.225;
export const BURST_M = 30000;    /* a usual burst height, while the balloon is still going up */
/* And a usual landing speed. By SondeHub's list of launch sites it is about 5 m/s at most of them
 * but about 12 at many, also in Finland. Which one is not known before the burst: between. */
const LANDING_MS = 9;

/* What sondes do. With GPS trouble the speed may be anything. */
const CLIMB_MOST = 15;           /* m/s */
export const FALL_MOST = 30;     /* m/s, at sea level */

/** Density of the ICAO standard atmosphere, kg/m³. */
export function density(h) {
  if (h < 11000) {
    const t = 288.15 - 0.0065 * h;
    return RHO0 * (t / 288.15) ** 4.2559;
  }
  if (h < 20000) return 0.36392 * Math.exp(-(h - 11000) / 6341.6);
  const t = 216.65 + 0.001 * (h - 20000);
  return 0.08803 * (t / 216.65) ** -35.1632;
}

/** The speed at sea level of something that falls at `vs` (negative) at height `h`. */
export const groundSpeed = (vs, h) => -vs * Math.sqrt(density(h) / RHO0);

/**
 * A wind between known heights, straight from one to the next, and unchanged beyond the ends.
 * @param {Array<[number, number, number]>} rows height, towards east, towards north (m/s), by height
 */
export function windOf(rows) {
  return (h) => {
    if (!rows.length) return null;
    const i = rows.findIndex((r) => r[0] >= h);
    if (i === 0) return rows[0].slice(1);
    if (i < 0) return rows.at(-1).slice(1);
    const [a, b] = [rows[i - 1], rows[i]];
    const k = (h - a[0]) / (b[0] - a[0]);
    return [a[1] + (b[1] - a[1]) * k, a[2] + (b[2] - a[2]) * k];
  };
}

/**
 * What the sonde itself showed where it has been, the forecast elsewhere.
 * @param {Array<[number, number, number]>} seen rows of the sonde, one per `step` metres
 */
export function mixWind(seen, forecast, step = 500) {
  if (!forecast.length) return windOf(seen);
  const near = (h) => seen.some((r) => Math.abs(r[0] - h) < step * 1.5);
  return windOf([...seen, ...forecast.filter((r) => !near(r[0]))].sort((a, b) => a[0] - b[0]));
}

/**
 * @param {{lat: number, lon: number, alt: number, vs: number, climb?: number | null}} s `climb`: how
 *   fast it has gone up during the last minutes; one frame's `vs` swings too much for this
 * @param {(h: number) => [number, number] | null} wind
 * @param {{ground?: number, v0?: number}} opts height of the ground; speed at sea level if known
 * @returns {null | {lat: number, lon: number, seconds: number, path: Array<[number, number]>, burst: boolean}}
 *   `burst`: the balloon is still going up, so where it bursts is a guess
 */
export function predict(s, wind, { ground = 0, v0 } = {}) {
  if (!validPoint(s) || !Number.isFinite(s.alt) || !Number.isFinite(s.vs) || !wind(s.alt)) return null;
  const up = s.vs < -0.5 ? 0 : s.climb ?? s.vs;
  const rising = up > 0.5;
  if (up > CLIMB_MOST || (!rising && !(s.vs < -0.5))) return null;
  let { lat, lon, alt: h } = s;
  let seconds = 0;
  const path = [[lat, lon]];
  const drift = (dt, at) => {
    const [east, north] = wind(at);
    lat += (north * dt) / M_PER_DEG;
    lon += (east * dt) / (M_PER_DEG * Math.max(0.05, Math.cos(lat * rad)));
    seconds += dt;
    path.push([lat, lon]);
  };
  const STEP = 100;
  if (rising) {
    const top = Math.max(BURST_M, h + 1000);
    for (; h < top; h += STEP) drift(STEP / up, h + STEP / 2);
  }
  /* A burst balloon tumbles first and a wrong frame may say anything: keep to what sondes do. */
  const speed = rising ? LANDING_MS : Math.min(25, Math.max(1.5, v0 ?? groundSpeed(s.vs, h)));
  while (h > ground) {
    const dh = Math.min(STEP, h - ground);
    const mid = h - dh / 2;
    drift(dh / (speed * Math.sqrt(RHO0 / density(mid))), mid);
    h -= dh;
  }
  return { lat, lon, seconds, path, burst: rising };
}
