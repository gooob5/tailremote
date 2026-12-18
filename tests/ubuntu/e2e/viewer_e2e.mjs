// End-to-end test: real TailRemote web viewer (Chromium) <-> Ubuntu host.
//
// Drives the unmodified viewer in web/ against a running `tailremote up`
// and checks results against ground truth on the host side:
//   - WebRTC connects, H.264 frames decode at the display size
//   - pointer / button / wheel / keyboard reach a real GTK app (input oracle)
//   - clipboard round trip, file upload to Downloads
//   - virtual display create / stream / remove
//   - browser reload and host restart recovery
//
// Env: TR_URL (http://127.0.0.1:7442), TR_TOKEN, TR_ORACLE_LOG, TR_HOME,
//      CHROME (browser with H.264), TR_RESTART_CMD (shell cmd that restarts host)
import { chromium } from 'playwright';
import { execSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const URL0 = process.env.TR_URL || 'http://127.0.0.1:7442';
const TOKEN = process.env.TR_TOKEN || 'abc123';
const ORACLE = process.env.TR_ORACLE_LOG || '';
const HOME = process.env.TR_HOME || process.env.HOME;
const results = [];
let failures = 0;

function check(cond, name, detail = '') {
  results.push({ ok: !!cond, name, detail });
  if (!cond) failures++;
  console.log(`${cond ? 'ok' : 'FAIL'} - ${name}${detail ? ' (' + detail + ')' : ''}`);
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function oracleEvents() {
  if (!ORACLE || !fs.existsSync(ORACLE)) return [];
  return fs.readFileSync(ORACLE, 'utf8').split('\n').filter(Boolean).map((l) => JSON.parse(l));
}

async function waitFor(fn, ms, step = 100) {
  const end = Date.now() + ms;
  while (Date.now() < end) {
    const v = await fn();
    if (v) return v;
    await sleep(step);
  }
  return null;
}

async function videoState(page) {
  return page.evaluate(async () => {
    const v = document.getElementById('screen');
    let decoded = 0, codec = '', fps = 0;
    const pc = window.__trTestPc;
    if (pc) {
      const stats = await pc.getStats();
      stats.forEach((s) => {
        if (s.type === 'inbound-rtp' && s.kind === 'video') {
          decoded = s.framesDecoded || 0;
          fps = s.framesPerSecond || 0;
          const c = s.codecId && stats.get(s.codecId);
          if (c) codec = c.mimeType + ' ' + (c.sdpFmtpLine || '');
        }
      });
    }
    return { w: v?.videoWidth || 0, h: v?.videoHeight || 0, decoded, codec, fps };
  });
}

async function audioState(page) {
  return page.evaluate(async () => {
    const pc = window.__trTestPc;
    const out = { packets: 0, energy: 0, codec: '' };
    if (!pc) return out;
    const stats = await pc.getStats();
    stats.forEach((s) => {
      if (s.type === 'inbound-rtp' && s.kind === 'audio') {
        out.packets = s.packetsReceived || 0;
        out.energy = s.totalAudioEnergy || 0;
        const c = s.codecId && stats.get(s.codecId);
        if (c) out.codec = c.mimeType;
      }
    });
    return out;
  });
}

// 16-bit mono WAV, 440 Hz sine at half scale.
function sineWav(seconds, rate = 48000) {
  const n = seconds * rate, buf = Buffer.alloc(44 + n * 2);
  buf.write('RIFF', 0); buf.writeUInt32LE(36 + n * 2, 4); buf.write('WAVEfmt ', 8);
  buf.writeUInt32LE(16, 16); buf.writeUInt16LE(1, 20); buf.writeUInt16LE(1, 22);
  buf.writeUInt32LE(rate, 24); buf.writeUInt32LE(rate * 2, 28); buf.writeUInt16LE(2, 32);
  buf.writeUInt16LE(16, 34); buf.write('data', 36); buf.writeUInt32LE(n * 2, 40);
  for (let i = 0; i < n; i++) buf.writeInt16LE(Math.round(16000 * Math.sin(2 * Math.PI * 440 * i / rate)), 44 + i * 2);
  return buf;
}

async function api(page, p, method = 'GET', body) {
  return page.evaluate(async ({ p, method, body }) => {
    const r = await fetch(p, {
      method,
      headers: body ? { 'Content-Type': 'application/json' } : {},
      body: body ? JSON.stringify(body) : undefined,
      cache: 'no-store',
    });
    let j = null;
    try { j = await r.json(); } catch {}
    return { status: r.status, json: j };
  }, { p, method, body });
}

const browser = await chromium.launch({
  executablePath: process.env.CHROME || undefined,
  args: ['--autoplay-policy=no-user-gesture-required', '--use-fake-ui-for-media-stream'],
});
const ctx = await browser.newContext({ viewport: { width: 1280, height: 720 } });
// Expose the viewer's RTCPeerConnection for stats (no viewer code changes).
await ctx.addInitScript(() => {
  const Orig = window.RTCPeerConnection;
  window.__trPcCount = 0;
  window.RTCPeerConnection = function (...a) {
    const pc = new Orig(...a);
    window.__trTestPc = pc;
    window.__trPcCount++;
    return pc;
  };
  window.RTCPeerConnection.prototype = Orig.prototype;
  Object.setPrototypeOf(window.RTCPeerConnection, Orig);
  // Record host -> viewer data-channel messages (clipboard push etc.).
  window.__trDcMsgs = [];
  window.__trDcs = [];
  const origCreate = Orig.prototype.createDataChannel;
  Orig.prototype.createDataChannel = function (...a) {
    const dc = origCreate.apply(this, a);
    window.__trDcs.push(dc);
    dc.addEventListener('message', (e) => {
      try { if (typeof e.data === 'string') window.__trDcMsgs.push(JSON.parse(e.data)); } catch {}
    });
    return dc;
  };
});
const page = await ctx.newPage();
const consoleErrors = [];
page.on('console', (m) => { if (m.type() === 'error') consoleErrors.push(m.text()); });
const http404 = [];
let restarting = false;
const expectedHttpErrors = new Set();
page.on('response', (r) => {
  if (r.status() < 400 || r.status() === 401) return;
  const p = new URL(r.url()).pathname;
  // After a host restart the viewer's old session id is gone: 404s on it are expected.
  if (restarting && r.status() === 404 && p.startsWith('/api/sessions/')) return;
  if (expectedHttpErrors.has(p) && r.request().method() === 'POST') return;
  // The deliberate bad-token download probe below.
  if (r.status() === 404 && p === '/api/files/download' && new URL(r.url()).searchParams.get('token') === '0'.repeat(32)) return;
  http404.push(r.status() + ' ' + p);
});

// ---- 1. connect ----
const t0 = Date.now();
await page.goto(`${URL0}/t/${TOKEN}`);
const st = await waitFor(async () => {
  const s = await videoState(page);
  return s.decoded >= 1 && s.w > 0 ? s : null;
}, 20000);
check(st, 'video decodes after connect', st ? `${st.w}x${st.h} ${st.codec} in ${Date.now() - t0} ms` : 'timeout');
const status = (await api(page, '/api/status')).json;
const primary = status?.displays?.find((d) => d.primary) || status?.displays?.[0];
if (process.env.TR_EXPECT_BACKEND) {
  check(status?.desktopBackend === process.env.TR_EXPECT_BACKEND, `desktop backend is ${process.env.TR_EXPECT_BACKEND}`,
    String(status?.desktopBackend));
} else {
  console.log(`# desktop backend: ${status?.desktopBackend}`);
}
// The host may downscale to the negotiated H.264 level (tr_capture_fit_size);
// the decoded size must match what the host reports and keep the aspect ratio.
const sess0 = status?.sessions?.[0];
check(st && sess0 && st.w === sess0.width && st.h === sess0.height, 'decoded size equals host encode size',
  sess0 ? `${sess0.width}x${sess0.height}` : 'no session');
check(primary && st && Math.abs(st.w / st.h - primary.width / primary.height) < 0.02, 'aspect ratio preserved',
  primary ? `display ${primary.width}x${primary.height}` : 'no display');
check(st && /H264/.test(st.codec), 'negotiated H.264', st?.codec);
const sess = status?.sessions?.[0];
check(sess && sess.encoder, 'status reports session encoder', sess?.encoder);

// ---- 2. input ----
const box = await page.locator('#screen').boundingBox();
if (ORACLE) {
  // GNOME's focus-stealing prevention leaves a freshly mapped window
  // unfocused; click it through the viewer first, like a user would.
  let focused = false;
  for (let i = 0; i < 6 && !focused; i++) {
    await page.mouse.click(box.x + box.width * 0.6, box.y + box.height * 0.6);
    focused = !!(await waitFor(async () => {
      const ev = oracleEvents();
      const lastFocus = ev.filter((e) => e.ev === 'focus-in' || e.ev === 'focus-out').pop();
      return lastFocus && lastFocus.ev === 'focus-in';
    }, 1500));
  }
  if (process.env.TR_SHOTS) {
    await page.screenshot({ path: `${process.env.TR_SHOTS}/after-focus-click.png` });
    await new Promise((r) => setTimeout(r, 400));
    await page.screenshot({ path: `${process.env.TR_SHOTS}/after-focus-click-400ms.png` });
  }
  check(focused, 'oracle window focused by a viewer click');
}
const before = oracleEvents().length;
if (ORACLE) {
  await page.mouse.move(box.x + box.width * 0.25, box.y + box.height * 0.25);
  await page.mouse.move(box.x + box.width * 0.5, box.y + box.height * 0.5, { steps: 5 });
  await sleep(300);
  await page.mouse.down();
  await page.mouse.up();
  await page.mouse.down({ button: 'right' });
  await page.mouse.up({ button: 'right' });
  await sleep(200);
  await page.mouse.wheel(0, 240);
  await sleep(300);
  await page.mouse.wheel(240, 0);
  await sleep(300);
  await page.locator('#stage').focus();
  await page.keyboard.type('hi2'); // physical keys: shift state comes from real Shift events
  await page.keyboard.press('Enter');
  await page.keyboard.down('Shift');
  await page.keyboard.press('KeyA');
  await page.keyboard.up('Shift');
  await page.keyboard.press('Control+KeyB');
  await sleep(800);
  const ev = oracleEvents().slice(before);
  const mot = ev.filter((e) => e.ev === 'motion');
  const last = mot[mot.length - 1];
  const ex = Math.round((primary?.width || 0) * 0.5), ey = Math.round((primary?.height || 0) * 0.5);
  check(last && Math.abs(last.x - ex) <= 3 && Math.abs(last.y - ey) <= 3, 'pointer lands at mapped position',
    last ? `got ${last.x},${last.y} want ${ex},${ey}` : 'no motion');
  check(ev.some((e) => e.ev === 'press' && e.button === 1) && ev.some((e) => e.ev === 'release' && e.button === 1),
    'left click delivered');
  check(ev.some((e) => e.ev === 'press' && e.button === 3), 'right click delivered');
  const sc = ev.filter((e) => e.ev === 'scroll');
  check(sc.length > 0 && sc.some((e) => e.dy > 0 || e.direction === 1), 'wheel scroll down delivered',
    `${sc.length} events ${JSON.stringify(sc.map((e) => [e.direction, e.dx, e.dy]))}`);
  check(sc.some((e) => e.dx > 0 || e.direction === 3), 'wheel scroll right delivered',
    JSON.stringify(sc.map((e) => [e.direction, e.dx, e.dy])));
  check(!sc.some((e) => e.dy < 0 || e.dx < 0 || e.direction === 0 || e.direction === 2),
    'no scroll in the opposite direction', JSON.stringify(sc.map((e) => [e.direction, e.dx, e.dy])));
  const typed = ev.filter((e) => e.ev === 'keydown').map((e) => e.char || `<${e.keyval}>`).join('');
  check(typed.includes('hi2'), 'typed text delivered', JSON.stringify(typed));
  check(ev.some((e) => e.ev === 'keydown' && e.keyval === 'Return'), 'Enter delivered');
  check(ev.some((e) => e.ev === 'keydown' && e.keyval === 'A' && (e.state & 1)), 'Shift+A delivered as A with Shift');
  check(ev.some((e) => e.ev === 'keydown' && e.keyval === 'b' && (e.state & 4)), 'Ctrl+B delivered with Control');
  const downs = ev.filter((e) => e.ev === 'keydown').length, ups = ev.filter((e) => e.ev === 'keyup').length;
  check(downs === ups, 'no stuck keys (downs == ups)', `${downs}/${ups}`);
}

// ---- 2a. game input: raw relative motion and position-free buttons ----
// Frames as web/input-sender.js sends them in game mode (pointer lock), put
// on the viewer's own input channel.
if (ORACLE && status?.relativePointer) {
  const sendFrame = (bytes, label = 'input') => page.evaluate(({ bytes, label }) => {
    const dc = window.__trDcs.find((d) => d.label === label && d.readyState === 'open');
    if (!dc) return false;
    dc.send(new Uint8Array(bytes));
    return true;
  }, { bytes, label });
  const le16 = (n) => [n & 0xff, (n >> 8) & 0xff];
  const start = oracleEvents().length;
  const ex = Math.round((primary?.width || 0) * 0.5), ey = Math.round((primary?.height || 0) * 0.5);
  const sent = await sendFrame([0x40, 0, ...le16(30), ...le16(20)]);
  await sendFrame([0x40, 0, ...le16(-10), ...le16(0)]);
  await sleep(400);
  await sendFrame([0x41, 1, 1]); // middle button down, no move
  await sendFrame([0x41, 1, 0]);
  await sleep(400);
  const ev = oracleEvents().slice(start);
  const mot = ev.filter((e) => e.ev === 'motion').pop();
  check(sent && mot && Math.abs(mot.x - (ex + 20)) <= 2 && Math.abs(mot.y - (ey + 20)) <= 2,
    'relative motion moves the pointer by the sent deltas', mot ? `got ${mot.x},${mot.y} want ${ex + 20},${ey + 20}` : 'no motion');
  const mid = ev.filter((e) => (e.ev === 'press' || e.ev === 'release') && e.button === 2);
  // (The oracle logs every press twice, absolute clicks too, so count pairs.)
  const presses = mid.filter((e) => e.ev === 'press').length, releases = mid.length - presses;
  check(presses > 0 && presses === releases && mid.every((e) => Math.abs(e.x - (ex + 20)) <= 2 && Math.abs(e.y - (ey + 20)) <= 2),
    'game button press and release, pointer not moved', JSON.stringify(mid));
  // Back to the centre for the checks below.
  await sendFrame([0x40, 0, ...le16(-20), ...le16(-20)]);
} else if (ORACLE) {
  console.log(`# relative pointer not offered by this backend (${status?.desktopBackend})`);
}

// ---- 2a''. game mode in the viewer: Game button, pointer lock, mouse -> relative ----
if (ORACLE && status?.relativePointer) {
  const shown = await page.evaluate(() => !document.getElementById('gameButton').hidden);
  check(shown, 'Game button offered');
  await page.locator('#gameButton').click({ force: true });
  const lockedNow = await waitFor(() => page.evaluate(() => document.pointerLockElement?.id === 'stage'), 3000);
  if (lockedNow) {
    const start = oracleEvents().length;
    const before = oracleEvents().filter((e) => e.ev === 'motion').pop();
    // Under pointer lock Chromium reports movementX/Y from these moves.
    const vp = page.viewportSize();
    await page.mouse.move(vp.width / 2, vp.height / 2);
    await page.mouse.move(vp.width / 2 + 40, vp.height / 2 + 25, { steps: 4 });
    await sleep(500);
    const after = oracleEvents().slice(start).filter((e) => e.ev === 'motion').pop();
    check(after && before && after.x !== before.x, 'mouse moves under pointer lock reach the host as motion',
      after ? `${before?.x},${before?.y} -> ${after.x},${after.y}` : 'no motion');
    await page.keyboard.down('Escape');
    await page.keyboard.up('Escape');
    await page.evaluate(() => document.exitPointerLock());
    await page.locator('#gameButton').click({ force: true }).catch(() => {});
    await sleep(300);
    const off = await page.evaluate(() => document.getElementById('gameButton').getAttribute('aria-pressed'));
    check(off === 'false', 'game mode off again', off);
  } else {
    console.log('# pointer lock not granted in this browser session; viewer game mode not exercised');
  }
  if (await page.evaluate(() => !!document.fullscreenElement)) await page.evaluate(() => document.exitFullscreen());
}

// ---- 2a'. gamepad: a viewer pad becomes an Xbox 360 evdev device on the host ----
if (status?.gamepads) {
  const frame = (buttons, lx) => [0x42, 0, buttons & 0xff, (buttons >> 8) & 0xff, (buttons >> 16) & 0xff, 0,
    lx & 0xff, (lx >> 8) & 0xff, 0, 0, 0, 0, 0, 0, 0, 255];
  const send = (b) => page.evaluate((b) => {
    const dc = window.__trDcs.find((d) => d.label === 'mouse' && d.readyState === 'open') ||
      window.__trDcs.find((d) => d.label === 'input' && d.readyState === 'open');
    dc?.send(new Uint8Array(b));
    return !!dc;
  }, b);
  await send(frame(0, 0));
  const dev = await waitFor(() => {
    const txt = fs.readFileSync('/proc/bus/input/devices', 'utf8');
    const block = txt.split('\n\n').find((b) => b.includes('TailRemote Gamepad 1'));
    return block || null;
  }, 3000);
  check(dev && /Vendor=045e Product=028e/.test(dev), 'gamepad appears as an Xbox 360 controller',
    dev ? dev.split('\n')[0] : 'no device');
  const evdev = dev?.match(/event(\d+)/)?.[0];
  if (evdev && process.env.TR_EVDEV_READ_CMD) {
    // Read the device's events (root-only node) while pressing A and moving the stick.
    const reader = execSync(`${process.env.TR_EVDEV_READ_CMD} /dev/input/${evdev} 1.5 >${os.tmpdir()}/tr-evdev.json 2>&1 & echo $!`).toString().trim();
    await sleep(300);
    await send(frame(1, 16000));
    await sleep(100);
    await send(frame(0, 0));
    await sleep(1500);
    const got = fs.readFileSync(`${os.tmpdir()}/tr-evdev.json`, 'utf8');
    void reader;
    check(/"code": 304, "value": 1/.test(got) && /"code": 304, "value": 0/.test(got), 'gamepad A press and release (BTN_SOUTH)', got.slice(0, 200));
    check(/"type": 3, "code": 0, "value": 16000/.test(got), 'gamepad left stick X', '');
  }
  // Disconnect: the device goes away.
  await page.evaluate(() => window.__trDcs.find((d) => d.label === 'input' && d.readyState === 'open')
    ?.send(JSON.stringify({ type: 'gamepad-off', index: 0 })));
  const gone = await waitFor(() => !fs.readFileSync('/proc/bus/input/devices', 'utf8').includes('TailRemote Gamepad 1'), 3000);
  check(gone, 'gamepad removed on gamepad-off');
} else {
  console.log('# gamepads not offered (no writable /dev/uinput)');
}

// ---- 2a-deck. Steam Deck passthrough: raw controller reports -> virtual Deck (USB device, or uhid) ----
if (status?.steamDeck && process.env.TR_HIDRAW_PROBE_CMD) {
  const dcSend = (payload, label = 'input') => page.evaluate(({ payload, label }) => {
    const dc = window.__trDcs.find((d) => d.label === label && d.readyState === 'open') ||
      window.__trDcs.find((d) => d.label === 'input' && d.readyState === 'open');
    if (!dc) return false;
    dc.send(typeof payload === 'string' ? payload : new Uint8Array(payload));
    return true;
  }, { payload, label });
  const hex = (a) => a.map((b) => b.toString(16).padStart(2, '0')).join('');
  const attrs = [0x83, 0x05, 0x01, 0x05, 0x12, 0x00, 0x00, ...Array(57).fill(0)];
  const serial = [0xae, 0x15, 0x01, ...Array.from('FVAA12345678', (c) => c.charCodeAt(0)), ...Array(49).fill(0)];
  await dcSend(JSON.stringify({ type: 'steamdeck-hello', attrs: hex(attrs), serial: hex(serial) }));
  await sleep(500);
  const outFile = `${os.tmpdir()}/tr-deck-probe.json`;
  execSync(`${process.env.TR_HIDRAW_PROBE_CMD} 2.5 >${outFile} 2>&1 &`);
  await sleep(1000);
  // A Deck state report: header 01 00 09 40, packet number 7, a back-button bit, right pad X.
  const report = [0x01, 0x00, 0x09, 0x40, 7, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x02, 0, 0, ...Array(48).fill(0)];
  report[24] = 0x34;
  report[25] = 0x12;
  for (let i = 0; i < 3; i++) {
    await dcSend([0x43, ...report], 'mouse');
    await sleep(100);
  }
  await sleep(2000);
  let probe = {};
  try { probe = JSON.parse(fs.readFileSync(outFile, 'utf8')); } catch (e) { probe = { error: String(e) }; }
  check(probe.node && /Steam Deck/.test(probe.name || ''), 'virtual Steam Deck controller appears (28de:1205)',
    `${probe.node} ${probe.name || probe.error || ''}`);
  if (!probe.node && process.env.TR_HOSTLOG && fs.existsSync(process.env.TR_HOSTLOG)) {
    console.log('# host log, Deck lines: ' + fs.readFileSync(process.env.TR_HOSTLOG, 'utf8').split('\n').filter((l) => /steamdeck|vusb|vhci/i.test(l)).slice(-8).join(' | '));
    console.log('# probe: ' + JSON.stringify(probe) + ' ' + (fs.existsSync(outFile) ? fs.readFileSync(outFile, 'utf8').slice(-700).replace(/\n/g, ' | ') : ''));
  }
  if (process.env.TR_EXPECT_USB_DECK) {
    check(status.steamDeckBackend === 'usb', 'host offers the virtual USB Deck', status.steamDeckBackend);
    check(probe.iface === 2, 'the controller is USB interface 2, as on a real Deck', String(probe.iface));
  } else {
    console.log(`# virtual USB Deck not available here; backend ${status.steamDeckBackend}, interface ${probe.iface}`);
  }
  check(probe.attrs === hex(attrs), "attribute query answered with the real controller's reply", probe.attrs?.slice(0, 20));
  check(probe.serial === hex(serial), 'serial query answered', probe.serial?.slice(0, 30));
  check(probe.settings?.startsWith('8703090000'), 'settings command acknowledged', probe.settings?.slice(0, 12));
  check((probe.reports || []).some((r) => r === hex(report)), 'raw Deck reports arrive unchanged',
    `${(probe.reports || []).length} reports`);
  // Every byte of a state report (pads, gyro, back buttons, Steam and ... buttons) crosses unchanged.
  const full = Array.from({ length: 64 }, (_, i) => (0xa0 ^ (i * 7)) & 0xff);
  full[0] = 0x01; full[1] = 0x00; full[2] = 0x09;
  const fullFile = `${os.tmpdir()}/tr-deck-probe-full.json`;
  execSync(`${process.env.TR_HIDRAW_PROBE_CMD} 2.5 >${fullFile} 2>&1 &`);
  await sleep(1000);
  for (let i = 0; i < 4; i++) {
    await dcSend([0x43, ...full], 'mouse');
    await sleep(100);
  }
  await sleep(2000);
  let probe2 = {};
  try { probe2 = JSON.parse(fs.readFileSync(fullFile, 'utf8')); } catch (e) { probe2 = { error: String(e) }; }
  check((probe2.reports || []).some((r) => r === hex(full)), 'a report with every byte distinct arrives unchanged',
    `${(probe2.reports || []).length} reports`);
  await dcSend(JSON.stringify({ type: 'steamdeck-off' }));
  await sleep(500);
  const gone = !execSync('cat /sys/class/hidraw/*/device/uevent 2>/dev/null || true').toString().includes('000028DE:00001205');
  check(gone, 'virtual Steam Deck controller removed on steamdeck-off');
} else {
  console.log('# Steam Deck passthrough not offered (no writable /dev/uhid) or no hidraw probe');
}

// ---- 2b. audio: a tone played on the host reaches the viewer ----
if (process.env.TR_HOST_PLAY_CMD) {
  const wav = path.join(os.tmpdir(), `tr-e2e-tone-${process.pid}.wav`);
  fs.writeFileSync(wav, sineWav(4));
  const before = await audioState(page);
  await sleep(1500);
  const quiet = await audioState(page);
  let played = true;
  try { execSync(`${process.env.TR_HOST_PLAY_CMD} ${JSON.stringify(wav)}`, { timeout: 15000 }); } catch { played = false; }
  const after = await audioState(page);
  fs.rmSync(wav, { force: true });
  check(after.codec === 'audio/opus' && after.packets > before.packets, 'Opus audio track flowing',
        `${after.codec} packets ${before.packets}->${after.packets}`);
  const idleRate = (quiet.energy - before.energy) / 1.5;
  const toneRate = (after.energy - quiet.energy) / 4;
  check(played && toneRate > 0.001 && toneRate > 20 * idleRate, 'host tone audible in viewer (audio energy rises)',
        `played=${played} energy/s idle ${idleRate.toExponential(2)} tone ${toneRate.toExponential(2)}`);
}

// ---- 3. clipboard ----
const clipText = 'TailRemote ✓ clipboard ' + Date.now();
const w = await api(page, '/api/clipboard', 'POST', { text: clipText });
check(w.status === 200, 'POST /api/clipboard', String(w.status));
await sleep(300);
const r = await api(page, '/api/clipboard');
check(r.json?.text === clipText, 'GET /api/clipboard round trip', JSON.stringify(r.json));

// Host -> viewer: a copy made on the host desktop is pushed to the viewer.
if (process.env.TR_HOST_COPY_CMD) {
  const dcMsgs = () => page.evaluate(() => window.__trDcMsgs.filter((m) => /^clipboard/.test(m.type)));
  const hostCopy = (text, type) => execSync(process.env.TR_HOST_COPY_CMD + (type ? ` --type ${type}` : ''), { input: text, timeout: 10000 });
  const pushText = 'copied on host ✓ ' + Date.now();
  hostCopy(pushText);
  const got = await waitFor(async () => (await dcMsgs()).find((m) => m.type === 'clipboard-text' && m.text === pushText), 5000);
  check(got, 'host copy pushed to viewer (clipboard-text)', JSON.stringify((await dcMsgs()).slice(-2)).slice(0, 200));
  const big = 'x'.repeat(100 * 1024);
  hostCopy(big);
  const gotBig = await waitFor(async () => (await dcMsgs()).find((m) => m.type === 'clipboard-text' && m.fetch === true), 5000);
  check(gotBig, 'large host copy announced for fetch', '');
  const rb = await api(page, '/api/clipboard');
  check(rb.json?.text === big, 'viewer fetches large host clipboard', `${(rb.json?.text || '').length} chars`);

  // A file copied on the host (text/uri-list) is offered for download.
  const fdir = fs.mkdtempSync(path.join(os.tmpdir(), 'tr-e2e-copied-'));
  const fpath = path.join(fdir, 'copied café.bin');
  const fbody = 'file copied on host ' + Date.now();
  fs.writeFileSync(fpath, fbody);
  hostCopy('file://' + encodeURI(fpath) + '\r\n', 'text/uri-list');
  const offer = await waitFor(async () => (await dcMsgs()).find((m) => m.type === 'clipboard-file'), 5000);
  check(offer && offer.name === 'copied café.bin' && offer.size === fbody.length && /^[0-9a-f]{32}$/.test(offer.token || ''),
        'host file copy offered (clipboard-file)', JSON.stringify(offer || (await dcMsgs()).slice(-1)));
  if (offer) {
    const dl = await page.evaluate(async (tok) => {
      const r = await fetch('/api/files/download?token=' + encodeURIComponent(tok));
      return { status: r.status, cd: r.headers.get('content-disposition'), body: await r.text() };
    }, offer.token);
    check(dl.status === 200 && dl.body === fbody, 'offered file downloads with its content', `${dl.status} ${dl.body.length}B`);
    check(/filename\*=UTF-8''copied%20caf%C3%A9\.bin/.test(dl.cd || ''), 'download names the file (RFC 5987)', dl.cd);
    const bad = await page.evaluate(async () => (await fetch('/api/files/download?token=' + '0'.repeat(32))).status);
    check(bad === 404, 'unknown download token is refused', String(bad));
  }
  fs.rmSync(fdir, { recursive: true, force: true });

  // The host's own writes are not echoed back: the viewer's paste above,
  // and a file the viewer uploads to the host clipboard.
  // (The watcher is running by now: it delivered the host copies above.)
  const paste2 = 'pasted by viewer ' + Date.now();
  const p2 = await api(page, '/api/clipboard', 'POST', { text: paste2 });
  await sleep(2500);
  check(p2.status === 200 && !(await dcMsgs()).some((m) => m.type === 'clipboard-text' && m.text === paste2),
        "viewer's own paste is not echoed back", String(p2.status));
  const nBefore = (await dcMsgs()).length;
  const upc = await page.evaluate(async () => {
    const r = await fetch('/api/files/upload', {
      method: 'POST',
      headers: { 'X-Filename': encodeURIComponent('to-clipboard.txt'), 'X-Destination': 'clipboard', 'X-Transfer-Id': 'e2ec' },
      body: 'pasted file',
    });
    const j = await r.json().catch(() => null);
    const c = await fetch('/api/clipboard', {
      method: 'POST', headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ files: [j?.path || 'e2ec/to-clipboard.txt'] }),
    });
    return { up: r.status, clip: c.status };
  });
  await sleep(2500);
  const echoed = (await dcMsgs()).slice(nBefore).filter((m) => m.type === 'clipboard-file');
  check(upc.up === 200 && upc.clip === 200 && echoed.length === 0,
        'upload to host clipboard is not offered back', JSON.stringify({ ...upc, echoed }));
}

// ---- 4. file upload ----
const fname = `tr-e2e-${Date.now()}.txt`;
const up = await page.evaluate(async (fname) => {
  const r = await fetch('/api/files/upload', {
    method: 'POST',
    headers: { 'X-Filename': encodeURIComponent(fname), 'X-Destination': 'downloads', 'X-Transfer-Id': 'e2e1' },
    body: new Blob(['hello from the viewer\n'.repeat(1000)]),
  });
  return { status: r.status, json: await r.json().catch(() => null) };
}, fname);
const dlDir = process.env.TR_DOWNLOAD_DIR || path.join(HOME, 'Downloads');
const upPath = path.join(dlDir, up.json?.name || fname);
check(up.status === 200 && fs.existsSync(upPath) && fs.statSync(upPath).size === 22000,
  'file upload lands in the XDG download dir', `${up.status} ${upPath}`);
const trav = await page.evaluate(async () => {
  const r = await fetch('/api/files/upload', {
    method: 'POST',
    headers: { 'X-Filename': encodeURIComponent('../../evil.txt'), 'X-Destination': 'downloads', 'X-Transfer-Id': 'e2e2' },
    body: 'x',
  });
  return { status: r.status, json: await r.json().catch(() => null) };
});
check(!fs.existsSync(path.join(HOME, 'evil.txt')) && !fs.existsSync(path.join(path.dirname(HOME), 'evil.txt')),
  'upload path traversal neutralised', JSON.stringify(trav));

// ---- 5. virtual display ----
const expectVirtual = process.env.TR_EXPECT_VIRTUAL !== '0';
if (!expectVirtual) expectedHttpErrors.add('/api/displays');
const vd = await api(page, '/api/displays', 'POST', { width: 1024, height: 768, hiDPI: false });
if (expectVirtual) {
  check(vd.status === 200 && vd.json?.id, 'create virtual display', JSON.stringify(vd.json));
} else {
  // Backends without virtual outputs (X11) must refuse cleanly, not crash.
  check(vd.status >= 400 && vd.status < 600 && !vd.json?.id, 'virtual display refused on this backend',
    `${vd.status} ${JSON.stringify(vd.json)}`);
  const alive = await api(page, '/api/status');
  check(alive.status === 200, 'host alive after refused virtual display');
  check(alive.json?.virtualDisplays === false, 'status advertises no virtual displays (viewer hides the button)');
}
const vid = expectVirtual ? vd.json?.id : null;
if (vid) {
  const st2 = (await api(page, '/api/status')).json;
  const row = st2.displays.find((d) => d.id === vid);
  check(row && row.isVirtual && row.width === 1024 && row.height === 768, 'virtual display listed', JSON.stringify(row));
  await page.goto(`${URL0}/display/${encodeURIComponent(vid)}`);
  const vs = await waitFor(async () => {
    const s = await videoState(page);
    return s.decoded >= 1 && s.w > 0 ? s : null;
  }, 20000);
  // The viewer matches the virtual display to its own viewport (1280x720 here).
  check(vs && vs.w >= 640, 'virtual display streams', vs ? `${vs.w}x${vs.h}` : 'timeout');
  const st3 = (await api(page, '/api/status')).json;
  const row3 = st3.displays.find((d) => d.id === vid);
  check(row3 && vs && Math.abs(vs.w / vs.h - row3.width / row3.height) < 0.02, 'virtual stream matches its mode',
    row3 ? `mode ${row3.width}x${row3.height} stream ${vs?.w}x${vs?.h}` : '');
  // Back to primary, then remove.
  await page.goto(`${URL0}/display/${encodeURIComponent(primary.id)}`);
  await waitFor(async () => (await videoState(page)).decoded >= 1, 15000);
  const del = await api(page, '/api/displays/' + encodeURIComponent(vid), 'DELETE');
  check(del.status === 200, 'delete virtual display', String(del.status));
  await sleep(800);
  const st4 = (await api(page, '/api/status')).json;
  check(!st4.displays.some((d) => d.id === vid), 'virtual display gone after delete');
}

// ---- 6. reload recovery ----
await page.reload();
const rs = await waitFor(async () => {
  const s = await videoState(page);
  return s.decoded >= 1 ? s : null;
}, 20000);
check(rs, 'reconnects after browser reload');

// ---- 7. host restart recovery ----
if (process.env.TR_RESTART_CMD) {
  const pcBefore = await page.evaluate(() => window.__trPcCount);
  restarting = true;
  execSync(process.env.TR_RESTART_CMD, { stdio: 'inherit' });
  const t1 = Date.now();
  const hs = await waitFor(async () => {
    try {
      const n = await page.evaluate(() => window.__trPcCount);
      if (n <= pcBefore) return null;
      const s = await videoState(page);
      return s.decoded >= 1 ? s : null;
    } catch { return null; }
  }, 60000, 250);
  check(hs, 'viewer recovers after host restart', hs ? `${Date.now() - t1} ms` : 'timeout');
}

const sessions = (await api(page, '/api/status')).json?.sessions || [];
check(sessions.length >= 1, 'session listed in status');
// The deliberate refused POST /api/displays (no virtual outputs) logs one resource error.
let allowedRefusal = expectVirtual ? 0 : 1;
check(consoleErrors.filter((e) => {
  if (/favicon|i18n|dl\.tailremote|404 \(Not Found\)/.test(e)) return false;
  if (allowedRefusal > 0 && /status of 50[01]/.test(e)) { allowedRefusal--; return false; }
  return true;
}).length === 0, 'no viewer console errors',
  consoleErrors.slice(0, 3).join(' | '));

check(http404.length === 0, 'no failing HTTP requests from viewer', [...new Set(http404)].join(', '));

// ---- 8. game streaming launch parameters and Steam Big Picture ----
// Steam is a stand-in script on the host's PATH that records its arguments.
if (process.env.TR_STEAM_LOG && process.env.TR_RESTART_CMD) {
  // New connection each time: a pooled one dies with the host process on restart.
  const hostGet = async (p, init = {}) => {
    for (let i = 0; ; i++) {
      try {
        return await fetch(URL0 + p, { ...init, headers: { Cookie: `tr_auth=${TOKEN}`, Connection: 'close' } });
      } catch (e) {
        if (i >= 5) throw e;
        await sleep(300);
      }
    }
  };
  const sessionCount = async () => (await (await hostGet('/api/status')).json()).sessions.length;
  const allSteamLines = () => (fs.existsSync(process.env.TR_STEAM_LOG) ? fs.readFileSync(process.env.TR_STEAM_LOG, 'utf8').split('\n').filter(Boolean) : []);
  const steamLines = () => allSteamLines().filter((l) => l.includes('open/'));
  const closeLines = () => allSteamLines().filter((l) => l.includes('close/'));
  const openViewer = async (query, viewport = { width: 1280, height: 800 }, { fakePad = false } = {}) => {
    const c = await browser.newContext({ viewport, deviceScaleFactor: 1 });
    await c.addInitScript((withPad) => {
      const Orig = window.RTCPeerConnection;
      window.RTCPeerConnection = function (...a) { const pc = new Orig(...a); window.__trTestPc = pc; return pc; };
      window.RTCPeerConnection.prototype = Orig.prototype;
      Object.setPrototypeOf(window.RTCPeerConnection, Orig);
      if (withPad) {
        // A standard-mapping controller; window.__chord holds Select + Start.
        window.__chord = false;
        const buttons = Array.from({ length: 17 }, () => ({ pressed: false, value: 0 }));
        const pad = { id: 'Fake pad (Vendor: 045e Product: 028e)', index: 0, connected: true, mapping: 'standard',
          buttons, axes: [0, 0, 0, 0], timestamp: 0 };
        navigator.getGamepads = () => { buttons[8].pressed = buttons[9].pressed = window.__chord; return [pad]; };
      }
    }, fakePad);
    const pg = await c.newPage();
    const offers = [];
    pg.on('request', (r) => { if (r.url().endsWith('/api/offer') && r.method() === 'POST') offers.push(JSON.parse(r.postData() || '{}')); });
    await pg.goto(`${URL0}/t/${TOKEN}${query}`);
    const vs = await waitFor(async () => { const s = await videoState(pg); return s.decoded >= 1 ? s : null; }, 30000);
    return { c, pg, offers, vs };
  };
  const closeAll = async (...vs) => {
    for (const v of vs) await v.pg.close({ runBeforeUnload: true }).catch(() => {});
    for (const v of vs) await v.c.close().catch(() => {});
    return waitFor(async () => (await sessionCount()) === 0, 30000, 300);
  };

  // The /t/<token> redirect keeps launch parameters, and only those.
  const redirect = async (q) => (await fetch(`${URL0}/t/${TOKEN}${q}`, { redirect: 'manual' })).headers.get('location');
  check(await redirect('?mode=game&steam=1&res=deck') === '/?mode=game&steam=1&res=deck', 'token redirect keeps launch parameters');
  check(await redirect('') === '/', 'token redirect without parameters goes to /');
  check(await redirect('?return=http%3A%2F%2Fpicker.local%3A9000%2Fdevices') === '/?return=http%3A%2F%2Fpicker.local%3A9000%2Fdevices',
    'token redirect keeps a percent-encoded return URL');
  check(await redirect('?x=a;b') === '/', 'token redirect drops a query with other characters');
  check(await redirect('?x=%zz') === '/', 'token redirect drops a malformed escape');

  await page.close({ runBeforeUnload: true }).catch(() => {});
  check(await waitFor(async () => (await sessionCount()) === 0, 30000, 300), 'no viewers left before the Steam checks');
  execSync(process.env.TR_RESTART_CMD, { stdio: 'inherit' });
  fs.writeFileSync(process.env.TR_STEAM_LOG, '');
  const status0 = await (await hostGet('/api/status')).json();
  check(status0.steam === true && status0.steamOnConnect === false, 'status: Steam found, Big Picture on connect off',
    JSON.stringify([status0.steam, status0.steamOnConnect]));

  // A launcher URL: game mode, Deck-sized, Big Picture.
  const g = await openViewer('?mode=game&steam=1&res=deck&hud=1', { width: 1920, height: 1080 });
  check(g.vs, 'game mode viewer streams');
  const offer = g.offers[0] || {};
  check(offer.lowLatency === true && offer.launchSteam === true && offer.audio === true,
    'offer asks for low latency, Steam and audio', JSON.stringify(offer).slice(0, 160));
  check(offer.maxWidth === 1280 && offer.maxHeight === 800, 'offer limits the stream to the Deck size (res=deck)',
    `${offer.maxWidth}x${offer.maxHeight}`);
  check(await waitFor(() => steamLines().length >= 1, 8000), 'host opened Steam Big Picture');
  check(steamLines()[0] === 'steam://open/bigpicture', 'Steam got steam://open/bigpicture', steamLines()[0]);
  const gv = g.vs || {};
  check(gv.w <= 1280 && gv.h <= 800 && gv.w > 0, 'stream is no larger than 1280x800', `${gv.w}x${gv.h}`);

  // Stream statistics: window.__trStats() and the on-screen HUD (?hud=1).
  await g.pg.evaluate(() => window.__trStats());
  await sleep(2500);
  const st = await g.pg.evaluate(() => window.__trStats());
  // A still desktop sends almost no frames, so the rates are only required to be numbers here.
  check(st && Number.isFinite(st.fps) && Number.isFinite(st.bitrateKbps) && st.width > 0, '__trStats(): viewer frame rate, bitrate and size',
    JSON.stringify([st?.fps, st?.bitrateKbps, st?.width]));
  check(st?.codec && Number.isFinite(st.jitterMs) && Number.isFinite(st.rttMs), '__trStats(): codec, jitter and round trip',
    JSON.stringify([st?.codec, st?.jitterMs, st?.rttMs]));
  check(st?.host && st.host.encoder && st.host.targetKbps > 0 && st.host.framesEncoded > 0,
    '__trStats(): host encoder, target bitrate and frames', JSON.stringify(st?.host).slice(0, 200));
  check(st?.host && st.host.captureFps !== null && st.host.encodedFps !== null && st.host.encodeBlockedMs === 0,
    '__trStats(): host capture and encode rates, encoder not blocked');
  const hud = await g.pg.evaluate(() => document.getElementById('trHud')?.textContent || '');
  check(/fps/.test(hud) && /host /.test(hud), 'hud=1 prints the statistics on screen', hud.split('\n')[0]);
  const hostLog = process.env.TR_HOSTLOG && fs.existsSync(process.env.TR_HOSTLOG) ? fs.readFileSync(process.env.TR_HOSTLOG, 'utf8') : '';
  check(await waitFor(async () => /\[tailremote\] stream \S+ \d+x\d+: captured [\d.]+ fps, encoded [\d.]+ fps, [\d]+ kbit\/s/.test(
    fs.readFileSync(process.env.TR_HOSTLOG, 'utf8')), 12000, 500), 'host logs encoder fps and bitrate', hostLog.split('\n').filter((l) => l.includes('stream ')).slice(-1)[0]);

  // A second viewer does not open it again.
  await sleep(1500); // past the (test) launch gap
  const second = await openViewer('?mode=game&steam=1');
  await sleep(1500);
  check(steamLines().length === 1, 'a second viewer does not relaunch Steam', String(steamLines().length));
  check(second.offers[0]?.maxWidth === 1280 && second.offers[0]?.maxHeight === 800,
    'without res, game mode streams at the device screen size', `${second.offers[0]?.maxWidth}x${second.offers[0]?.maxHeight}`);
  check(await closeAll(g, second), 'viewers left');

  // Without parameters the viewer asks for nothing.
  await sleep(1200);
  const plain = await openViewer('');
  check(plain.offers[0] && plain.offers[0].lowLatency === undefined && plain.offers[0].launchSteam === undefined,
    'plain viewer sends neither lowLatency nor launchSteam');
  await sleep(1500);
  check(steamLines().length === 1, 'plain viewer does not open Steam', String(steamLines().length));
  await closeAll(plain);

  // Host option: the first viewer gets Big Picture without asking.
  execSync(`${process.env.TR_STEAM_SET_CMD} on`, { stdio: 'inherit' });
  await sleep(1200);
  const auto = await openViewer('');
  check(await waitFor(() => steamLines().length === 2, 8000), 'steam-on-connect opens Big Picture for a plain viewer', String(steamLines().length));
  await closeAll(auto);
  execSync(`${process.env.TR_STEAM_SET_CMD} off`, { stdio: 'inherit' });
  await sleep(1200);
  const off = await openViewer('');
  await sleep(1500);
  check(steamLines().length === 2, 'steam-on-connect off: no launch', String(steamLines().length));
  await closeAll(off);
  // ---- 8b. Exit button and controller chord ----
  const RET = `${URL0}/returned-here`;
  const ex = await openViewer(`?mode=game&return=${encodeURIComponent(RET)}`);
  check(ex.vs, 'viewer opened with a return URL streams');
  check(await ex.pg.evaluate(() => Boolean(document.getElementById('exitButton')) && !document.getElementById('exitButton').hidden),
    'Exit button is in the toolbar');
  check(await sessionCount() === 1, 'one session before Exit', String(await sessionCount()));
  await ex.pg.evaluate(() => document.getElementById('exitButton').click());
  check(await waitFor(() => ex.pg.url() === RET, 8000), 'Exit goes back to the return URL', ex.pg.url());
  check(await waitFor(async () => (await sessionCount()) === 0, 4000, 200), 'Exit ended the host session at once');
  await closeAll(ex);

  const noret = await openViewer('');
  check(noret.vs, 'plain viewer streams');
  await noret.pg.evaluate(() => document.getElementById('exitButton').click());
  const gone = await waitFor(async () => noret.pg.isClosed() || (await noret.pg.evaluate(
    () => !document.getElementById('connection').hidden && /ended/i.test(document.getElementById('connection').textContent)).catch(() => false)), 5000);
  check(gone, 'without a return URL, Exit closes the window or says the stream ended');
  check(await waitFor(async () => (await sessionCount()) === 0, 4000, 200), 'Exit ended the host session (no return URL)');
  await closeAll(noret);

  // A controller: Select + Start held for a second and a bit.
  const padv = await openViewer(`?mode=game&return=${encodeURIComponent(RET)}`, { width: 1280, height: 800 }, { fakePad: true });
  check(padv.vs, 'viewer with a controller streams');
  await padv.pg.evaluate(() => window.dispatchEvent(new Event('gamepadconnected')));
  await sleep(500);
  await padv.pg.evaluate(() => { window.__chord = true; });
  await sleep(600);
  check(padv.pg.url() !== RET, 'Select + Start held for 0.6 s does not exit yet');
  check(await waitFor(() => padv.pg.url() === RET, 4000), 'Select + Start held on the controller exits to the return URL', padv.pg.url());
  check(await waitFor(async () => (await sessionCount()) === 0, 4000, 200), 'controller exit ended the host session');
  await closeAll(padv);

  // ---- 8c. A Steam Deck viewer (res=deck, touchscreen): its own 1280x800 virtual display, taps land where touched ----
  if (ORACLE && status0.virtualSolo) {
    const c = await browser.newContext({ viewport: { width: 1280, height: 800 }, deviceScaleFactor: 1, hasTouch: true, isMobile: true });
    await c.addInitScript(() => {
      const Orig = window.RTCPeerConnection;
      window.RTCPeerConnection = function (...a) { const pc = new Orig(...a); window.__trTestPc = pc; return pc; };
      window.RTCPeerConnection.prototype = Orig.prototype;
      Object.setPrototypeOf(window.RTCPeerConnection, Orig);
    });
    const pg = await c.newPage();
    await pg.goto(`${URL0}/t/${TOKEN}?res=deck&steam=1`);
    const vs = await waitFor(async () => { const v = await videoState(pg); return v.decoded >= 1 ? v : null; }, 30000);
    check(vs, 'Deck viewer streams');
    const st = await (await hostGet('/api/status')).json();
    const vd = st.displays.find((d) => d.isVirtual);
    check(vd && vd.width === 1280 && vd.height === 800, 'Deck viewer gets a 1280x800 virtual display', JSON.stringify([vd?.width, vd?.height]));
    // (The software encoder in these tests scales the stream down; the shape must stay 16:10.)
    check(vs && Math.abs(vs.w / vs.h - 1.6) < 0.01, 'the stream is 16:10 like the Deck screen (no letterbox)', `${vs?.w}x${vs?.h}`);
    const rect = await pg.evaluate(() => { const r = document.getElementById('screen').getBoundingClientRect(); return { x: r.left, y: r.top, w: r.width, h: r.height }; });
    // The picture fills the 1280x800 screen exactly, so a touch maps 1:1 (the mapping itself is unit-tested).
    check(Math.abs(rect.w - 1280) < 1.5 && Math.abs(rect.h - 800) < 1.5 && Math.abs(rect.x) < 1.5 && Math.abs(rect.y) < 1.5,
      'the picture fills the Deck screen with no bars', JSON.stringify(rect));
    const closes = closeLines().length;
    await closeAll({ pg, c });
    check(await waitFor(() => closeLines().length > closes, 8000), 'when the Deck leaves, the host closes Big Picture', closeLines().join(','));
    check(await waitFor(async () => !(await (await hostGet('/api/status')).json()).displays.some((d) => d.isVirtual), 6000, 300),
      'when the Deck leaves, the virtual display goes away within seconds (monitors back)');
  } else {
    console.log('# Deck display checks skipped (no oracle or no solo-capable host)');
  }
}

await browser.close();
fs.writeFileSync(process.env.TR_RESULTS || '/tmp/tr-e2e-results.json', JSON.stringify(results, null, 2));
console.log(`${failures ? 'FAILED' : 'PASSED'}: ${results.length - failures}/${results.length}`);
process.exit(failures ? 1 : 0);
