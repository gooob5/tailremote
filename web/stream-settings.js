// Remote Play's client limits: frame rate, bandwidth and resolution. 0 means Automatic.
const KEY = 'tailremote.stream';
const HEIGHTS = { 360: 640, 540: 960, 720: 1280, 800: 1280, 1080: 1920, 1440: 2560 };

export function cleanLimits(value) {
  const fps = value?.fps === 30 || value?.fps === 60 ? value.fps : 0;
  const mbps = Number.isInteger(value?.mbps) && value.mbps >= 1 && value.mbps <= 50 ? value.mbps : 0;
  const height = Object.hasOwn(HEIGHTS, value?.height) ? Number(value.height) : 0;
  return { fps, mbps, height };
}

export function streamLimits(storage = globalThis.localStorage) {
  try {
    return cleanLimits(JSON.parse(storage.getItem(KEY) || '{}'));
  } catch {
    return cleanLimits(null);
  }
}

export function saveStreamLimits(value, storage = globalThis.localStorage) {
  const next = cleanLimits({ ...streamLimits(storage), ...value });
  storage.setItem(KEY, JSON.stringify(next));
  return next;
}

export function limitSize(height) {
  return height ? { maxWidth: HEIGHTS[height], maxHeight: height } : null;
}
