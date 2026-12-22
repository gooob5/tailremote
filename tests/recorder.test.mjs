import test from 'node:test';
import assert from 'node:assert/strict';
import { audioDelta, createQueue, videoDelta } from '../web/recorder.js';

test('one second of video stats', () => {
  const a = { timestamp: 1000, framesReceived: 10, framesDecoded: 10, bytesReceived: 0, totalDecodeTime: 0.01, jitterBufferDelay: 0, jitterBufferEmittedCount: 0 };
  const b = { timestamp: 2000, framesReceived: 70, framesDecoded: 69, framesDropped: 1, bytesReceived: 1250000, totalDecodeTime: 0.128, jitterBufferDelay: 0.59, jitterBufferEmittedCount: 59, frameWidth: 1280, frameHeight: 800 };
  const d = videoDelta(b, a);
  assert.deepEqual([d.recv, d.dec, d.drop, d.kbps, d.decMs, d.bufMs, d.w, d.h], [60, 59, 1, 10000, 2, 10, 1280, 800]);
});

test('silent concealment is not a sound problem', () => {
  assert.equal(audioDelta({ concealedSamples: 960, silentConcealedSamples: 960 }, {}).concealed, 0);
});

test('lines wait while the connection is down, oldest first', () => {
  let up = false;
  const sent = [];
  const q = createQueue((x) => { if (up) sent.push(JSON.parse(x)); return up; }, 3);
  for (let i = 0; i < 5; i++) q.push({ i });
  assert.equal(q.waiting, 3);
  assert.equal(q.dropped, 2);
  up = true;
  q.push({ i: 5 });
  assert.deepEqual(sent.map((x) => x.i), [3, 4, 5]);
  assert.equal(q.waiting, 0);
});
