import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { defineConfig } from 'vite';
import { createMock } from './mock/mock-api.mjs';

const __dirname = path.dirname(fileURLToPath(import.meta.url));

/** Real receiver for `npm run dev`: VITE_DEVICE=http://192.168.4.1. Unset = built-in mock. */
function deviceTarget() {
  let t = process.env.VITE_DEVICE || '';
  if (!t) return null;
  if (!/^https?:\/\//i.test(t)) t = `http://${t}`;
  return t.replace(/\/$/, '');
}

/** Dev only: answer /api from mock/mock-api.mjs (docs/API.md) so no hardware is needed. */
function mockApi() {
  return {
    name: 'cuf-mock-api',
    apply: 'serve',
    configureServer(server) {
      const mock = createMock({ updateSupported: true });
      server.middlewares.use((req, res, next) => {
        mock.handle(req, res, next).catch(next);
      });
      server.httpServer?.on('close', () => mock.stop());
    },
  };
}

/** Production only: a classic deferred script instead of type=module. */
function classicScript() {
  return {
    name: 'classic-script',
    transformIndexHtml: {
      order: 'post',
      handler(html, ctx) {
        if (ctx.server) return html;
        return html
          .replace(/\s+type="module"/g, '')
          .replace(/\s+crossorigin(?:="[^"]*")?/g, '')
          .replace(/<script src="([^"]+\.js)"><\/script>/, '<script defer src="$1"></script>');
      },
    },
  };
}

export default defineConfig(({ command }) => {
  const target = deviceTarget();
  if (command === 'serve') console.log(target ? `[vite] /api -> ${target}` : '[vite] /api -> built-in mock');
  return {
    root: '.',
    base: '/',
    plugins: [classicScript(), ...(target ? [] : [mockApi()])],
    build: {
      /* The firmware's LittleFS image is made from this directory (git-ignored). */
      outDir: path.resolve(__dirname, '../firmware/www'),
      emptyOutDir: true,
      cssCodeSplit: false,
      assetsInlineLimit: 100000,
      modulePreload: false,
      target: 'es2018',
      rollupOptions: {
        input: 'index.html',
        output: {
          format: 'iife',
          /* Content hash in every name under /assets/: served as immutable. */
          entryFileNames: 'assets/app.[hash].js',
          chunkFileNames: 'assets/app.[hash].js',
          assetFileNames: 'assets/app.[hash][extname]',
          inlineDynamicImports: true,
        },
      },
    },
    server: {
      /* The receiver rejects writes whose Origin is not its own host; the dev proxy speaks for
       * the developer, so the browser's localhost Origin is dropped. */
      proxy: target
        ? { '/api': { target, changeOrigin: true, configure: (proxy) => proxy.on('proxyReq', (r) => r.removeHeader('origin')) },
            '^/(live|dynamic)\\.kml$': { target, changeOrigin: true } }
        : undefined,
    },
  };
});
