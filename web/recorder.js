// The viewer's part of the host's stream recording (host: tr_rec.c): once a second, what this
// device received, decoded and really showed. Lines wait here while the connection is down.
const SLOW_MS = 34; // more than two frames at 60 Hz

export function videoDelta(now, before) {
  const d = (k) => (now?.[k] ?? 0) - (before?.[k] ?? 0);
  const frames = d('framesDecoded');
  return {
    recv: d('framesReceived'), dec: frames, drop: d('framesDropped'), freeze: d('freezeCount'),
    freezeMs: Math.round(d('totalFreezesDuration') * 1000), lost: d('packetsLost'), nack: d('nackCount'), pli: d('pliCount'),
    kbps: Math.round(d('bytesReceived') * 8 / Math.max(1, d('timestamp'))),
    decMs: frames > 0 ? +(d('totalDecodeTime') * 1000 / frames).toFixed(2) : null,
    bufMs: d('jitterBufferEmittedCount') > 0 ? +(d('jitterBufferDelay') * 1000 / d('jitterBufferEmittedCount')).toFixed(1) : null,
    w: now?.frameWidth ?? 0, h: now?.frameHeight ?? 0,
  };
}

export function audioDelta(now, before) {
  const d = (k) => (now?.[k] ?? 0) - (before?.[k] ?? 0);
  return { lost: d('packetsLost'), concealed: d('concealedSamples') - d('silentConcealedSamples'), samples: d('totalSamplesReceived') };
}

export function createQueue(send, max = 900) {
  const waiting = [];
  let dropped = 0;
  const flush = () => { while (waiting.length && send(waiting[0])) waiting.shift(); };
  return {
    push(line) {
      const text = JSON.stringify({ type: 'rec', t: Date.now(), ...line });
      if (text.length > 60000) return;
      if (waiting.length >= max) { waiting.shift(); dropped++; }
      waiting.push(text);
      flush();
    },
    flush,
    get waiting() { return waiting.length; },
    get dropped() { return dropped; },
  };
}

export function startRecorder({ session, video }) {
  const queue = createQueue((text) => session()?.sendRaw?.(text) ?? false);
  let pc = null;
  let last = {};
  let shown = { n: 0, max: 0, slow: [], at: 0, presented: 0, missed: 0 };
  const onFrame = (now, meta) => {
    if (shown.at) {
      const gap = now - shown.at;
      if (gap > shown.max) shown.max = gap;
      if (gap > SLOW_MS && shown.slow.length < 40) shown.slow.push([Date.now(), Math.round(gap)]);
      const jump = meta.presentedFrames - shown.presented - 1;
      if (jump > 0) shown.missed += jump;
    }
    shown.n++;
    shown.at = now;
    shown.presented = meta.presentedFrames;
    video.requestVideoFrameCallback(onFrame);
  };
  video?.requestVideoFrameCallback?.(onFrame);
  const tick = async () => {
    const cur = session();
    const line = { k: 's', conn: cur?.pc?.connectionState ?? 'none', vis: document.visibilityState === 'visible' ? 1 : 0 };
    line.show = { n: shown.n, max: Math.round(shown.max), slow: shown.slow, missed: shown.missed };
    shown = { ...shown, n: 0, max: 0, slow: [], missed: 0 };
    if (cur?.pc !== pc) { pc = cur?.pc ?? null; last = {}; }
    try {
      const now = {};
      if (pc && pc.connectionState !== 'closed') {
        for (const r of (await pc.getStats()).values()) {
          if (r.type === 'inbound-rtp') now[r.kind] = r;
          else if (r.type === 'candidate-pair' && r.nominated && r.state === 'succeeded') now.pair = r;
        }
      }
      if (now.video) line.v = videoDelta(now.video, last.video);
      if (now.audio) line.a = audioDelta(now.audio, last.audio);
      if (now.pair) line.rtt = Math.round((now.pair.currentRoundTripTime ?? 0) * 1000);
      if (now.video && !last.video) delete line.v; // the first reading counts from the start of the session
      last = now;
    } catch {}
    if (queue.dropped) line.unsent = queue.dropped;
    queue.push(line);
  };
  setInterval(tick, 1000);
  document.addEventListener('visibilitychange', () => queue.push({ k: 'page', what: document.visibilityState }));
  window.addEventListener('error', (e) => queue.push({ k: 'page', what: 'error', text: String(e.message).slice(0, 300) }));
  window.addEventListener('unhandledrejection', (e) => queue.push({ k: 'page', what: 'rejection', text: String(e.reason).slice(0, 300) }));
  // For the Deck's plugin: its log and sensors, and the "Mark a problem" button.
  window.trRec = {
    push: (line) => { queue.push(line); return true; },
    mark: (text) => { queue.push({ k: 'mark', text: String(text || '').slice(0, 200) }); return Boolean(session()?.id); },
    enable: (on) => session()?.sendRaw?.(JSON.stringify({ type: 'rec-enable', on: on !== false })) ?? false,
  };
}
