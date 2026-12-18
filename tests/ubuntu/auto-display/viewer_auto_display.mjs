// Viewer side of the automatic virtual display: the unmodified web viewer
// opens, asks for a virtual display at its own size, streams it, and the host
// turns the real monitors on again once the viewer has gone.
//
// Env: TR_URL, TR_TOKEN, CHROME, TR_LAYOUT_CMD (prints the Mutter layout JSON)
import { chromium } from 'playwright';
import { execSync } from 'node:child_process';

const URL0 = process.env.TR_URL || 'http://127.0.0.1:7442';
const TOKEN = process.env.TR_TOKEN;
let failures = 0;
const check = (c, name, detail = '') => {
  if (!c) failures++;
  console.log(`${c ? 'ok' : 'FAIL'} - ${name}${detail ? ' (' + detail + ')' : ''}`);
};
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const layout = () => JSON.parse(execSync(process.env.TR_LAYOUT_CMD, { encoding: 'utf8' }));
async function waitFor(fn, ms, step = 200) {
  const end = Date.now() + ms;
  while (Date.now() < end) {
    const v = await fn();
    if (v) return v;
    await sleep(step);
  }
  return null;
}

const before = layout();
const browser = await chromium.launch({
  executablePath: process.env.CHROME || undefined,
  args: ['--autoplay-policy=no-user-gesture-required'],
});
// A phone-sized HiDPI viewer: the virtual display should match it.
const ctx = await browser.newContext({ viewport: { width: 844, height: 390 }, deviceScaleFactor: 3 });
await ctx.addInitScript(() => {
  const Orig = window.RTCPeerConnection;
  window.RTCPeerConnection = function (...a) { const pc = new Orig(...a); window.__trTestPc = pc; return pc; };
  window.RTCPeerConnection.prototype = Orig.prototype;
  Object.setPrototypeOf(window.RTCPeerConnection, Orig);
});
const page = await ctx.newPage();
page.on('response', (r) => {
  if (new URL(r.url()).pathname.startsWith('/api/displays')) console.log(`# ${r.request().method()} ${new URL(r.url()).pathname} -> ${r.status()}`);
});
page.on('console', (m) => { if (m.type() === 'error' || m.type() === 'warning') console.log('# console: ' + m.text()); });
await page.goto(`${URL0}/t/${TOKEN}`);

const vid = await waitFor(() => page.evaluate(() => {
  const v = document.getElementById('screen');
  return v && v.videoWidth > 0 ? { w: v.videoWidth, h: v.videoHeight } : null;
}), 30000);
check(vid, 'viewer streams', vid ? `${vid.w}x${vid.h}` : 'no video');
check(/^\/display\//.test(new URL(page.url()).pathname), 'viewer URL names the display', page.url());

const status = await page.evaluate(async () => (await fetch('/api/status')).json());
check(status.autoVirtualDisplay === true, 'host advertises autoVirtualDisplay');
check(status.displays.length === 1 && status.displays[0].isVirtual, 'only the virtual display is listed',
  JSON.stringify(status.displays.map((d) => [d.id, d.width, d.height, d.isVirtual])));
const during = layout();
const lm = during.logical[0];
check(during.logical.length === 1, 'real monitors off while viewing', JSON.stringify(during.logical));
// Virtual pixels = viewer size x 2 for a HiDPI screen (as the display-mode menu does);
// Mutter picks the largest scale that keeps a usable logical size.
const mode = lm?.monitors?.[0]?.[1] || '';
check(mode.startsWith('1688x780@'), 'virtual display matches the viewer (844x390 @3x)', mode);
check(vid && Math.abs(vid.w / vid.h - 1688 / 780) < 0.02, 'stream has the viewer aspect ratio',
  vid ? `${vid.w}x${vid.h}` : '');

// Close the tab as a user does (pagehide fires; the viewer retires its
// session). The host then waits 10 s (reload grace) and restores.
const tClose = Date.now();
await page.close({ runBeforeUnload: true });
const restored = await waitFor(() => {
  const l = layout();
  return l.logical.length === before.logical.length ? l : null;
}, 60000, 500);
const took = (Date.now() - tClose) / 1000;
check(restored && took < 20, 'real monitors back within 20 s of closing the tab', `${took.toFixed(1)} s`);
if (restored) {
  const strip = (l) => JSON.stringify(l.logical.map(({ primary, ...rest }) => rest));
  // Mutter may report the layout before the restore lands: re-read briefly.
  const ok = await waitFor(() => strip(layout()) === strip(before), 5000, 250);
  check(ok, 'positions, scale, rotation and modes restored', ok ? '' : `want ${strip(before)} got ${strip(layout())}`);
}
await browser.close();
process.exit(failures ? 1 : 0);
