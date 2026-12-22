import { test } from 'node:test';
import assert from 'node:assert/strict';
import { applyUrlLimits, cleanLimits, saveStreamLimits, streamLimits, limitSize } from '../web/stream-settings.js';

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

test('limits sent by the Deck in the link replace the saved ones', () => {
  const store = new Map();
  const storage = { getItem: (k) => store.get(k) ?? null, setItem: (k, v) => store.set(k, v) };
  saveStreamLimits({ fps: 30, mbps: 10, height: 720 }, storage);
  assert.equal(applyUrlLimits('?steam=1', storage), null);
  assert.equal(applyUrlLimits('?limits=1;alert(1)', storage), null);
  assert.deepEqual(streamLimits(storage), { fps: 30, mbps: 10, height: 720 });
  assert.deepEqual(applyUrlLimits('?steam=1&limits=60,0,800', storage), { fps: 60, mbps: 0, height: 800 });
  assert.deepEqual(applyUrlLimits('?limits=0,0,0', storage), { fps: 0, mbps: 0, height: 0 });
});
