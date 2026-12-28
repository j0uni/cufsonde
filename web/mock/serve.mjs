// SPDX-License-Identifier: GPL-3.0-or-later
// Serves the production build (firmware/www) the way the firmware does (docs/API.md "Static
// files": .gz first, hashed assets immutable, single-page fallback, CSP) plus the mock API.
// Usage: node web/mock/serve.mjs [port]   (loopback only; default port 0 = any free port)
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { createMock } from './mock-api.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
export const defaultRoot = path.resolve(here, '../../firmware/www');

const MIME = {
  '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8', '.json': 'application/json', '.svg': 'image/svg+xml',
  '.png': 'image/png', '.ico': 'image/x-icon', '.txt': 'text/plain; charset=utf-8',
};
const CSP = "default-src 'self'; img-src 'self' data: https:; style-src 'self' 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'";

function open(root, p) {
  for (const [suffix, gzip] of [['.gz', true], ['', false]]) {
    const file = path.join(root, p + suffix);
    if (fs.existsSync(file) && fs.statSync(file).isFile()) return { file, gzip };
  }
  return null;
}

function serveStatic(root, req, res) {
  let p = (req.url || '/').split(/[?#]/)[0];
  if (req.method !== 'GET') { res.writeHead(405); return res.end(); }
  if (!p.startsWith('/') || p.includes('..') || p.includes('//') || /[\\%\x00-\x1f]/.test(p) || p.length > 128) {
    res.writeHead(400); return res.end('bad path');
  }
  if (p === '/') p = '/index.html';
  let found = open(root, p);
  if (!found && !path.basename(p).includes('.')) { p = '/index.html'; found = open(root, p); }
  if (!found) { res.writeHead(404); return res.end('not found'); }
  const type = MIME[path.extname(p).toLowerCase()] || 'application/octet-stream';
  const headers = {
    'Content-Type': type,
    'Cache-Control': p.startsWith('/assets/') ? 'public, max-age=31536000, immutable' : 'no-cache',
    'X-Content-Type-Options': 'nosniff',
  };
  if (found.gzip) headers['Content-Encoding'] = 'gzip';
  if (type.startsWith('text/html')) headers['Content-Security-Policy'] = CSP;
  res.writeHead(200, headers);
  fs.createReadStream(found.file).pipe(res);
}

/** @returns {Promise<{url: string, mock: ReturnType<typeof createMock>, close: () => Promise<void>}>} */
export function startServer({ root = defaultRoot, port = 0, mockOptions = {} } = {}) {
  const mock = createMock(mockOptions);
  const server = http.createServer((req, res) => {
    mock.handle(req, res, () => serveStatic(root, req, res)).catch((e) => {
      if (!res.headersSent) res.writeHead(500);
      res.end(String(e));
    });
  });
  return new Promise((resolve, reject) => {
    server.on('error', reject);
    server.listen(port, '127.0.0.1', () => {
      resolve({
        url: `http://127.0.0.1:${server.address().port}`,
        mock,
        close: () => new Promise((done) => { mock.stop(); server.closeAllConnections(); server.close(() => done()); }),
      });
    });
  });
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const { url } = await startServer({ port: Number(process.argv[2] || 0) });
  console.log(`CUFSonde web UI build with mock API: ${url}`);
}
