// Two viewers of different sizes on the automatic virtual display, then a
// resize while both stream. Regression test: the old virtual monitor used to
// stay listed while its replacement was created (input and clipboard code
// still held its Mutter session), and two TailRemote monitors at once made
// gnome-shell 50 crash. The shell must survive, the second viewer must not
// resize the display under the first, and the real monitors must come back.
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
function layout() {
  try {
    return JSON.parse(execSync(process.env.TR_LAYOUT_CMD, { encoding: 'utf8', timeout: 8000 }));
  } catch {
    return null; // the shell is gone
  }
}
async function waitFor(fn, ms, step = 200) {
  const end = Date.now() + ms;
  while (Date.now() < end) {
    const v = await fn();
    if (v) return v;
    await sleep(step);
  }
  return null;
}
const soloMode = () => {
  const l = layout();
  return l && l.logical.length === 1 ? l.logical[0].monitors[0][1] : null;
};

const before = layout();
const browser = await chromium.launch({
  executablePath: process.env.CHROME || undefined,
  args: ['--autoplay-policy=no-user-gesture-required'],
});
const posts = { deck: [], phone: [] };
async function open(name, viewport, deviceScaleFactor) {
  const ctx = await browser.newContext({ viewport, deviceScaleFactor });
  const page = await ctx.newPage();
  page.on('response', (r) => {
    const u = new URL(r.url());
    if (u.pathname.startsWith('/api/displays') && r.request().method() === 'POST') posts[name].push(u.pathname);
  });
  await page.goto(`${URL0}/t/${TOKEN}`);
  return page;
}
const streaming = (page) => page.evaluate(() => {
  const v = document.getElementById('screen');
  return v && v.videoWidth > 0 ? v.getVideoPlaybackQuality().totalVideoFrames : 0;
});

const deck = await open('deck', { width: 1280, height: 800 }, 1);
check(await waitFor(() => streaming(deck), 30000), 'first viewer streams');
const modeFirst = soloMode();
check(modeFirst && modeFirst.startsWith('1280x800@'), 'virtual display matches the first viewer', modeFirst || 'none');

const phone = await open('phone', { width: 844, height: 390 }, 3);
check(await waitFor(() => streaming(phone), 30000), 'second viewer streams');
check(soloMode() === modeFirst, 'second viewer did not resize the display under the first', `${soloMode()} vs ${modeFirst}`);
check(!posts.phone.some((p) => p.endsWith('/mode')), 'second viewer sent no resize', JSON.stringify(posts.phone));

// A resize while both stream (what the display menu does).
const status = await deck.evaluate(async () => (await fetch('/api/displays/TAILREMOTE/mode', {
  method: 'POST', headers: { 'Content-Type': 'application/json' },
  body: JSON.stringify({ width: 1920, height: 1080, hiDPI: false }),
})).status);
check(status === 200, 'resize while streaming is accepted', String(status));
const resized = await waitFor(() => {
  const m = soloMode();
  return m && m.startsWith('1920x1080@') ? m : null;
}, 20000, 300);
check(resized, 'virtual display is 1920x1080 and the only output again', resized || String(soloMode()));
check(layout() !== null, 'gnome-shell still running');

await deck.close({ runBeforeUnload: true });
await phone.close({ runBeforeUnload: true });
const restored = await waitFor(() => {
  const l = layout();
  return l && before && l.logical.length === before.logical.length ? l : null;
}, 60000, 500);
check(restored, 'real monitors back after both viewers left');
await browser.close();
process.exit(failures ? 1 : 0);
