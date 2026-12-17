// Connects the unmodified viewer to a running host and samples WebRTC
// inbound video stats once per second for TR_PERF_SECONDS (default 30).
// Prints one JSON object on the last line.
import { chromium } from 'playwright';

const URL0 = process.env.TR_URL || 'http://127.0.0.1:7442';
const TOKEN = process.env.TR_TOKEN || 'abc123';
const SECS = Number(process.env.TR_PERF_SECONDS || 30);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

const browser = await chromium.launch({
  executablePath: process.env.CHROME || undefined,
  args: ['--autoplay-policy=no-user-gesture-required'],
});
const ctx = await browser.newContext({ viewport: { width: 1280, height: 720 } });
await ctx.addInitScript(() => {
  const Orig = window.RTCPeerConnection;
  window.RTCPeerConnection = function (...a) { const pc = new Orig(...a); window.__trTestPc = pc; return pc; };
  window.RTCPeerConnection.prototype = Orig.prototype;
  Object.setPrototypeOf(window.RTCPeerConnection, Orig);
});
const page = await ctx.newPage();
const stats = () => page.evaluate(async () => {
  const pc = window.__trTestPc;
  if (!pc) return null;
  const r = await pc.getStats();
  let o = null, rtt = null;
  r.forEach((s) => {
    if (s.type === 'inbound-rtp' && s.kind === 'video') {
      o = {
        framesDecoded: s.framesDecoded || 0, framesDropped: s.framesDropped || 0,
        bytes: s.bytesReceived || 0, w: s.frameWidth || 0, h: s.frameHeight || 0,
        decodeTime: s.totalDecodeTime || 0, jbDelay: s.jitterBufferDelay || 0,
        jbEmitted: s.jitterBufferEmittedCount || 0, freezes: s.freezeCount || 0,
        keyFrames: s.keyFramesDecoded || 0,
      };
    }
    if (s.type === 'candidate-pair' && s.state === 'succeeded' && s.currentRoundTripTime != null) rtt = s.currentRoundTripTime;
  });
  if (o) o.rtt = rtt;
  return o;
});

const t0 = Date.now();
await page.goto(`${URL0}/t/${TOKEN}`);
let first = null;
for (let i = 0; i < 200 && !first; i++) {
  const s = await stats();
  if (s && s.framesDecoded > 0) first = s;
  else await sleep(100);
}
const connectMs = Date.now() - t0;
if (!first) { console.log(JSON.stringify({ error: 'no video' })); process.exit(1); }
await sleep(3000); // let rate control settle
if (process.env.TR_PERF_SHOT) await page.screenshot({ path: process.env.TR_PERF_SHOT });
const a = await stats();
const ta = Date.now();
const fpsSamples = [];
let prev = a;
for (let i = 0; i < SECS; i++) {
  await sleep(1000);
  const s = await stats();
  fpsSamples.push(s.framesDecoded - prev.framesDecoded);
  prev = s;
}
const b = prev;
const dt = (Date.now() - ta) / 1000;
const frames = b.framesDecoded - a.framesDecoded;
fpsSamples.sort((x, y) => x - y);
const out = {
  connectMs,
  seconds: +dt.toFixed(1),
  width: b.w, height: b.h,
  fpsAvg: +(frames / dt).toFixed(1),
  fpsMin1s: fpsSamples[0],
  fpsP50: fpsSamples[Math.floor(fpsSamples.length / 2)],
  kbps: Math.round(((b.bytes - a.bytes) * 8) / dt / 1000),
  decodeMsPerFrame: frames ? +(((b.decodeTime - a.decodeTime) / frames) * 1000).toFixed(2) : null,
  jitterBufferMs: b.jbEmitted - a.jbEmitted ? +(((b.jbDelay - a.jbDelay) / (b.jbEmitted - a.jbEmitted)) * 1000).toFixed(1) : null,
  framesDropped: b.framesDropped - a.framesDropped,
  freezes: b.freezes - a.freezes,
  rttMs: b.rtt != null ? +(b.rtt * 1000).toFixed(1) : null,
};
console.log(JSON.stringify(out));
await browser.close();
