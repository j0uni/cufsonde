// Client for the CUFSonde HTTP API (docs/API.md). Same-origin only.
const TOKEN_KEY = 'cuf-token';

export class ApiError extends Error {
  constructor(message, status, code, field) {
    super(message);
    this.status = status;
    this.code = code;
    this.field = field;
    /** The receiver's own words, without the field path. */
    this.reason = message;
  }
}

/** Write token, kept for this tab only. Never stored in localStorage. */
export function getToken() {
  try { return sessionStorage.getItem(TOKEN_KEY) || ''; } catch { return ''; }
}
export function setToken(token) {
  try {
    if (token) sessionStorage.setItem(TOKEN_KEY, token);
    else sessionStorage.removeItem(TOKEN_KEY);
  } catch { /* private mode */ }
}

let asking = null;

/** Ask for the write token once, however many calls need it. Resolves to '' when cancelled. */
function askToken() {
  if (asking) return asking;
  asking = new Promise((resolve) => {
    const box = document.createElement('dialog');
    box.id = 'token-dialog';
    box.setAttribute('aria-labelledby', 'token-title');
    box.innerHTML = `<form method="dialog">
      <h2 id="token-title">Write token</h2>
      <p>This receiver asks for its write token for this request. It is kept until you close this tab.</p>
      <div class="field"><label for="token-input">Token</label><input id="token-input" type="password" autocomplete="off" maxlength="64"></div>
      <div class="actions"><button type="submit" class="primary grow">Continue</button><button type="button" id="token-cancel">Cancel</button></div>
    </form>`;
    document.body.appendChild(box);
    const input = box.querySelector('input');
    box.querySelector('#token-cancel').onclick = () => { input.value = ''; box.close(); };
    box.oncancel = () => { input.value = ''; };
    box.onclose = () => {
      asking = null;
      box.remove();
      resolve(input.value.trim());
    };
    box.showModal();
    input.focus();
  });
  return asking;
}

// Local UI calls have a finite deadline even when Wi-Fi disappears.
async function boundedFetch(url, options = {}) {
  const controller = new AbortController();
  const external = options.signal;
  const cancel = () => controller.abort();
  if (external?.aborted) cancel();
  else external?.addEventListener('abort', cancel, { once: true });
  const timeout = setTimeout(cancel, 4000);
  try {
    return await fetch(url, { ...options, signal: controller.signal });
  } finally {
    clearTimeout(timeout);
    external?.removeEventListener('abort', cancel);
  }
}

async function request(method, url, body, opts = {}, retried = false) {
  const headers = {};
  if (body !== undefined) headers['Content-Type'] = 'application/json';
  const token = getToken();
  if (token) headers.Authorization = `Bearer ${token}`;
  const res = await boundedFetch(url, {
    method,
    headers,
    credentials: 'same-origin',
    cache: 'no-store',
    body: body === undefined ? undefined : JSON.stringify(body),
    signal: opts.signal,
  });
  if (res.status === 401 && !retried) {
    setToken('');
    const entered = await askToken();
    if (entered) {
      setToken(entered);
      return request(method, url, body, opts, true);
    }
  }
  if (res.status === 204) return null;
  if (res.ok && opts.download) return res.blob();
  let data = null;
  try { data = await res.json(); } catch { /* not JSON */ }
  if (!res.ok) {
    const err = data && data.error;
    if (res.status === 401) setToken('');
    const reason = err ? err.message : `HTTP ${res.status}`;
    const failed = new ApiError(err && err.field ? `${err.field}: ${reason}` : reason, res.status, err ? err.code : '', err ? err.field : '');
    failed.reason = reason;
    throw failed;
  }
  return data;
}

export const getDownload = (url, opts) => request('GET', url, undefined, { ...opts, download: true });
export const getJson = (url, opts) => request('GET', url, undefined, opts);
export const putJson = (url, body) => request('PUT', url, body);
export const postJson = (url, body) => request('POST', url, body);

/**
 * POST /api/firmware or /api/pages. Resolves to {ok, version, build} once the receiver has
 * written and checked the file. XMLHttpRequest because fetch() reports no upload progress.
 * @returns {{done: Promise<object>, abort: () => void}}
 */
export function uploadFile(url, file, onProgress) {
  const xhr = new XMLHttpRequest();
  const done = new Promise((resolve, reject) => {
    xhr.open('POST', url);
    xhr.setRequestHeader('Content-Type', 'application/octet-stream');
    xhr.setRequestHeader('Authorization', `Bearer ${getToken()}`);
    xhr.upload.onprogress = (e) => { if (e.lengthComputable) onProgress(e.loaded, e.total); };
    xhr.onload = () => {
      let data = null;
      try { data = JSON.parse(xhr.responseText); } catch { /* not JSON */ }
      if (xhr.status === 200 && data) { resolve(data); return; }
      const err = data && data.error;
      reject(new ApiError(err ? err.message : `HTTP ${xhr.status}`, xhr.status, err ? err.code : ''));
    };
    xhr.onerror = () => reject(new ApiError('Connection lost during the upload', 0, 'network'));
    xhr.onabort = () => reject(new ApiError('Upload cancelled', 0, 'aborted'));
    xhr.send(file);
  });
  return { done, abort: () => xhr.abort() };
}

/** POST /api/control: {cmd:'scan'|'receive'|'spectrum'|'reboot', channel?, freq?, type?}. */
export const control = (command) => postJson('/api/control', command);

export const SONDE_TYPES = [
  ['RS41', 'RS41'],
  ['RS92', 'RS92'],
  ['DFM', 'DFM'],
  ['M10', 'M10'],
  ['M20', 'M20'],
  ['M10M20', 'M10/M20'],
  ['MP3H', 'MP3H'],
];

/** The channel type that decodes a sonde: "RS41-SGP" is RS41, "DFM17" is DFM. */
const channelType = (type) => (/^(RS41|RS92|DFM|M10|M20|MP3)/.exec(type || '')?.[0] || '').replace('MP3', 'MP3H');
export const canLock = (s) => Number.isFinite(s.freq) && !!channelType(s.type);
/** Stay on the frequency of this sonde. By frequency: the list may have changed since it was heard. */
export const lockTo = (s) => control({ cmd: 'receive', freq: s.freq, type: channelType(s.type) });

export function toast(msg, cls) {
  let el = document.getElementById('toast');
  if (!el) {
    el = document.createElement('div');
    el.id = 'toast';
    el.setAttribute('role', 'status');
    el.className = 'toast';
    document.body.appendChild(el);
  }
  el.textContent = msg;
  el.className = 'toast' + (cls ? ' ' + cls : '');
  clearTimeout(toast._t);
  toast._t = setTimeout(() => {
    if (el.parentNode) el.parentNode.removeChild(el);
  }, 2500);
}
