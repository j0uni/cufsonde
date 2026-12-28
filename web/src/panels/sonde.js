// One sonde in full: movement, its satellite receiver, reception, weather and the sonde itself.
import { copyCoords, validPoint, coords, distance, bearing, compass, elevation } from '../hunt-model.js';
import { canLock, lockTo, toast } from '../api.js';
import { subscribe, getStore, receiverPosition, isLost, lockedTo, positionAge, positionLags, positionCurrent } from '../live.js';
import { landingOf, landingTime } from '../landing.js';
import { back, known, num, whole, metric, span, heard, mhz, symbolOf, fillLines, setText } from '../ui.js';

const PAGE = `
  ${back('#decoder', 'Sondes')}
  <div class="sonde-head"><div class="sheet-sym"></div><h1 class="sheet-ser"></h1><p class="sonde-what"></p></div>
  <p id="sonde-none" hidden></p>
  <div id="sonde-body">
    <div class="actions"><a class="button primary grow" id="sonde-hunt">Hunt</a><button type="button" class="grow" id="sonde-lock"></button></div>
    <section class="block"><h2>Position and movement</h2>
      <div class="sonde-coords"><span class="coords"></span><button type="button" class="quiet" id="sonde-copy">Copy</button></div>
      <dl class="lines" data-part="move"></dl></section>
    <section class="block" id="sonde-gnss"><h2>GNSS</h2>
      <dl class="lines" data-part="gnss"></dl>
      <figure id="sonde-sats"><figcaption></figcaption><ul class="sats"></ul><p class="note"></p></figure></section>
    <section class="block"><h2>Reception</h2><dl class="lines" data-part="radio"></dl></section>
    <section class="block"><h2>Weather</h2><dl class="lines" data-part="weather"></dl></section>
    <section class="block"><h2>Sonde</h2><dl class="lines" data-part="device"></dl></section>
    <section class="block" id="sonde-links"><h2>Open elsewhere</h2><div class="links">
      <a data-link="geo">Map app</a>
      <a data-link="osm" target="_blank" rel="noopener">OpenStreetMap</a>
      <a data-link="google" target="_blank" rel="noopener">Google Maps</a>
      <a data-link="radiosondy" target="_blank" rel="noopener">radiosondy.info</a>
    </div></section>
  </div>`;

const pdopWord = (p) => (p <= 2 ? 'very good' : p <= 4 ? 'good' : p <= 8 ? 'fair' : 'poor');
const temp = (v, digits = 1) => known(v) && `${num(v, digits)} °C`;

/** Label and value rows per section. A value that is not known is left out. */
function sections(s, st) {
  const own = receiverPosition();
  const point = validPoint(s) ? s : null;
  const b = bearing(own, point);
  const up = elevation(own, st && st.position.alt, point);
  const landing = landingOf(s);
  const gnss = s.gnss || {};
  const x = s.rs41 || {};
  const clock = known(s.time) && !Number.isNaN(new Date(s.time * 1000).getTime()) && `${new Date(s.time * 1000).toISOString().replace('T', ' ').slice(0, 19)} UTC`;
  const rows = {
    move: [
      ['Altitude', known(s.alt) && `${whole(s.alt)} m`],
      ['Vertical speed', known(s.vs) && `${num(s.vs, 1)} m/s, ${s.vs < -0.5 ? 'coming down' : s.vs > 0.5 ? 'going up' : 'level'}`],
      ['Ground speed', known(s.hs) && `${num(s.hs, 1)} m/s${known(s.dir) ? ` towards ${compass(s.dir)}, ${num(s.dir)}°` : ''}`],
      ['From receiver', Number.isFinite(b) && `${metric(distance(own, point))} ${compass(b)}, ${Math.round(b)}° true`],
      ['Above horizon', known(up) && `${num(up, 1)}°`],
      ['Landing, estimated', landing && `${coords(landing)}, ${landingTime(landing.left)}`],
    ],
    gnss: [
      ['Satellites used', known(s.sats) && String(s.sats)],
      ['Position accuracy', known(gnss.pdop) && gnss.pdop > 0 && `PDOP ${num(gnss.pdop, 1)}, ${pdopWord(gnss.pdop)}`],
      ['Speed accuracy', known(gnss.speedAcc) && `±${num(gnss.speedAcc, 1)} m/s`],
      ['Position', !point ? 'Not received' : positionLags(s) ? `${span(positionAge(s))} old, newer frames had none` : `Received ${span(positionAge(s)) || 'an unknown time'} ago`],
      ['Sonde clock', clock],
    ],
    radio: [
      ['Frequency', known(s.freq) && `${mhz(s.freq)}${known(s.ch) ? `, channel ${s.ch}` : ''}`],
      ['Signal', known(s.rssi) && `${num(s.rssi, 1)} dBm`],
      ['Drift (AFC)', known(s.afc) && `${s.afc > 0 ? '+' : ''}${num(s.afc / 1000, 2)} kHz`],
      ['Frame', known(s.frame) && String(s.frame)],
      ['Latest try', { 0: 'Decoded', 1: 'No signal', 2: 'Damaged frame', 4: 'Decoded, no position' }[s.res]],
    ],
    weather: [
      ['Temperature', temp(s.temp)],
      ['Humidity', known(s.humidity) && `${num(s.humidity, 1)} %`],
      ['Pressure', known(s.pressure) && `${num(s.pressure, 1)} hPa`],
      ['Humidity sensor', temp(s.humidityTemp)],
    ],
    device: [
      ['Sonde id', s.id && s.id !== s.ser && s.id],
      ['Launch site', s.launchsite],
      ['Launch height', known(x.launchHeight) && x.launchHeight > 0 && `${x.launchHeight} m`],
      ['Battery', known(s.batt) && `${num(s.batt, 1)} V`],
      ['Transmits on', known(s.rs41TxMHz) && mhz(s.rs41TxMHz)],
      ['Transmit power', known(x.txPower) && `Level ${x.txPower}`],
      ['Electronics', temp(x.referenceTemp, 0)],
      ['CPU', temp(s.rs41CpuC, 0)],
      ['Radio', temp(s.rs41RadioC, 0)],
      ['Launch timer', known(s.launchKT) && `${s.launchKT} s`],
      ['Burst timer', known(s.burstKT) && `${s.burstKT} s`],
      ['Countdown', known(s.countKT) && `${s.countKT} s`],
      ['Stop after burst', known(x.burstKill) && (x.burstKill ? 'On' : 'Off')],
      ['Error flags', known(x.errorFlags) && x.errorFlags > 0 && `0x${x.errorFlags.toString(16).padStart(4, '0')}`],
      ['Firmware', known(s.rs41Firmware) && `${Math.floor(s.rs41Firmware / 10000)}.${Math.floor(s.rs41Firmware / 100) % 100}.${s.rs41Firmware % 100}`],
      ['Board', s.rs41Board],
      ['Board serial', x.mainboard],
      ['Pressure sensor', x.pressureSensor],
      ['Calibration', known(s.rs41CalibrationRows) && `${s.rs41CalibrationRows} of 51 rows`],
      ['Extra instrument', x.xdata],
    ],
  };
  for (const key of Object.keys(rows)) rows[key] = rows[key].filter((r) => r[1]);
  return rows;
}

/** One bar per satellite: number above, level as height. Outlined: measured too badly to be used. */
function satellites(gnss) {
  const db = gnss.levels !== 'status';
  const [low, high] = db ? [15, 51] : [0, 15];
  return [...gnss.satellites].sort((a, b) => a.prn - b.prn).map(({ prn, level, quality }) => {
    const bad = !known(level) || (known(quality) && quality < 4);
    const height = known(level) ? Math.max(4, Math.min(100, ((level - low) / (high - low)) * 100)) : 4;
    const words = `Satellite ${prn}, ${known(level) ? `${level}${db ? ' dB-Hz' : ' of 15'}` : 'no level'}${bad ? ', not usable' : ''}`;
    return `<li${bad ? ' class="bad"' : ''}><span class="vh">${words}</span><b aria-hidden="true">${known(level) ? level : '—'}</b><i aria-hidden="true"><i style="height:${height.toFixed(0)}%"></i></i><span aria-hidden="true">${prn}</span></li>`;
  }).join('');
}

export function mountSonde(root, ctx, ser) {
  root.innerHTML = PAGE;
  const $ = (q) => root.querySelector(q);
  setText($('h1'), ser || 'No sonde chosen');
  $('#sonde-hunt').href = `#hunt/${encodeURIComponent(ser)}`;
  const current = () => getStore().sondes.get(ser);

  function paint() {
    const store = getStore();
    const s = current();
    $('#sonde-body').hidden = !s;
    $('#sonde-none').hidden = !!s;
    if (!s) {
      setText($('#sonde-none'), store.state ? 'Not heard since the receiver started.' : 'Waiting for the receiver.');
      return;
    }
    const rx = store.state && store.state.receiver;
    const point = validPoint(s) ? s : null;
    const lost = isLost(s);
    const sym = symbolOf(s);
    const host = $('.sheet-sym');
    if (host._svg !== sym) { host.innerHTML = sym; host._svg = sym; }
    setText($('.sonde-what'), `${s.type || 'Unknown type'}, ${lost ? `lost ${heard(s)}` : `heard ${heard(s)}`}`);
    $('#sonde-hunt').hidden = !point;
    $('#sonde-hunt').classList.toggle('primary', !lost);
    $('#sonde-lock').hidden = !canLock(s) || lockedTo(rx, s);
    setText($('#sonde-lock'), `Lock to ${mhz(s.freq)}`);
    $('.actions').hidden = $('#sonde-hunt').hidden && $('#sonde-lock').hidden;
    $('.sonde-coords').hidden = !point;
    $('.sonde-coords').classList.toggle('old', !!point && !positionCurrent(s));
    setText($('.coords'), coords(point));

    const rows = sections(s, store.state);
    root.querySelectorAll('[data-part]').forEach((dl) => {
      const list = rows[dl.dataset.part];
      fillLines(dl, list);
      dl.closest('section').hidden = !list.length && !(dl.dataset.part === 'move' && point);
    });

    const sats = s.gnss && s.gnss.satellites;
    $('#sonde-sats').hidden = !sats || !sats.length;
    if (sats && sats.length) {
      const db = s.gnss.levels !== 'status';
      const html = satellites(s.gnss);
      const listEl = $('.sats');
      if (listEl._html !== html) { listEl.innerHTML = html; listEl._html = html; }
      setText($('#sonde-sats figcaption'), db ? 'Signal of each GPS satellite, dB-Hz' : 'Status of each GPS satellite, 0 to 15');
      setText($('#sonde-sats .note'), db ? 'Satellite number below the bar. Above 40 is strong. An outlined bar is too weak to be used.'
        : 'Satellite number below the bar. This sonde sends a status instead of a signal level. Satellites of other systems are not listed.');
    }

    const at = point ? `${s.lat},${s.lon}` : '';
    /* Plain links the user may follow when the phone has Internet; nothing is fetched. */
    const links = {
      geo: at && `geo:${at}?q=${at}`,
      osm: at && `https://www.openstreetmap.org/?mlat=${s.lat}&mlon=${s.lon}&zoom=14`,
      google: at && `https://www.google.com/maps/search/?api=1&query=${at}`,
      radiosondy: s.id && `https://radiosondy.info/sonde_archive.php?sondenumber=${encodeURIComponent(s.id)}`,
    };
    root.querySelectorAll('[data-link]').forEach((a) => {
      const href = links[a.dataset.link];
      a.hidden = !href;
      if (href && a.getAttribute('href') !== href) a.href = href;
    });
    $('#sonde-links').hidden = !at && !s.id;
  }

  $('#sonde-copy').onclick = (e) => { const s = current(); if (s) copyCoords(e.currentTarget, s); };
  $('#sonde-lock').onclick = async (e) => {
    const btn = e.currentTarget;
    const s = current();
    if (!s) return;
    btn.disabled = true;
    try { await lockTo(s); } catch (err) { toast(err.message, 'err'); } finally { btn.disabled = false; }
  };

  const unsubscribe = subscribe((store, what) => { if (what !== 'spectrum' && what !== 'ping') paint(); });
  const timer = setInterval(paint, 1000);
  paint();
  return () => { unsubscribe(); clearInterval(timer); };
}
