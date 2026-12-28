// SPDX-License-Identifier: GPL-3.0-or-later
// flasher/provision-codec.js without a browser: the CUF1 line encoding and the field checks.
// That the firmware accepts these lines is tested with its own code: net_provision_test in
// scripts/cuf-test.sh and test/cuf_usb_setup_test.mjs.
import assert from 'node:assert/strict';
import {encode, keys, validate} from '../flasher/provision-codec.js';
import {crc32, parseConfig, parseReply, putLine} from '../flasher/cuf2-codec.js';

const p = Object.fromEntries(keys.map(k => [k, '']));
p.ssid = 'ä|x'; p.wifiPassword = 'a=b\n'; p.enabled = '1';
const s = encode(p);
assert.ok(s.startsWith('!CUF1|c3a47c78|613d620a|'));
assert.ok(s.endsWith('|31\n'));
assert.equal(s.split('|').length, 13);
assert.ok(!s.includes('a=b'));
assert.equal(encode({...p, backups: [{ssid: 'B', password: ''}]}).split('|').length, 15);

const good = {ssid: 'Käyttö', wifiPassword: 'salasana1', name: 'oh3-rx', lat: '60.5', lon: '-23.8', alt: '100', host: 'mqtt.example.org',
  port: '1883', user: 'u', mqttPassword: 'p', prefix: 'cufsonde/', enabled: '1', backups: [{ssid: 'Vara', password: ''}]};
assert.deepEqual(validate(good), {});
assert.deepEqual(validate({...good, enabled: '0', host: '', prefix: '', wifiPassword: ''}), {});
const bad = (change, ...fields) => assert.deepEqual(Object.keys(validate({...good, ...change})).sort(), fields.sort(), JSON.stringify(change));
bad({ssid: ''}, 'ssid');
bad({ssid: 'ä'.repeat(17)}, 'ssid');                      // 34 bytes
bad({ssid: 'a\tb'}, 'ssid');
bad({wifiPassword: 'short'}, 'wifiPassword');
bad({wifiPassword: 'x'.repeat(64)}, 'wifiPassword');
bad({name: ''}, 'name'); bad({name: 'has space'}, 'name'); bad({name: '-edge'}, 'name'); bad({name: 'x'.repeat(15)}, 'name');
bad({lat: ''}, 'lat'); bad({lat: '90.1'}, 'lat'); bad({lon: '1e2'}, 'lon'); bad({alt: '9001'}, 'alt'); bad({lat: '61,5'}, 'lat');
bad({host: 'mqtt://x'}, 'host'); bad({host: ''}, 'host'); bad({port: '0'}, 'port'); bad({port: '65536'}, 'port'); bad({port: '18.83'}, 'port');
bad({prefix: 'no-slash'}, 'prefix'); bad({prefix: 'a/#/'}, 'prefix'); bad({prefix: ''}, 'prefix');
bad({user: 'x'.repeat(64)}, 'user'); bad({mqttPassword: 'x\u007f'}, 'mqttPassword');
bad({backups: [{ssid: 'Käyttö', password: ''}]}, 'backup0.ssid');
bad({backups: [{ssid: 'A', password: ''}, {ssid: 'A', password: 'short'}]}, 'backup1.password', 'backup1.ssid');
bad({backups: Array.from({length: 9}, (_, i) => ({ssid: 'n' + i, password: ''}))}, 'backup8.ssid');
console.log('CUFSonde USB set-up codec: line encoding and 28 field-check cases passed');

// flasher/cuf2-codec.js: the CUF2 line format. The same checksum values are required of the
// firmware in firmware/test/app_cuf2_test.cpp.
assert.equal(crc32('123456789'), 0xCBF43926);
assert.equal(crc32('{}'), 0xA3A6BF43);
assert.equal(crc32(new Uint8Array(0)), 0);
assert.deepEqual(putLine({}), {line: '!CUF2 PUT 2 a3a6bf43 {}\n', bytes: 2});
const put = putLine({station: {name: 'ä\n'}});                       // bytes, not characters; one line
assert.equal(put.bytes, 27);
assert.ok(/^!CUF2 PUT 27 [0-9a-f]{8} \{"station":\{"name":"ä\\n"\}\}\n$/.test(put.line));
const cfg = '{"station":{"name":"ä"}}', head = `CUF2 CONFIG 25 ${crc32(cfg).toString(16).padStart(8, '0')} `;
assert.deepEqual(parseConfig(head + cfg), {config: {station: {name: 'ä'}}});
assert.deepEqual(parseConfig(`CUF2 CONFIG 25 ${crc32(cfg).toString(16).padStart(8, '0').toUpperCase()} ` + cfg), {config: {station: {name: 'ä'}}});
assert.deepEqual(parseConfig(head + cfg.slice(0, -1)), {damaged: 'length'});
assert.deepEqual(parseConfig(head + cfg.replace('ä', 'å')), {damaged: 'crc'});
assert.deepEqual(parseConfig(head + cfg.replace('ä', '\ufffd')), {damaged: 'length'});   // a byte lost inside a character
assert.deepEqual(parseConfig('CUF2 CONFIG 25 ' + cfg), {damaged: 'format'});
assert.deepEqual(parseConfig(`CUF2 CONFIG 2 ${crc32('[]').toString(16).padStart(8, '0')} []`), {damaged: 'json'});
assert.deepEqual(parseReply('CUF2 OK restart=0'), {ok: true, restart: false});
assert.deepEqual(parseReply('CUF2 OK restart=1'), {ok: true, restart: true});
assert.deepEqual(parseReply('CUF2 ERR crc'), {ok: false, code: 'crc', path: '', reason: ''});
assert.deepEqual(parseReply('CUF2 ERR too-large'), {ok: false, code: 'too-large', path: '', reason: ''});
assert.deepEqual(parseReply('CUF2 ERR field channels[2].freq_hz 395 to 410 MHz'), {ok: false, code: 'field', path: 'channels[2].freq_hz', reason: '395 to 410 MHz'});
assert.equal(parseReply('CUF2 OK'), null);
assert.equal(parseReply('CUF2 READY max=6144'), null);
console.log('CUFSonde USB set-up codec: CUF2 checksum, PUT line, CONFIG and reply parsing passed');
