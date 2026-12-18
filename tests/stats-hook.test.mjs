import assert from 'node:assert/strict';
import test from 'node:test';
import { summarizeStats, summarizeHost, hudText, installStatsHook } from '../web/stats-hook.js';

function report(t, over = {}) {
  const m = new Map();
  m.set('codec', { type: 'codec', mimeType: 'video/H264' });
  m.set('in', {
    type: 'inbound-rtp', kind: 'video', codecId: 'codec', timestamp: t,
    bytesReceived: 0, framesDecoded: 0, totalDecodeTime: 0, jitterBufferDelay: 0, jitterBufferEmittedCount: 0,
    packetsReceived: 0, packetsLost: 0, framesDropped: 0, jitter: 0.004, frameWidth: 1280, frameHeight: 800,
    decoderImplementation: 'ExternalDecoder', ...over,
  });
  m.set('pair', { type: 'candidate-pair', nominated: true, state: 'succeeded', currentRoundTripTime: 0.012 });
  return m;
}

test('summarizeStats: first call has no rates, second has bitrate, fps, decode, buffer and loss', () => {
  const a = summarizeStats(report(1000), null, 1000);
  assert.equal(a.stats.bitrateKbps, null);
  assert.equal(a.stats.codec, 'H264');
  assert.equal(a.stats.rttMs, 12);
  assert.equal(a.stats.jitterMs, 4);
  assert.equal(a.stats.width, 1280);
  const b = summarizeStats(report(2000, {
    bytesReceived: 250000, framesDecoded: 120, totalDecodeTime: 0.6, jitterBufferDelay: 1.2, jitterBufferEmittedCount: 120,
    packetsReceived: 190, packetsLost: 10,
  }), a.next, 2000);
  assert.equal(b.stats.bitrateKbps, 2000);
  assert.equal(b.stats.fps, 120);
  assert.equal(b.stats.decodeMs, 5);
  assert.equal(b.stats.jitterBufferMs, 10);
  assert.equal(b.stats.lossPct, 5);
});

test('summarizeStats: no video stream gives null and keeps the previous sample', () => {
  const prev = { timestamp: 1 };
  const r = summarizeStats(new Map(), prev);
  assert.equal(r.stats, null);
  assert.equal(r.next, prev);
});

test('summarizeHost: encoded fps, capture fps and bitrate from two samples', () => {
  const a = summarizeHost({ framesEncoded: 5, bytesEncoded: 1000, captureFramesIn: 5, targetBitrate: 25000000 }, null, 0);
  assert.equal(a.host.encodedFps, null);
  assert.equal(a.host.targetKbps, 25000);
  const b = summarizeHost({ framesEncoded: 65, bytesEncoded: 126000, captureFramesIn: 70, encodeBlockedMs: 0, sendBlockedMs: 4200 }, a.next, 1000);
  assert.equal(b.host.encodedFps, 60);
  assert.equal(b.host.captureFps, 65);
  assert.equal(b.host.bitrateKbps, 1000);
  assert.equal(b.host.sendBlockedMs, 4200);
  assert.equal(summarizeHost(null, a.next, 5).host, null);
});

test('hudText shows the numbers and warns about a stalled host', () => {
  assert.equal(hudText(null), 'no video stream');
  const { stats } = summarizeStats(report(1000), null, 1000);
  stats.host = { encoder: 'nvenc', width: 1280, height: 800, encodedFps: 0, captureFps: 60, bitrateKbps: 0, targetKbps: 25000,
    encodeBlockedMs: 0, sendBlockedMs: 5000, encoderResets: 1, msSinceCaptureFrame: 20000, encoderErrors: 0 };
  const text = hudText(stats);
  assert.match(text, /1280x800 H264/);
  assert.match(text, /rtt 12 ms/);
  assert.match(text, /host nvenc 1280x800: capture 60 fps, encode 0 fps/);
  assert.match(text, /send blocked 5000 ms/);
  assert.match(text, /encoder reset 1x/);
  assert.match(text, /no capture frame for 20 s/);
});

test('installStatsHook: window.__trStats reads the live session, hud draws and updates', async () => {
  let t = 1000;
  const pc = { getStats: async () => report(t, { framesDecoded: t / 1000 * 60, bytesReceived: t * 100 }) };
  const session = { id: 's1', pc };
  const win = { setInterval: (fn) => { win.tick = fn; return 1; }, clearInterval() {} };
  const el = { style: {}, setAttribute() {} };
  const doc = { createElement: () => el, body: { appendChild(e) { doc.added = e; } } };
  const hook = installStatsHook({
    getSession: () => session, fetchHost: async () => ({ framesEncoded: t / 1000 * 60, bytesEncoded: t * 100 }),
    hud: true, win, doc, now: () => t,
  });
  assert.equal(typeof win.__trStats, 'function');
  assert.equal(doc.added, el);
  const first = await win.__trStats();
  assert.equal(first.width, 1280);
  t = 2000;
  const second = await win.__trStats();
  assert.equal(second.fps, 60);
  assert.equal(second.host.encodedFps, 60);
  await win.tick();
  assert.match(el.textContent, /1280x800 H264/);
  assert.equal(await installStatsHook({ getSession: () => null, win: {}, doc }).read(), null);
  hook.stop();
});
