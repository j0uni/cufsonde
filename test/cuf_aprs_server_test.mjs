// SPDX-License-Identifier: GPL-3.0-or-later
// A real local TCP conversation using the firmware's pure packet and session code.
import assert from 'node:assert/strict';
import { execFile, execFileSync } from 'node:child_process';
import { once } from 'node:events';
import { mkdtempSync, rmSync } from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';

const loopback = '127.0.0.1';
const root = fileURLToPath(new URL('../', import.meta.url));
const work = mkdtempSync(join(os.tmpdir(), 'cuf-aprs-'));
const client = join(work, 'aprs-client');
const aprs = 'firmware/components/aprs';
const pass = String(process.pid % 10000).padStart(5, '0');
const connections = new Set();
const server = net.createServer();
try {
  execFileSync(process.env.CXX || 'c++', [
    '-std=c++20', '-Wall', '-Wextra', '-Werror', '-fno-exceptions', '-fno-rtti',
    `-I${aprs}/include`, '-Ifirmware/components/core/include',
    'firmware/test/aprs_loopback_client.cpp', `${aprs}/src/aprs_packet.cpp`, `${aprs}/src/aprs_session.cpp`, '-o', client,
  ], { cwd: root, stdio: 'inherit' });
  server.listen(0, loopback);
  await once(server, 'listening');
  const conversation = new Promise((resolve, reject) => {
    server.on('connection', (socket) => {
      if (connections.size !== 0) reject(new Error('Unexpected second APRS connection'));
      connections.add(socket);
      socket.on('error', reject);
      socket.on('close', () => connections.delete(socket));
      let pending = '';
      let lines = 0;
      let verified = false;
      socket.setEncoding('ascii');
      socket.write('# local APRS test');
      setTimeout(() => socket.write('\r\n'), 15);
      socket.on('data', (text) => {
        try {
          pending += text;
          assert.ok(pending.length <= 512, 'bounded APRS output');
          for (let end; (end = pending.indexOf('\n')) >= 0;) {
            assert.equal(pending[end - 1], '\r', 'use CRLF');
            const line = pending.slice(0, end - 1);
            pending = pending.slice(end + 1);
            ++lines;
            if (lines === 1) {
              assert.ok(line === `user N0TEST-11 pass ${pass} vers CUFSonde loopback-test`, 'exact login');
              socket.write('# logresp N0OTHER verified, server local\r\n');
              setTimeout(() => socket.write('# logresp N0TEST-11 veri'), 15);
              setTimeout(() => {
                verified = true;
                socket.write('fied, server local\r\n');
              }, 30);
            } else if (lines === 2) {
              assert.ok(verified, 'wait for verification before sending telemetry');
              assert.equal(line, "N0TEST-11>APRRDZ:;X0123456 *080203h1220.74S/15647.34WO285/027/A=003939!w'*!Clb=-3.2m/s p=850.2hPa t=-14.1C h=82.4% 403.511MHz Type=RS41 TxOff=1h50m rdzTTGOsonde");
            } else if (lines === 3) {
              assert.equal(line, '# CUFSonde');
              socket.end();
              resolve();
            } else {
              reject(new Error('Unexpected APRS line'));
            }
          }
        } catch (error) {
          reject(error);
        }
      });
    });
  });
  const finished = new Promise((resolve, reject) => {
    execFile(client, [String(server.address().port), pass], { timeout: 10_000 }, (error) => {
      if (error) reject(new Error('The local APRS client failed or timed out'));
      else resolve();
    });
  });
  const exchanged = await Promise.race([conversation.then(() => true), finished.then(() => false)]);
  assert.ok(exchanged, 'client closed before the login, object and keepalive arrived');
  await finished;
  console.log('APRS loopback server received login, verified sonde object and keepalive');
} finally {
  for (const socket of connections) socket.destroy();
  server.close();
  rmSync(work, { recursive: true, force: true });
}
