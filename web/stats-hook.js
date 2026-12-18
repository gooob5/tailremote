// Stream statistics for diagnosis: window.__trStats() resolves to the current
// numbers (video bitrate, frame rate, jitter, round trip, decode time, and what
// the host reports about its capture and encoder), and ?hud=1 prints them on
// screen once a second. Read-only; nothing is sent except the host's own
// /api/sessions/<id>/stats request that the panel already makes.

const num = (v) => (Number.isFinite(v) ? v : null);
const round = (v, digits = 1) => (v === null ? null : Number(v.toFixed(digits)));

// report: RTCStatsReport (or a Map of stats). prev: what the last call returned in `next`.
// nowMs: the viewer's clock. The report's own timestamp is the time of the last packet in
// Chrome, which stands still on a still picture.
export function summarizeStats(report, prev, nowMs = Date.now()) {
  let video = null;
  let pair = null;
  for (const r of report.values()) {
    if (r.type === 'inbound-rtp' && (r.kind === 'video' || r.mediaType === 'video')) video = r;
    if (r.type === 'candidate-pair' && r.nominated && r.state === 'succeeded') pair = r;
  }
  if (!video) return { stats: null, next: prev || null };
  const codec = video.codecId ? report.get(video.codecId)?.mimeType || '' : '';
  const now = {
    timestamp: nowMs,
    bytes: video.bytesReceived || 0,
    frames: video.framesDecoded || 0,
    decodeTime: video.totalDecodeTime || 0,
    jbDelay: video.jitterBufferDelay || 0,
    jbEmitted: video.jitterBufferEmittedCount || 0,
    received: video.packetsReceived || 0,
    lost: video.packetsLost || 0,
    dropped: video.framesDropped || 0,
  };
  const dt = prev && now.timestamp > prev.timestamp ? (now.timestamp - prev.timestamp) / 1000 : 0;
  const dFrames = prev ? now.frames - prev.frames : 0;
  const dJb = prev ? now.jbEmitted - prev.jbEmitted : 0;
  const dPackets = prev ? now.received - prev.received + Math.max(0, now.lost - prev.lost) : 0;
  const stats = {
    time: Date.now(),
    codec: codec.split('/')[1] || codec || null,
    decoder: video.decoderImplementation || null,
    width: num(video.frameWidth),
    height: num(video.frameHeight),
    // Over the time since the previous call (null on the first call):
    bitrateKbps: dt ? round(((now.bytes - prev.bytes) * 8) / 1000 / dt) : null,
    fps: dt ? round(dFrames / dt) : num(video.framesPerSecond),
    decodeMs: dFrames > 0 ? round(((now.decodeTime - prev.decodeTime) * 1000) / dFrames) : null,
    jitterBufferMs: dJb > 0 ? round(((now.jbDelay - prev.jbDelay) * 1000) / dJb) : null,
    lossPct: dPackets > 0 ? round((Math.max(0, now.lost - prev.lost) * 100) / dPackets) : null,
    // Right now / since the stream began:
    jitterMs: video.jitter !== undefined ? round(video.jitter * 1000) : null,
    rttMs: pair && Number.isFinite(pair.currentRoundTripTime) ? round(pair.currentRoundTripTime * 1000) : null,
    framesDecoded: now.frames,
    framesDropped: now.dropped,
    packetsLost: now.lost,
    freezeCount: video.freezeCount ?? null,
    pliCount: video.pliCount ?? null,
    nackCount: video.nackCount ?? null,
  };
  return { stats, next: now };
}

// Rates from two samples of the host's per-session stats record.
export function summarizeHost(rec, prev, nowMs) {
  if (!rec) return { host: null, next: prev || null };
  const next = { at: nowMs, frames: rec.framesEncoded || 0, bytes: rec.bytesEncoded || 0, captured: rec.captureFramesIn || 0 };
  const dt = prev && nowMs > prev.at ? (nowMs - prev.at) / 1000 : 0;
  const host = {
    encoder: rec.encoderImplementation || null,
    width: rec.frameWidth ?? null,
    height: rec.frameHeight ?? null,
    targetKbps: rec.targetBitrate ? Math.round(rec.targetBitrate / 1000) : null,
    encodedFps: dt ? round((next.frames - prev.frames) / dt) : null,
    captureFps: dt ? round((next.captured - prev.captured) / dt) : null,
    bitrateKbps: dt ? round(((next.bytes - prev.bytes) * 8) / 1000 / dt) : null,
    framesEncoded: next.frames,
    encoderErrors: rec.encoderErrors ?? null,
    encoderResets: rec.encoderResets ?? null,
    encodeBlockedMs: rec.encodeBlockedMs ?? null,
    sendBlockedMs: rec.sendBlockedMs ?? null,
    msSinceCaptureFrame: rec.msSinceCaptureFrame ?? null,
    captureStreamState: rec.captureStreamState ?? null,
    error: rec.error || null,
  };
  return { host, next };
}

export function hudText(s) {
  if (!s) return 'no video stream';
  const v = (x, unit = '') => (x === null || x === undefined ? '–' : `${x}${unit}`);
  const lines = [
    `${v(s.width)}x${v(s.height)} ${v(s.codec)} ${v(s.fps)} fps  ${v(s.bitrateKbps)} kbit/s`,
    `jitter ${v(s.jitterMs, ' ms')}  buffer ${v(s.jitterBufferMs, ' ms')}  decode ${v(s.decodeMs, ' ms')}  rtt ${v(s.rttMs, ' ms')}  loss ${v(s.lossPct, '%')}`,
  ];
  const h = s.host;
  if (h) {
    lines.push(
      `host ${v(h.encoder)} ${v(h.width)}x${v(h.height)}: capture ${v(h.captureFps)} fps, encode ${v(h.encodedFps)} fps, ` +
        `${v(h.bitrateKbps)}/${v(h.targetKbps)} kbit/s`,
    );
    const warn = [];
    if (h.encodeBlockedMs > 1000) warn.push(`encoder blocked ${h.encodeBlockedMs} ms`);
    if (h.sendBlockedMs > 1000) warn.push(`send blocked ${h.sendBlockedMs} ms`);
    if (h.encoderResets) warn.push(`encoder reset ${h.encoderResets}x`);
    if (h.encoderErrors) warn.push(`${h.encoderErrors} encoder errors`);
    if (h.msSinceCaptureFrame > 5000) warn.push(`no capture frame for ${Math.round(h.msSinceCaptureFrame / 1000)} s`);
    if (h.error) warn.push(h.error);
    if (warn.length) lines.push('! ' + warn.join(', '));
  }
  return lines.join('\n');
}

export function installStatsHook({ getSession, fetchHost, hud = false, win = window, doc = document, now = () => Date.now() }) {
  let prevVideo = null;
  let prevHost = null;
  let prevId = null;

  async function read() {
    const session = getSession();
    if (!session?.pc) return null;
    if (session.id !== prevId) {
      prevVideo = null;
      prevHost = null;
      prevId = session.id;
    }
    const report = await session.pc.getStats();
    const { stats, next } = summarizeStats(report, prevVideo, now());
    prevVideo = next;
    if (!stats) return null;
    if (session.id && fetchHost) {
      const rec = await Promise.resolve(fetchHost(session.id)).catch(() => null);
      const { host, next: nh } = summarizeHost(rec, prevHost, now());
      prevHost = nh;
      stats.host = host;
    }
    return stats;
  }
  win.__trStats = read;

  let timer = null;
  if (hud) {
    const el = doc.createElement('pre');
    el.id = 'trHud';
    el.setAttribute('aria-hidden', 'true');
    el.style.cssText =
      'position:fixed;left:8px;top:8px;margin:0;padding:6px 8px;z-index:2147483647;pointer-events:none;' +
      'font:12px/1.35 ui-monospace,Menlo,Consolas,monospace;color:#d6ffd6;background:rgba(0,0,0,.62);' +
      'border-radius:6px;white-space:pre;max-width:96vw;overflow:hidden';
    doc.body.appendChild(el);
    const tick = async () => {
      try {
        el.textContent = hudText(await read());
      } catch {
        el.textContent = 'stats unavailable';
      }
    };
    tick();
    timer = win.setInterval(tick, 1000);
  }
  return { read, stop: () => timer !== null && win.clearInterval(timer) };
}
