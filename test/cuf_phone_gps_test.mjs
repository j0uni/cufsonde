// SPDX-License-Identifier: GPL-3.0-or-later
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { runInNewContext } from 'node:vm';
import { phoneGpsState, phonePosition, togglePhoneGps } from '../web/src/live.js';

const helper = readFileSync(new URL('../flasher/locate.html', import.meta.url), 'utf8');
const script = helper.match(/<script>([\s\S]*?)<\/script>/)[1];
for (const tag of ['script', 'style']) {
  const block = helper.match(new RegExp(`<${tag}>([\\s\\S]*?)</${tag}>`))[1];
  assert.ok(helper.includes(`${tag}-src 'sha256-${createHash('sha256').update(block).digest('base64')}'`));
}
assert.ok(helper.includes("connect-src 'none'"));

function visit(fragment) {
  const elements = new Map();
  const messages = [];
  let started = 0;
  let cleared = 0;
  let fix, failure;
  const window = { opener: { postMessage: (...args) => messages.push(args) },
    addEventListener() {}, close() {} };
  window.top = window;
  runInNewContext(script, {
    URL, window, location: { hash: fragment },
    document: { querySelector: (id) => {
      if (!elements.has(id)) elements.set(id, { disabled: true });
      return elements.get(id);
    } },
    navigator: { geolocation: {
      watchPosition: (receive, fail) => { ++started; fix = receive; failure = fail; return 0; },
      clearWatch: (id) => { assert.equal(id, 0); ++cleared; },
    } },
  });
  assert.equal(started, 0, 'geolocation requires a tap');
  assert.equal(messages.length, 0);
  return { elements, messages,
    fix: (data) => fix(data), fail: (code) => failure({ code }), cleared: () => cleared };
}

for (const origin of ['http://192.168.4.1', 'http://10.2.3.4:8080', 'http://172.31.0.1',
  'http://test.local', 'http://one.two.local', 'http://localhost:3000']) {
  const page = visit('#' + encodeURIComponent(origin));
  assert.equal(page.elements.get('#address').textContent, origin);
  page.elements.get('#share').onclick();
  page.fix({ coords: { latitude: 0, longitude: 2, accuracy: 3, heading: NaN, speed: null, altitude: null } });
  assert.equal(page.messages[0][1], origin);
  assert.equal(page.messages[0][0].heading, null);
  page.fail(3);   // a lost fix does not end the sharing
  assert.equal(page.messages[1][0].error, 'unavailable');
  assert.equal(page.cleared(), 0);
  page.fail(1);
  assert.equal(page.messages[2][0].error, 'denied');
  assert.equal(page.cleared(), 1);
}
for (const origin of ['https://192.168.4.1', 'http://172.32.0.1', 'http://192.169.4.1', 'http://127.0.0.1',
  'http://[::1]', 'http://localhost.test', 'http://localhost/', 'http://-test.local', 'http://test.local.',
  'http://test.local?x', 'http://test.local#x', 'http://x@10.0.0.1', 'http://012.0.0.1', 'http://10.2.3.4:65536']) {
  assert.equal(visit('#' + encodeURIComponent(origin)).elements.get('#share').disabled, true, origin);
}
assert.equal(visit('#%Q').elements.get('#share').disabled, true);

const listeners = new Map();
let pop = null;
let opened = null;
globalThis.location = { protocol: 'http:', origin: 'http://192.168.4.1' };
globalThis.window = {
  open: (url) => { opened = new URL(url); return pop; },
  addEventListener: (type, fn) => listeners.set(type, fn),
  removeEventListener: (type) => listeners.delete(type),
};
togglePhoneGps();
assert.equal(phoneGpsState().note, 'The phone GPS window was blocked.');
pop = { closed: false, close() { this.closed = true; } };
togglePhoneGps();
assert.equal(decodeURIComponent(opened.hash.slice(1)), location.origin);
const data = { type: 'cuf-phone-gps', lat: 0, lon: 12, accuracy: 4, heading: null, speed: 0, alt: -5 };
const deliver = (overrides = {}) => listeners.get('message')({ origin: opened.origin, source: pop, data, ...overrides });
deliver({ origin: 'https://wrong.test' });
deliver({ source: {} });
deliver({ data: { ...data, lat: 91 } });
deliver({ data: { ...data, lon: '12' } });
deliver({ data: { ...data, accuracy: -1 } });
deliver({ data: { ...data, heading: Infinity } });
deliver({ data: { ...data, speed: NaN } });
deliver({ data: { ...data, alt: '3' } });
assert.equal(phonePosition(), null);
deliver();
assert.equal(phonePosition().lat, 0);
assert.equal(phonePosition().alt, -5);
deliver({ data: { type: data.type, error: 'unavailable' } });
assert.equal(phoneGpsState().active, true);
assert.ok(phoneGpsState().note.includes('Still trying'));
assert.equal(phonePosition().lat, 0, 'the last fix is kept and ages');
deliver();
assert.equal(phoneGpsState().note, '');
deliver({ data: { type: data.type, error: 'denied' } });
assert.equal(phoneGpsState().note, 'Location permission was denied.');
assert.equal(pop.closed, true);
assert.equal(phonePosition(), null);
assert.equal(listeners.has('message'), false);
pop = { closed: false };
togglePhoneGps();
pop.closed = true;
await new Promise((resolve) => setTimeout(resolve, 600));
assert.equal(phoneGpsState().note, 'The phone GPS window was closed.');
assert.equal(listeners.has('message'), false);
console.log('Phone GPS helper and message validation passed');
