// SPDX-License-Identifier: GPL-3.0-or-later
import { getDownload, getJson } from '../api.js';
import { getStore, subscribe } from '../live.js';
import { pageHead, setText } from '../ui.js';

const route = (path) => path === '/' ? '#files' : `#files/${encodeURIComponent(path)}`;
const child = (path, name) => `${path === '/' ? '' : path}/${name}`;
const fileUrl = (path, name) => '/api/files' + child(path, name).split('/').map(encodeURIComponent).join('/');
const bytes = new Intl.NumberFormat(undefined, { style: 'unit', unit: 'byte' });

export function mountFiles(root, ctx, wanted) {
  const path = wanted || '/';
  root.innerHTML = `${pageHead('Files')}
    <div class="actions"><a class="button" id="files-up" hidden>Up one folder</a>
      <button type="button" id="files-refresh" hidden>Refresh</button></div>
    <p id="files-path" class="note"></p>
    <p id="files-status" class="note" role="status">Waiting for the receiver.</p>
    <nav id="files-list" class="menu" aria-label="SD card files"></nav>`;
  const up = root.querySelector('#files-up');
  const refresh = root.querySelector('#files-refresh');
  const status = root.querySelector('#files-status');
  const list = root.querySelector('#files-list');
  const controller = new AbortController();
  const options = { signal: controller.signal };
  let loaded = false;
  let busy = false;

  if (path !== '/') {
    up.href = route(path.slice(0, path.lastIndexOf('/')) || '/');
    up.hidden = false;
  }
  const where = root.querySelector('#files-path');
  setText(where, path);
  where.hidden = path === '/';

  function report(error) {
    if (controller.signal.aborted) return;
    setText(status, error.status === 404 ? 'No card or this path is no longer on the card.' : error.message);
  }

  async function download(entry) {
    setText(status, `Downloading ${entry.name}.`);
    try {
      const file = await getDownload(fileUrl(path, entry.name), options);
      if (controller.signal.aborted) return;
      const link = document.createElement('a');
      link.href = URL.createObjectURL(file);
      link.download = entry.name;
      link.click();
      setTimeout(() => URL.revokeObjectURL(link.href), 30_000);
      setText(status, '');
    } catch (error) {
      report(error);
    }
  }

  async function load() {
    if (busy) return;
    busy = true;
    refresh.disabled = true;
    list.replaceChildren();
    setText(status, 'Reading the card.');
    try {
      const { entries, more } = await getJson('/api/files?' + new URLSearchParams({ path }), options);
      if (controller.signal.aborted) return;
      for (const entry of entries) {
        const link = document.createElement('a');
        const name = document.createElement('b');
        const detail = document.createElement('span');
        name.textContent = entry.name;
        name.style.overflowWrap = 'anywhere';
        const date = Number.isFinite(entry.time) ? new Date(entry.time * 1000).toLocaleString() : '';
        detail.textContent = [entry.folder ? 'Folder' : bytes.format(entry.size), date].filter(Boolean).join(', ');
        if (entry.folder) {
          link.href = route(child(path, entry.name));
        } else {
          link.href = fileUrl(path, entry.name);
          link.download = entry.name;
          link.onclick = (event) => {
            event.preventDefault();
            download(entry);
          };
        }
        link.append(name, detail);
        list.append(link);
      }
      setText(status, more ? 'Showing the first 200 entries.' : entries.length ? '' : 'This folder is empty.');
    } catch (error) {
      report(error);
    } finally {
      busy = false;
      refresh.disabled = false;
    }
  }

  function ready() {
    const state = getStore().state;
    if (!state || loaded) return;
    if (state.feeds?.sd == null) {
      setText(status, 'This board has no SD card slot.');
      return;
    }
    loaded = true;
    refresh.hidden = false;
    load();
  }

  refresh.onclick = load;
  const unsubscribe = subscribe(ready);
  ready();
  return () => { unsubscribe(); controller.abort(); };
}
