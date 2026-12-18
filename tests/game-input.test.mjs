import test from 'node:test';
import assert from 'node:assert/strict';
import { inputSender } from '../web/input-sender.js';
import { padState } from '../web/game-input.js';

function channels() {
  const rel = [];
  const unrel = [];
  const mk = (out) => ({
    readyState: 'open',
    bufferedAmount: 0,
    send(data) {
      out.push(new Uint8Array(data.buffer ? data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength) : data.slice(0)));
    },
  });
  return { rel, unrel, channel: mk(rel), mouseChannel: mk(unrel) };
}

const i16 = (f, o) => new DataView(f.buffer).getInt16(o, true);

test('relative motion: 6-byte frames on the reliable channel, fractions carried', () => {
  const { rel, unrel, channel, mouseChannel } = channels();
  const send = inputSender(channel, mouseChannel);
  send({ type: 'pointer', action: 'rel', dx: 3.6, dy: -2.2 });
  assert.equal(rel.length, 1);
  assert.equal(unrel.length, 0);
  assert.deepEqual([rel[0][0], rel[0].length, i16(rel[0], 2), i16(rel[0], 4)], [0x40, 6, 3, -2]);
  // The kept fractions (0.6, -0.2) add to the next motion; a key press flushes it first.
  send({ type: 'pointer', action: 'rel', dx: 0.5, dy: -0.9 });
  send({ type: 'key', action: 'down', code: 'KeyW', modifiers: 0 });
  const relFrames = rel.filter((f) => f[0] === 0x40);
  assert.equal(relFrames.length, 2);
  assert.deepEqual([i16(relFrames[1], 2), i16(relFrames[1], 4)], [1, -1]);
  assert.equal(rel[rel.length - 1][0], 0x05, 'key after the motion it follows');
});

test('relative motion coalesces while the channel is busy and splits large moves', () => {
  const { rel, channel } = channels();
  const send = inputSender(channel);
  channel.bufferedAmount = 100;
  send({ type: 'pointer', action: 'rel', dx: 20000, dy: 0 });
  send({ type: 'pointer', action: 'rel', dx: 20000, dy: 5 });
  assert.equal(rel.length, 0);
  channel.bufferedAmount = 0;
  channel.onbufferedamountlow();
  const sum = rel.reduce((a, f) => [a[0] + i16(f, 2), a[1] + i16(f, 4)], [0, 0]);
  assert.deepEqual(sum, [40000, 5]);
  assert.equal(rel.length, 2, '40000 px does not fit one int16 frame');
});

test('buttons under pointer lock carry no position', () => {
  const { rel, channel } = channels();
  const send = inputSender(channel);
  send({ type: 'pointer', action: 'button', button: 2, down: true });
  send({ type: 'pointer', action: 'button', button: 2, down: false });
  assert.deepEqual(rel.map((f) => [...f]), [[0x41, 2, 1], [0x41, 2, 0]]);
});

test('gamepad frames go on the unreliable channel when open', () => {
  const { rel, unrel, channel, mouseChannel } = channels();
  const send = inputSender(channel, mouseChannel);
  send({ type: 'gamepad', index: 1, buttons: 0x10001, axes: [-1, 1, 0.5, -2], lt: 1, rt: 0.5 });
  assert.equal(rel.length, 0);
  const f = unrel[0];
  assert.equal(f.length, 16);
  assert.equal(f[0], 0x42);
  assert.equal(f[1], 1);
  assert.equal(new DataView(f.buffer).getUint32(2, true), 0x10001);
  assert.deepEqual([i16(f, 6), i16(f, 8), i16(f, 10), i16(f, 12)], [-32767, 32767, 16384, -32767]);
  assert.deepEqual([f[14], f[15]], [255, 128]);
  mouseChannel.readyState = 'closed';
  send({ type: 'gamepad', index: 0, buttons: 0, axes: [0, 0, 0, 0], lt: 0, rt: 0 });
  assert.equal(rel.length, 1, 'falls back to the reliable channel');
});

test('padState maps the standard layout with a small dead zone', () => {
  const buttons = Array.from({ length: 17 }, () => ({ pressed: false, value: 0 }));
  buttons[0] = { pressed: true, value: 1 };
  buttons[6] = { pressed: false, value: 0.4 };
  buttons[7] = { pressed: true, value: 1 };
  buttons[16] = { pressed: true, value: 1 };
  const s = padState({ buttons, axes: [0.01, -0.5, 1.2, 0] });
  assert.equal(s.buttons, (1 << 0) | (1 << 7) | (1 << 16));
  assert.deepEqual(s.axes, [0, -0.5, 1, 0]);
  assert.equal(s.lt, 0.4);
  assert.equal(s.rt, 1);
  // Extra buttons past the standard 17 are ignored.
  const many = padState({ buttons: [...buttons, { pressed: true, value: 1 }], axes: [] });
  assert.equal(many.buttons & ~0x1ffff, 0);
});
