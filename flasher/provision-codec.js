// SPDX-License-Identifier: GPL-3.0-or-later
// CUF1 USB set-up request, browser side. The device side is cuf::parseProvision in
// firmware/components/core/include/cuf/provision.hpp; the limits below are that parser's.
//   !CUF1|<hex>|<hex>|...   one field per key below, then up to eight (ssid, password) pairs,
//   each field the lowercase hex of its UTF-8 bytes.
export const keys = ['ssid', 'wifiPassword', 'name', 'lat', 'lon', 'alt', 'host', 'port', 'user', 'mqttPassword', 'prefix', 'enabled'];
export const MAX_BACKUPS = 8;

const utf8 = new TextEncoder();
const bytes = v => utf8.encode(String(v ?? ''));
const hex = v => Array.from(bytes(v), b => b.toString(16).padStart(2, '0')).join('');

export function encode(values) {
  return '!CUF1|' + [...keys.map(k => values[k] ?? ''), ...(values.backups || []).flatMap(b => [b.ssid, b.password])]
    .map(hex).join('|') + '\n';
}

const control = v => Array.from(bytes(v)).some(b => b < 32 || b === 127);
const decimal = (v, lo, hi) => /^-?\d{1,6}(\.\d{1,12})?$/.test(v) && Number(v) >= lo && Number(v) <= hi;

function text(v, max, what) {
  if (bytes(v).length > max) return `${what} is too long: at most ${max} bytes (letters like ä count as two).`;
  if (control(v)) return `${what} has a character that cannot be sent (tab or other control character).`;
  return '';
}
function ssid(v) {
  if (!v) return 'Give the name of the Wi-Fi network.';
  return text(v, 32, 'The network name');
}
function wifiPassword(v) {
  const n = bytes(v).length;
  if (n && (n < 8 || n > 63)) return 'A Wi-Fi password has 8 to 63 characters. Leave it empty only for an open network.';
  return text(v, 63, 'The password');
}

// What the receiver would refuse, as {field: message}. Empty object: the request is acceptable.
// Backup fields are named "backup<N>.ssid" and "backup<N>.password", N from 0.
export function validate(values) {
  const v = Object.fromEntries(keys.map(k => [k, String(values[k] ?? '')])), bad = {};
  const set = (field, message) => { if (message && !bad[field]) bad[field] = message; };

  set('ssid', ssid(v.ssid));
  set('wifiPassword', wifiPassword(v.wifiPassword));

  if (!v.name) set('name', 'Give the station a name.');
  else if (!/^[A-Za-z0-9-]{1,14}$/.test(v.name)) set('name', 'Use 1 to 14 letters a–z, digits or hyphens. No spaces or other characters.');
  else if (v.name.startsWith('-') || v.name.endsWith('-')) set('name', 'The name cannot start or end with a hyphen.');

  if (!decimal(v.lat, -90, 90)) set('lat', 'Latitude is a number from -90 to 90, for example 60.1699.');
  if (!decimal(v.lon, -180, 180)) set('lon', 'Longitude is a number from -180 to 180, for example 24.9384.');
  if (!decimal(v.alt, -500, 9000)) set('alt', 'Altitude is a number from -500 to 9000 metres.');

  if (bytes(v.host).length > 63) set('host', 'The broker address is too long: at most 63 characters.');
  else if (!/^[A-Za-z0-9.-]*$/.test(v.host)) set('host', 'Give a host name or an IPv4 address, without mqtt:// and without a port.');
  if (!/^\d{1,5}$/.test(v.port) || Number(v.port) < 1 || Number(v.port) > 65535) set('port', 'The port is a number from 1 to 65535. MQTT normally uses 1883.');
  set('user', text(v.user, 63, 'The user name'));
  set('mqttPassword', text(v.mqttPassword, 63, 'The password'));
  set('prefix', text(v.prefix, 63, 'The topic prefix'));
  if (v.prefix && /[+#]/.test(v.prefix)) set('prefix', 'The topic prefix cannot contain + or #.');
  else if (v.prefix && !v.prefix.endsWith('/')) set('prefix', 'The topic prefix must end with a slash, for example cufsonde/{station}/.');
  if (v.enabled !== '0' && v.enabled !== '1') set('enabled', 'MQTT is either on or off.');
  if (v.enabled === '1') {
    if (!v.host) set('host', 'MQTT is switched on, so the broker address is needed.');
    if (!v.prefix) set('prefix', 'MQTT is switched on, so the topic prefix is needed.');
  }

  const backups = values.backups || [], seen = new Set([v.ssid]);
  backups.forEach((b, i) => {
    const name = String(b.ssid ?? '');
    if (i >= MAX_BACKUPS) set(`backup${i}.ssid`, `At most ${MAX_BACKUPS} more networks fit.`);
    set(`backup${i}.ssid`, ssid(name));
    if (name && seen.has(name)) set(`backup${i}.ssid`, 'This network is already in the list.');
    seen.add(name);
    set(`backup${i}.password`, wifiPassword(String(b.password ?? '')));
  });
  return bad;
}
