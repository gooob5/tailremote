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

import { installSteamDeck, featureBytes, isDeckReport, isDeckPad, hasMotion, LIZARD_OFF, IMU_ENABLE, LIZARD_ON, LIZARD_WATCHDOG } from '../web/steamdeck-hid.js';

function fakeDeck() {
  const listeners = {};
  const sent = [];
  let last = null;
  return {
    vendorId: 0x28de,
    productId: 0x1205,
    collections: [{ usagePage: 0xffff }],
    opened: false,
    sent,
    async open() { this.opened = true; },
    async close() { this.opened = false; },
    async sendFeatureReport(id, data) { sent.push([id, [...data]]); last = data; },
    async receiveFeatureReport() {
      // The real controller answers with the command byte first; hidraw adds a report-ID 0.
      const out = new Uint8Array(65);
      out[1] = last[0];
      out[2] = 0x07;
      return new DataView(out.buffer);
    },
    addEventListener(t, f) { listeners[t] = f; },
    removeEventListener(t) { delete listeners[t]; },
    emit(bytes) { listeners.inputreport?.({ data: new DataView(new Uint8Array(bytes).buffer) }); },
  };
}

function fakeWin(granted) {
  return {
    navigator: {
      hid: { getDevices: async () => granted, requestDevice: async () => granted, addEventListener() {} },
      getGamepads: () => [{ id: 'Steam Virtual Gamepad (Vendor: 28de Product: 11ff)', connected: true }],
    },
    addEventListener() {},
  };
}

test('Steam Deck: a granted controller is opened, announced, and its raw reports forwarded', async () => {
  const dev = fakeDeck();
  const out = [];
  const button = { hidden: true, setAttribute(k, v) { this[k] = v; }, addEventListener() {} };
  const deck = installSteamDeck({ button, send: (e) => out.push(e), getHost: () => ({ steamDeck: true }), win: fakeWin([dev]) });
  await deck.refresh();
  assert.ok(deck.isActive());
  assert.equal(button.hidden, false);
  assert.equal(button['aria-pressed'], 'true');
  // Only read-only queries go to the real controller: attributes and serial.
  assert.deepEqual(dev.sent.map(([, d]) => d[0]), [0x83, 0xae]);
  const hello = out.find((e) => e.type === 'steamdeck-hello');
  assert.ok(hello.attrs.startsWith('8307') && hello.attrs.length === 128, hello.attrs.slice(0, 8));
  assert.ok(hello.serial.startsWith('ae07'));
  dev.emit([0x01, 0x00, 0x09, 0x40, ...Array(60).fill(1)]);
  dev.emit([0x01, 0x00, 0x01, 0x40, ...Array(60).fill(1)]); // not a Deck state report: dropped
  const reports = out.filter((e) => e.type === 'steamdeck');
  assert.equal(reports.length, 1);
  assert.equal(reports[0].data.length, 64);
  // A new host session gets the announcement again.
  await deck.refresh();
  assert.equal(out.filter((e) => e.type === 'steamdeck-hello').length, 2);
});

function timedWin(granted) {
  const timers = [];
  return Object.assign(fakeWin(granted), {
    timers,
    setTimeout(fn) { timers.push(fn); return timers.length; },
    clearTimeout() {},
  });
}
const tick = () => new Promise((r) => setImmediate(r));
const mkButton = () => ({ hidden: true, setAttribute(k, v) { this[k] = v; }, addEventListener() {} });

test('Steam Deck: a controller granted before the page loaded shows the button and starts on its own', async () => {
  const dev = fakeDeck();
  const out = [];
  const button = mkButton();
  // No refresh() call, no gamepadconnected event: the load itself finds it.
  const deck = installSteamDeck({ button, send: (e) => out.push(e), getHost: () => ({ steamDeck: true }), win: timedWin([dev]) });
  await tick();
  await tick();
  assert.equal(deck.isActive(), true);
  assert.equal(button.hidden, false);
  assert.ok(out.some((e) => e.type === 'steamdeck-hello'));
});

test('Steam Deck: granted but the host cannot take it: button stays hidden, nothing opened', async () => {
  const dev = fakeDeck();
  const button = mkButton();
  installSteamDeck({ button, send: () => {}, getHost: () => ({}), win: timedWin([dev]) });
  await tick();
  assert.equal(button.hidden, true);
  assert.equal(dev.opened, false);
});

test('Steam Deck: launcher opens (alwaysShow) show the button before any grant', async () => {
  const button = mkButton();
  const win = timedWin([]);
  win.navigator.getGamepads = () => [];
  installSteamDeck({ button, alwaysShow: true, send: () => {}, getHost: () => ({ steamDeck: true }), win });
  await tick();
  assert.equal(button.hidden, false);
  assert.equal(button['aria-pressed'], 'false');
});

test('Steam Deck: a silent controller gets lizard mode switched off, and back on at stop', async () => {
  const dev = fakeDeck();
  const win = timedWin([dev]);
  let host = { steamDeck: true };
  const deck = installSteamDeck({ button: mkButton(), send: () => {}, getHost: () => host, win });
  await tick();
  await tick();
  assert.equal(deck.isActive(), true);
  const before = dev.sent.length;
  await win.timers.at(-1)(); // 1.5 s of silence
  const cmds = dev.sent.slice(before).map(([, d]) => d);
  assert.deepEqual(cmds.map((d) => d.slice(0, LIZARD_OFF[0].length)[0]), [0x81, 0x87, 0x87]);
  assert.deepEqual(cmds[1].slice(0, LIZARD_OFF[1].length), LIZARD_OFF[1]);
  assert.equal(deck.lizardOff(), true);
  // The host goes away: the passthrough stops and the Deck gets its mouse and keys back.
  host = {};
  await deck.refresh();
  await tick();
  const after = dev.sent.slice(before + 3).map(([, d]) => d[0]);
  assert.deepEqual(after, LIZARD_ON.map((c) => c[0]));
  assert.equal(dev.opened, false);
});

test('Steam Deck: a controller that already streams is left alone', async () => {
  const dev = fakeDeck();
  const win = timedWin([dev]);
  const deck = installSteamDeck({ button: mkButton(), send: () => {}, getHost: () => ({ steamDeck: true }), win });
  await tick();
  await tick();
  const moving = [0x01, 0x00, 0x09, 0x40, ...Array(60).fill(0)];
  moving[28] = 0x00; moving[29] = 0x40; // accel Z at rest: gravity
  dev.emit(moving);
  const before = dev.sent.length;
  await win.timers.at(-1)();
  assert.equal(dev.sent.length, before);
  assert.equal(deck.lizardOff(), false);
});

test('Steam Deck: reports with gyro and accel all zero count as lizard mode, and the watchdog is fed', async () => {
  const dev = fakeDeck();
  const win = timedWin([dev]);
  let feed;
  win.setInterval = (fn, ms) => { feed = { fn, ms }; return 7; };
  win.clearInterval = () => { feed = null; };
  let host = { steamDeck: true };
  const deck = installSteamDeck({ button: mkButton(), send: () => true, getHost: () => host, win });
  await tick();
  await tick();
  dev.emit([0x01, 0x00, 0x09, 0x40, ...Array(60).fill(0)]);
  assert.equal(hasMotion(new Uint8Array(64)), false);
  const before = dev.sent.length;
  await win.timers.at(-1)();
  assert.equal(deck.lizardOff(), true);
  assert.deepEqual(dev.sent.slice(before).map(([, d]) => d.slice(0, 17)), [...LIZARD_OFF, ...IMU_ENABLE].map((c) => [...c, ...Array(17 - c.length).fill(0)]));
  assert.equal(feed.ms, 1000);
  const b2 = dev.sent.length;
  await feed.fn();
  assert.deepEqual(dev.sent.slice(b2).map(([, d]) => d[0]), LIZARD_WATCHDOG.map((c) => c[0]));
  host = {};
  await deck.refresh();
  assert.equal(feed, null);
});

test('Steam Deck: the hello is retried until the data channel takes it, and again for a new session', async () => {
  const dev = fakeDeck();
  const win = timedWin([dev]);
  const sent = [];
  let open = false;
  const deck = installSteamDeck({ button: mkButton(), send: (e) => { if (!open) return false; sent.push(e); return true; },
    getHost: () => ({ steamDeck: true }), win });
  await tick();
  await tick();
  assert.equal(deck.isActive(), true);
  assert.equal(sent.length, 0); // channel not open: nothing delivered yet
  const retry = win.timers.filter((f) => f.name === 'announce').at(-1);
  open = true;
  retry();
  assert.equal(sent.filter((e) => e.type === 'steamdeck-hello').length, 1);
  await deck.refresh(); // reconnect
  assert.equal(sent.filter((e) => e.type === 'steamdeck-hello').length, 2);
});

test('Steam Deck: nothing happens on hosts without steamDeck', async () => {
  const dev = fakeDeck();
  const out = [];
  const deck = installSteamDeck({ button: null, send: (e) => out.push(e), getHost: () => ({}), win: fakeWin([dev]) });
  await deck.refresh();
  assert.equal(deck.isActive(), false);
  assert.equal(out.length, 0);
  assert.equal(dev.opened, false);
});

test('Steam Deck frames: 0x43 + 64 raw bytes on the unreliable channel', () => {
  const { rel, unrel, channel, mouseChannel } = channels();
  const send = inputSender(channel, mouseChannel);
  const data = new Uint8Array(64).fill(9);
  data.set([1, 0, 9, 64]);
  assert.equal(send({ type: 'steamdeck', data }), true);
  assert.equal(rel.length, 0);
  assert.equal(unrel[0].length, 65);
  assert.equal(unrel[0][0], 0x43);
  assert.deepEqual([...unrel[0].subarray(1, 5)], [1, 0, 9, 64]);
  assert.equal(send({ type: 'steamdeck', data: new Uint8Array(10) }), false);
});

test('Steam Deck helpers', () => {
  assert.ok(isDeckReport(new Uint8Array([1, 0, 9, ...Array(61).fill(0)])));
  assert.ok(!isDeckReport(new Uint8Array(63)));
  assert.ok(isDeckPad({ id: 'Steam Virtual Gamepad (Vendor: 28de Product: 11ff)' }));
  assert.ok(!isDeckPad({ id: 'Xbox Wireless Controller (Vendor: 045e Product: 0b13)' }));
  const withId = new Uint8Array(65);
  withId[1] = 0x83;
  assert.equal(featureBytes(new DataView(withId.buffer))[0], 0x83);
  assert.equal(featureBytes(new DataView(withId.buffer)).length, 64);
});

test('Steam Deck: no passthrough while Steam is not running on the host (the Deck stays a mouse); it starts once Steam is up', async () => {
  const dev = fakeDeck();
  const win = timedWin([dev]);
  let host = { steamDeck: true, steamRunning: false };
  let ticker;
  win.setInterval = (fn) => { ticker = fn; return 1; };
  let refreshed = 0;
  const deck = installSteamDeck({ button: mkButton(), alwaysShow: true, send: () => true, getHost: () => host, win,
    refreshHost: async () => { refreshed++; host = { steamDeck: true, steamRunning: true }; } });
  await tick();
  await tick();
  assert.equal(deck.isActive(), false);
  assert.equal(dev.opened, false);
  await ticker(); // the poll refreshes the host status, sees Steam, starts
  await tick();
  await tick();
  assert.equal(refreshed, 1);
  assert.equal(deck.isActive(), true);
});
