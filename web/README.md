# CUFSonde web UI

Vite source of the pages the receiver serves. It talks to the receiver's own JSON API,
documented in [`docs/API.md`](../docs/API.md), and loads nothing from other sites unless the user
chooses OpenStreetMap or the phone's GPS. Leaflet
(npm, BSD-2-Clause) and Leaflet.Marker.SlideTo (`src/vendor/`, Beer-ware) are bundled.

Colours, type, buttons and fields come from [`flasher/cuf.css`](../flasher/cuf.css), shared with the
install page. `src/main.js` has the page list, the radio
band and the save bar; `src/ui.js` the shared formats and sonde symbols; `src/panels/` one file
for each page.

## Develop without hardware

```bash
npm --prefix web ci
npm --prefix web run dev
```

Open the printed local URL. `/api` is answered by `mock/mock-api.mjs`: a descending RS41 that
moves and triggers the automatic descent lock, a DFM without position (unknown values), a
receiver with a configured fixed position, spectrum sweeps, config with write-only secrets.

Against a real receiver: `VITE_DEVICE=http://192.168.4.1 npm --prefix web run dev`.

## Build for the firmware

```bash
npm --prefix web run build
```

Writes `firmware/www/` (git-ignored): `index.html.gz` and hashed, gzipped files under
`assets/`. `scripts/pack-fw.mjs` prints the stored size and fails if it would not fit the
960 kB `storage` LittleFS partition with margin. Package it into a flasher image with
`python scripts/fw-package.py <target> --fs-dir firmware/www`.

`npm --prefix web run preview` serves that build on `http://127.0.0.1:4173` with the mock API
and the same static-file rules as the firmware (`mock/serve.mjs`).

## Tests

- `node test/cuf_hunt_test.mjs` — geometry and freshness rules (in `scripts/cuf-test.sh`).
- `node test/cuf_mock_api_test.mjs` — the mock against `docs/API.md` (in `scripts/cuf-test.sh`).
- `node test/cuf_webui_test.mjs` — the built UI in Chromium at 390×844 against the mock;
  needs Playwright (see `.github/workflows/cuf-tests.yml`).
