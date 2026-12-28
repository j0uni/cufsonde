// SPDX-License-Identifier: GPL-3.0-or-later
// The landing estimate (web/src/predict.js) against cases that can be worked out by hand.
import assert from 'node:assert/strict';
import { density, groundSpeed, windOf, mixWind, predict } from '../web/src/predict.js';
import { distance, bearing } from '../web/src/hunt-model.js';

const near = (got, want, by, what) => assert.ok(Math.abs(got - want) <= by, `${what}: ${got}, expected ${want} ± ${by}`);

// ICAO table values.
for (const [h, rho] of [[0, 1.225], [5000, 0.7364], [10000, 0.4135], [11000, 0.3639], [15000, 0.1948], [20000, 0.0880], [25000, 0.0395], [30000, 0.0180]]) {
  near(density(h) / rho, 1, 0.01, `density at ${h} m`);
}
near(groundSpeed(-5 * Math.sqrt(1.225 / density(20000)), 20000), 5, 1e-9, 'speed brought down to the ground');

// Between heights, beyond them, and with nothing known.
const wind = windOf([[1000, 0, 10], [3000, 20, 0]]);
assert.deepEqual([wind(0), wind(2000), wind(9000)], [[0, 10], [10, 5], [20, 0]]);
assert.equal(windOf([])(500), null);

// No wind: straight down. The time is the integral of dh / v(h).
const start = { lat: 60, lon: 24, alt: 10000, vs: -5 * Math.sqrt(1.225 / density(10000)) };
const calm = predict(start, windOf([[0, 0, 0]]));
assert.ok(distance(start, calm) < 0.01 && !calm.burst);
let seconds = 0;
for (let h = 5; h < 10000; h += 10) seconds += 10 / (5 * Math.sqrt(1.225 / density(h)));
near(calm.seconds, seconds, 1, 'time to fall');

// Even wind of 10 m/s towards east: ten metres for each second.
const east = predict(start, windOf([[0, 10, 0]]));
near(distance(start, east), 10 * east.seconds, 10 * east.seconds * 0.003, 'drift');
near(bearing(start, east), 90, 0.5, 'direction');
assert.ok(predict(start, windOf([[0, 10, 0]]), { ground: 2000 }).seconds < east.seconds);
assert.equal(predict({ ...start, alt: 150 }, windOf([[0, 10, 0]]), { ground: 200 }).seconds, 0, 'already down');

// Going up: to 30 km at the present speed, then down.
const up = predict({ ...start, alt: 20000, vs: 5 }, windOf([[0, 0, 0]]));
assert.ok(up.burst && up.seconds > 2000 + 1500 && up.seconds < 2000 + 5000);

// One frame says anything; the mean of the last minutes counts. Not after the burst.
const rise = (s) => predict({ ...start, alt: 20000, ...s }, windOf([[0, 0, 0]]));
assert.equal(rise({ vs: 7.4, climb: 5 }).seconds, up.seconds);
assert.equal(rise({ vs: 0.2, climb: 5 }).seconds, up.seconds);
assert.equal(rise({ vs: 5, climb: null }).seconds, up.seconds);
assert.ok(!rise({ vs: -30, climb: 5 }).burst);
assert.equal(rise({ vs: 150, climb: 5 }).seconds, up.seconds);
assert.equal(rise({ vs: 150, climb: null }), null, 'no balloon rises so');

// Nothing is said when something needed is missing.
for (const bad of [{ vs: null }, { alt: null }, { lat: null }, { vs: 0.1 }]) assert.equal(predict({ ...start, ...bad }, windOf([[0, 1, 1]])), null);
assert.equal(predict(start, windOf([])), null);
// A frame with a mad speed does not give a mad time.
assert.ok(predict({ ...start, vs: -0.6 }, windOf([[0, 0, 0]])).seconds < 10000 / 1.5 + 1);

// The sonde's own wind where it has been, the forecast elsewhere.
const mixed = mixWind([[5250, 1, 0], [5750, 2, 0]], [[100, 9, 9], [5500, 50, 50], [9000, 7, 7]]);
assert.deepEqual([mixed(50), mixed(5500), mixed(9000)], [[9, 9], [1.5, 0], [7, 7]]);
assert.deepEqual(mixWind([[5250, 1, 0]], [])(100), [1, 0]);

console.log('landing estimate: all checks passed');
