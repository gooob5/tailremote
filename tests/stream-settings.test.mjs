import { test } from 'node:test';
import assert from 'node:assert/strict';
import { cleanLimits, saveStreamLimits, streamLimits, limitSize } from '../web/stream-settings.js';

test('stream limits keep only Remote Play choices', () => {
  assert.deepEqual(cleanLimits({ fps: 45, mbps: 500, height: 123 }), { fps: 0, mbps: 0, height: 0 });
  const store = new Map();
  const storage = { getItem: (k) => store.get(k) ?? null, setItem: (k, v) => store.set(k, v) };
  saveStreamLimits({ fps: 30 }, storage);
  saveStreamLimits({ mbps: 10, height: 720 }, storage);
  assert.deepEqual(streamLimits(storage), { fps: 30, mbps: 10, height: 720 });
  assert.deepEqual(limitSize(720), { maxWidth: 1280, maxHeight: 720 });
  assert.equal(limitSize(0), null);
});
