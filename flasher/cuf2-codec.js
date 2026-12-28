// SPDX-License-Identifier: GPL-3.0-or-later
// CUF2 USB set-up, browser side of the line format. The device side is
// firmware/components/net/src/provision_cuf2.cpp; the protocol is in docs/USB-SETUP.md.
//   !CUF2 PUT <byte length> <crc32 hex> <json>     -> CUF2 OK restart=0|1 | CUF2 ERR <code> ...
//   !CUF2 GET                                      -> CUF2 CONFIG <byte length> <crc32 hex> <json>
// Length and checksum are over the UTF-8 bytes of the JSON text: the console line also
// carries the receiver's log, so a line can arrive damaged.
const utf8 = new TextEncoder();

const TABLE = new Uint32Array(256).map((_, n) => {
  let c = n;
  for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1;
  return c >>> 0;
});

// CRC-32 as in zlib and PNG, of a byte array or of the UTF-8 form of a string.
export function crc32(data) {
  const bytes = typeof data === 'string' ? utf8.encode(data) : data;
  let c = 0xFFFFFFFF;
  for (const b of bytes) c = TABLE[(c ^ b) & 0xFF] ^ (c >>> 8);
  return (c ^ 0xFFFFFFFF) >>> 0;
}

const hex8 = n => n.toString(16).padStart(8, '0');

// The line that writes `patch` (an object in the settings schema). `bytes` is the JSON size
// the receiver counts against its limit ("max=" of CUF2 READY).
export function putLine(patch) {
  const json = JSON.stringify(patch), bytes = utf8.encode(json);
  return {line: `!CUF2 PUT ${bytes.length} ${hex8(crc32(bytes))} ${json}\n`, bytes: bytes.length};
}

// "CUF2 CONFIG <length> <crc> <json>" -> {config} or {damaged: 'format'|'length'|'crc'|'json'}.
export function parseConfig(message) {
  const m = /^CUF2 CONFIG (\d{1,6}) ([0-9a-fA-F]{8}) (.*)$/s.exec(message);
  if (!m) return {damaged: 'format'};
  const bytes = utf8.encode(m[3]);
  if (bytes.length !== Number(m[1])) return {damaged: 'length'};
  if (crc32(bytes) !== parseInt(m[2], 16)) return {damaged: 'crc'};
  try {
    const config = JSON.parse(m[3]);
    return config && typeof config === 'object' && !Array.isArray(config) ? {config} : {damaged: 'json'};
  } catch {
    return {damaged: 'json'};
  }
}

// "CUF2 OK restart=1" -> {ok: true, restart: true}
// "CUF2 ERR field mqtt.port out of range" -> {ok: false, code: 'field', path: 'mqtt.port', reason: 'out of range'}
// Anything else -> null.
export function parseReply(message) {
  const ok = /^CUF2 OK restart=([01])$/.exec(message);
  if (ok) return {ok: true, restart: ok[1] === '1'};
  const err = /^CUF2 ERR ([a-z-]+)(?: (\S+)(?: (.*))?)?$/.exec(message);
  if (!err) return null;
  return {ok: false, code: err[1], path: err[2] || '', reason: err[3] || ''};
}
