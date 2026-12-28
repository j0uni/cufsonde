// SPDX-License-Identifier: GPL-3.0-or-later
// Firmware and restart: send firmware.bin or webui.bin over Wi-Fi, or restart the receiver.
import { control, getJson, putJson, toast, uploadFile } from '../api.js';
import { getStore, subscribe } from '../live.js';
import { pageHead } from '../ui.js';

const MAX_IMAGE = 0x180000;   // app slot, firmware/partitions.csv

export function mountFirmware(root, ctx, part) {
  root.innerHTML = `
    ${pageHead('Firmware and restart')}
    <section class="block" id="online-update">
      <dl class="lines"><div><dt>Installed</dt><dd id="fw-now">unknown</dd></div></dl>
      <h2>Automatic updates</h2>
      <p id="update-unsupported" hidden>This build cannot update itself.</p>
      <form id="update-settings" hidden>
        <div class="field"><label for="update-channel">Channel</label>
          <select id="update-channel"><option value="prod">Stable</option><option value="dev">Nightly</option></select>
        </div>
        <p id="update-nightly" class="muted" hidden>Nightly builds can be broken. They are checked every day.</p>
        <div class="check"><input id="update-auto" type="checkbox"><label for="update-auto">Update by itself</label></div>
        <div id="update-stable" class="field"><label for="update-days">Check for updates every</label>
          <div class="with-unit"><input id="update-days" type="text" inputmode="numeric" pattern="0?[1-9]|[12][0-9]|30" title="1 to 30" autocomplete="off" required><span>days</span></div></div>
        <button type="submit" id="update-save" disabled>Save update settings</button>
      </form>
      <div id="update-actions" hidden>
        <dl class="lines">
          <div><dt>Last check</dt><dd id="update-last">unknown</dd></div>
          <div><dt>Available</dt><dd id="update-available">unknown</dd></div>
        </dl>
        <div class="actions">
          <button type="button" id="update-check">Check now</button>
          <button type="button" class="primary" id="update-install" hidden>Install now</button>
        </div>
        <progress id="update-progress" max="100" aria-label="Download progress" hidden></progress>
        <p id="update-state" role="status"></p>
        <p id="update-error" role="status" class="err" hidden></p>
      </div>
    </section>
    <form id="fw-form">
      <div class="block">
        <h2>Upload update files</h2>
        <p>Send the <b>firmware.bin</b> made for this receiver. It restarts at the end. When the update is complete, send <b>webui.bin</b> from the same release: it brings these web pages up to date.</p>
        <p>Settings stay. Reception may have gaps meanwhile.</p>
        <p id="fw-locked" hidden>Updating is closed until the receiver has a write token. <a href="#config/access">Set a write token</a></p>
        <div class="field"><label for="fw-file">Update file</label><input id="fw-file" type="file" accept=".bin,application/octet-stream" disabled></div>
        <button type="submit" class="primary add" disabled>Send the update</button>
        <progress id="fw-progress" max="100" value="0" aria-label="Upload" hidden></progress>
        <p id="fw-status" role="status"></p>
      </div>
    </form>
    <section class="block" id="restart">
      <h2>Restart</h2>
      <p>Takes under a minute. Sondes heard so far are forgotten.</p>
      <button type="button" class="danger" id="restart-now">Restart the receiver</button>
      <p id="restart-status" role="status"></p>
    </section>`;

  let stopped = false;
  let pollTimer = null;
  const restartStatus = root.querySelector('#restart-status');
  const restartButton = root.querySelector('#restart-now');

  function say(text, cls) {
    restartStatus.textContent = text;
    restartStatus.className = cls;
  }

  /* The receiver is back when /api/state answers with a new bootId. */
  function waitForRestart(oldBoot) {
    const start = Date.now();
    async function poll() {
      let boot = null;
      try { boot = (await getJson('/api/state')).device.bootId; } catch { /* down or still booting */ }
      if (stopped) return;
      if (boot && boot !== oldBoot) {
        say('Running again.', 'ok');
        pollTimer = setTimeout(() => { if (!stopped) location.reload(); }, 1000);
        return;
      }
      if (Date.now() - start > 90000) {
        say('The receiver did not come back. Check its power and Wi-Fi.', 'err');
        restartButton.disabled = false;
        return;
      }
      pollTimer = setTimeout(poll, 1000);
    }
    pollTimer = setTimeout(poll, 1500);
  }

  restartButton.onclick = async () => {
    if (!confirm('Restart the receiver now?')) return;
    const { state } = getStore();
    restartButton.disabled = true;
    say('Restarting…', 'muted');
    try {
      await control({ cmd: 'reboot' });
      if (!stopped) waitForRestart(state ? state.device.bootId : null);
    } catch (e) {
      say(e.message, 'err');
      restartButton.disabled = false;
    }
  };

  const online = Object.fromEntries([...root.querySelectorAll('#online-update [id]')]
    .map((element) => [element.id.slice('update-'.length), element]));
  let dirty = false;
  let onlineBusy = false;
  let onlineError = '';
  let saved = null;
  let queued = null;

  function since(age) {
    if (age == null) return 'unknown';
    if (age < 60) return 'Just now';
    const [unit, scale] = age < 3600 ? ['minute', 60] : age < 86400 ? ['hour', 3600] : ['day', 86400];
    const count = Math.floor(age / scale);
    return `${count} ${unit}${count === 1 ? '' : 's'} ago`;
  }

  function paintOnline() {
    const { state } = getStore();
    if (!state) return;
    const update = state.update;
    const supported = !!update?.supported;
    online.unsupported.hidden = supported;
    online.settings.hidden = online.actions.hidden = !supported;
    if (!supported) return;
    const current = [update.channel, update.auto, update.intervalDays];
    if (saved && current.every((value, i) => value === saved[i])) saved = null;
    if (!dirty) {
      const [channel, automatic, interval] = saved ?? current;
      online.channel.value = channel;
      online.auto.checked = automatic;
      online.days.value = interval ?? 7;
    }
    const nightly = online.channel.value === 'dev';
    online.nightly.hidden = !nightly;
    online.stable.hidden = nightly;
    online.days.disabled = nightly || onlineBusy;
    online.channel.disabled = online.auto.disabled = onlineBusy;
    online.save.disabled = !dirty || onlineBusy;
    if (queued && update !== queued.snapshot &&
        (update.state !== queued.snapshot.state || update.checkedAge !== queued.snapshot.checkedAge ||
         update.available !== queued.snapshot.available || Date.now() >= queued.until)) queued = null;
    const busy = ['checking', 'downloading', 'installing', 'waiting'].includes(update.state);
    online.check.disabled = dirty || onlineBusy || !!queued || (busy && update.state !== 'waiting');
    online.install.hidden = !update.available;
    online.install.disabled = dirty || onlineBusy || !!queued || busy;
    online.last.textContent = since(update.checkedAge);
    const availability = update.noRelease ? 'No release yet' : update.checkedAge == null ? 'unknown' : 'None found';
    online.available.textContent = update.available ?? availability;
    online.progress.hidden = update.progress == null;
    if (update.progress != null) online.progress.value = update.progress;
    let message = '';
    if (queued) message = queued.message;
    else if (state.device?.trial) message = 'The receiver is checking the new firmware.';
    else if (update.state === 'checking') message = 'Checking for an update…';
    else if (update.state === 'downloading') message = 'Downloading…';
    else if (update.state === 'installing') message = update.pagesPending ? 'Installing the web pages…' : 'Installing the firmware…';
    else if (update.state === 'waiting' && !update.pagesPending) message = 'Waiting for reception to end or for Wi-Fi.';
    if (update.pagesPending) {
      message += `${message ? ' ' : ''}The web pages still need to be updated. The receiver will try again if needed.`;
    }
    online.state.textContent = message;
    online.error.textContent = onlineError || update.error || '';
    online.error.hidden = !online.error.textContent;
  }

  online.settings.oninput = () => { dirty = true; onlineError = ''; paintOnline(); };
  online.settings.onsubmit = async (event) => {
    event.preventDefault();
    onlineBusy = true;
    onlineError = '';
    const channel = online.channel.value;
    const auto = online.auto.checked;
    const patch = { channel, auto };
    if (channel === 'prod') patch.interval_days = Number(online.days.value);
    paintOnline();
    try {
      const { config } = await putJson('/api/config', { update: patch });
      saved = [config.update.channel, config.update.auto, config.update.interval_days];
      dirty = false;
    } catch (e) {
      onlineError = e.message;
    } finally {
      onlineBusy = false;
      if (!stopped) paintOnline();
    }
  };

  async function onlineCommand(cmd, message) {
    const snapshot = getStore().state?.update;
    onlineBusy = true;
    onlineError = '';
    paintOnline();
    try {
      await control({ cmd });
      queued = { snapshot, message, until: Date.now() + 6000 };
    } catch (e) {
      onlineError = e.message;
    } finally {
      onlineBusy = false;
      if (!stopped) paintOnline();
    }
  }
  online.check.onclick = () => onlineCommand('update_check', 'Check requested.');
  online.install.onclick = () => onlineCommand('update_install', 'Installation requested.');

  const fw = root.querySelector('#fw-form');
  const fwFile = fw.querySelector('#fw-file');
  const fwButton = fw.querySelector('button');
  const fwProgress = fw.querySelector('#fw-progress');
  const fwStatus = fw.querySelector('#fw-status');
  let upload = null;
  let fwTimer = null;
  let updating = false;

  function fwSay(text, cls) {
    fwStatus.textContent = text;
    fwStatus.className = cls;
  }

  function paintFirmware() {
    const state = getStore().state;
    const open = !!(state && state.auth.tokenRequired);
    if (state) {
      const { version, build, target } = state.device;
      root.querySelector('#fw-now').textContent = [version, build && `build ${build}`, target].filter(Boolean).join(', ');
    }
    fw.querySelector('#fw-locked').hidden = !state || open;
    fwFile.disabled = fwButton.disabled = !open || updating;
  }

  function fwEnd(text, cls) {
    updating = false;
    upload = null;
    fwProgress.hidden = true;
    fwSay(text, cls);
    paintFirmware();
  }

  /* The receiver keeps a new firmware only after it has run for a minute (device.trial). */
  function followUpdate(oldBoot, build) {
    const start = Date.now();
    async function poll() {
      let device = null;
      try { device = (await getJson('/api/state')).device; } catch { /* restarting */ }
      if (stopped) return;
      if (device && device.bootId !== oldBoot) {
        if (device.build !== build) {
          fwEnd('The new firmware did not work. The receiver went back to the previous one.', 'err');
          return;
        }
        if (!device.trial) {
          fwEnd(`Update complete: ${device.version}, build ${device.build}`, 'ok');
          return;
        }
        fwSay('The new firmware is running and being checked. Keep the power on for a minute.', 'muted');
      } else if (Date.now() - start > 90000) {
        fwEnd('The receiver did not come back. Check power and Wi-Fi.', 'err');
        return;
      }
      fwTimer = setTimeout(poll, 2000);
    }
    fwTimer = setTimeout(poll, 2000);
  }

  async function sendFirmware(file) {
    const head = new Uint8Array(await file.slice(0, 4).arrayBuffer());
    const pages = String.fromCharCode(...head) === 'CUFW';
    if ((head[0] !== 0xe9 && !pages) || file.size > MAX_IMAGE) {
      fwSay('This is not an update file. Choose firmware.bin or webui.bin, not the complete installer image (factory.bin).', 'err');
      return;
    }
    if (!confirm(pages ? `Install the web pages from ${file.name}?` : `Install ${file.name} and restart the receiver?`)) return;
    updating = true;
    paintFirmware();
    fwSay('Checking the write token…', 'muted');
    try {
      await getJson('/api/config');   // asks for the token when this tab does not have it
      const oldBoot = (await getJson('/api/state')).device.bootId;
      if (stopped) return;
      fwProgress.value = 0;
      fwProgress.hidden = false;
      upload = uploadFile(pages ? '/api/pages' : '/api/firmware', file, (sent, total) => {
        const percent = Math.floor((sent / total) * 100);
        fwProgress.value = percent;
        fwSay(percent < 100 ? `Sending ${percent} %` : 'Sent. The receiver is checking the file…', 'muted');
      });
      const result = await upload.done;
      upload = null;
      if (stopped) return;
      if (pages) {
        fwEnd('Web pages updated. Loading them…', 'ok');
        fwTimer = setTimeout(() => location.reload(), 1500);
        return;
      }
      fwProgress.hidden = true;
      fwSay('Installed. Restarting…', 'muted');
      followUpdate(oldBoot, result.build);
    } catch (e) {
      if (!stopped) fwEnd(`Not updated: ${e.message}`, 'err');
    }
  }

  fw.onsubmit = (e) => {
    e.preventDefault();
    if (updating) return;
    const file = fwFile.files[0];
    if (file) sendFirmware(file);
    else fwSay('Choose an update file first', 'err');
  };

  const leaving = (e) => { if (upload) e.preventDefault(); };
  window.addEventListener('beforeunload', leaving);
  const paint = () => { paintOnline(); paintFirmware(); };
  const unsubscribe = subscribe(paint);
  paint();
  if (part === 'restart') root.querySelector('#restart').scrollIntoView({ block: 'center' });

  return () => {
    stopped = true;
    clearTimeout(pollTimer);
    clearTimeout(fwTimer);
    unsubscribe();
    window.removeEventListener('beforeunload', leaving);
    if (upload) {
      upload.abort();
      toast('Upload cancelled', 'err');
    }
  };
}
