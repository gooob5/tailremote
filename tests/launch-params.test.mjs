import test from 'node:test';
import assert from 'node:assert/strict';
import { parseLaunchParams, resolveLaunch, gameMaxSize, isDeckViewer, deckDisplaySize } from '../web/launch-params.js';
import { createJitterBufferController } from '../web/codec.js';

test('launch parameters: game mode, steam and resolution', () => {
  assert.deepEqual(parseLaunchParams(''), { game: false, steam: false, res: null });
  assert.deepEqual(parseLaunchParams('?mode=game&steam=1&res=deck'),
    { game: true, steam: true, res: { width: 1280, height: 800 } });
  assert.equal(parseLaunchParams('?game=1').game, true);
  assert.equal(parseLaunchParams('?mode=GAME').game, true);
  assert.equal(parseLaunchParams('?steam=bigpicture').steam, true);
  assert.equal(parseLaunchParams('?mode=desktop').game, false);
  assert.equal(parseLaunchParams('?steam=0').steam, false);
  assert.deepEqual(parseLaunchParams('?res=1920x1080').res, { width: 1920, height: 1080 });
  assert.equal(parseLaunchParams('?res=native').res, null);
});

test('launch parameters: out-of-range or malformed res is ignored', () => {
  for (const bad of ['?res=10x10', '?res=99999x99999', '?res=axb', '?res=1280', '?res=1280x800x2', '?res=']) {
    assert.equal(parseLaunchParams(bad).res, null, bad);
  }
});

test('launch parameters: game mode and res survive a reload, steam does not', () => {
  const store = new Map();
  const storage = { getItem: (k) => store.get(k) ?? null, setItem: (k, v) => store.set(k, v) };
  const first = resolveLaunch('?mode=game&steam=1&res=deck', storage);
  assert.equal(first.steam, true);
  const reload = resolveLaunch('', storage); // the viewer rewrites the URL to /display/..
  assert.deepEqual(reload, { game: true, steam: false, res: { width: 1280, height: 800 } });
  const plain = resolveLaunch('', { getItem: () => null, setItem() {} });
  assert.equal(plain.game, false);
  // Broken storage never throws.
  assert.equal(resolveLaunch('', { getItem() { throw new Error('x'); }, setItem() {} }).game, false);
});

test('game mode stream size: res wins, otherwise the screen in physical pixels', () => {
  assert.deepEqual(gameMaxSize({ res: { width: 1280, height: 800 } }, 3840, 2160, 2), { maxWidth: 1280, maxHeight: 800 });
  assert.deepEqual(gameMaxSize({ res: null }, 1280, 800, 1), { maxWidth: 1280, maxHeight: 800 });
  assert.deepEqual(gameMaxSize({ res: null }, 1280, 800, 1.25), { maxWidth: 1600, maxHeight: 1000 });
  assert.deepEqual(gameMaxSize({ res: null }, 1281, 801, 1), { maxWidth: 1280, maxHeight: 800 }); // even sizes only
  assert.equal(gameMaxSize({ res: null }, 0, 0, 1), null);
});

test('jitter buffer: game streaming keeps the target at or near zero', async () => {
  const run = async (rttSeconds, opts) => {
    const receiver = { jitterBufferTarget: undefined, playoutDelayHint: undefined };
    const pc = {
      connectionState: 'connected',
      getStats: async () => new Map([['p', { type: 'candidate-pair', selected: true, currentRoundTripTime: rttSeconds }]]),
    };
    const jb = createJitterBufferController(pc, () => true, opts);
    jb.setReceiver(receiver);
    jb.start();
    await new Promise((r) => setTimeout(r, 260));
    jb.stop();
    return receiver.jitterBufferTarget;
  };
  assert.equal(await run(0.008, { lowLatency: true }), 0); // 8 ms: normal mode would leave it alone
  assert.equal(await run(0.008, {}), undefined);
  assert.equal(await run(0.03, { lowLatency: true }), 10);
  assert.equal(await run(0.03, {}), 30);
  assert.equal(await run(0.1, { lowLatency: true }), 30);
  assert.equal(await run(0.1, {}), 50);
});

import { safeReturnUrl, resolveReturn, createExitChord, deckSelectStart, padSelectStart } from '../web/exit.js';

test('exit: only plain http(s) return URLs are followed', () => {
  const base = 'http://host:7442/';
  assert.equal(safeReturnUrl('http://192.168.1.5:8080/picker', base), 'http://192.168.1.5:8080/picker');
  assert.equal(safeReturnUrl('https://deck.local/?a=1', base), 'https://deck.local/?a=1');
  assert.equal(safeReturnUrl('/devices', base), 'http://host:7442/devices'); // same origin
  for (const bad of ['javascript:alert(1)', 'data:text/html,x', 'file:///etc/passwd', 'steam://open/main',
    'http://user:pw@evil.test/', '', null, undefined, 'http://' + 'a'.repeat(2100)]) {
    assert.equal(safeReturnUrl(bad, base), null, String(bad).slice(0, 30));
  }
});

test('exit: the return URL comes from ?return= and survives a reload', () => {
  const store = new Map();
  const storage = { getItem: (k) => store.get(k) ?? null, setItem: (k, v) => store.set(k, v) };
  const base = 'http://host:7442/';
  const first = resolveReturn('?mode=game&return=' + encodeURIComponent('http://picker.local:9000/devices?x=1'), base, storage);
  assert.equal(first, 'http://picker.local:9000/devices?x=1');
  assert.equal(resolveReturn('', base, storage), first); // URL rewritten to /display/..
  assert.equal(resolveReturn('?return=javascript:alert(1)', base, { getItem: () => null, setItem() {} }), null);
  assert.equal(resolveReturn('', base, { getItem() { throw new Error('x'); }, setItem() {} }), null);
});

test('exit chord: Select + Start held 1.2 s fires once, and again only after release', () => {
  let fired = 0;
  const chord = createExitChord({ holdMs: 1200, onFire: () => fired++ });
  assert.equal(chord.update(true, false, 0), false);
  assert.equal(chord.update(true, true, 100), false);
  assert.equal(chord.update(true, true, 1000), false);
  assert.equal(chord.update(true, true, 1300), true);
  assert.equal(chord.update(true, true, 2600), false); // still held: no repeat
  assert.equal(fired, 1);
  chord.update(false, false, 2700);
  chord.update(true, true, 2800);
  assert.equal(chord.update(true, true, 4100), true);
  assert.equal(fired, 2);
  // A short press never fires, and letting go resets the timer.
  const c2 = createExitChord({ holdMs: 1200, onFire: () => fired++ });
  c2.update(true, true, 0);
  c2.update(true, false, 900);
  assert.equal(c2.update(true, true, 1500), false);
});

test('exit chord inputs: Deck raw report bits and standard-mapping pads', () => {
  const r = new Uint8Array(64);
  assert.deepEqual(deckSelectStart(r), { select: false, start: false });
  r[9] = 0x10;
  assert.deepEqual(deckSelectStart(r), { select: true, start: false });
  r[9] = 0x50;
  assert.deepEqual(deckSelectStart(r), { select: true, start: true });
  const pad = { mapping: 'standard', buttons: Array.from({ length: 17 }, () => ({ pressed: false })) };
  pad.buttons[8].pressed = true;
  pad.buttons[9].pressed = true;
  assert.deepEqual(padSelectStart(pad), { select: true, start: true });
  assert.deepEqual(padSelectStart({ ...pad, mapping: '' }), { select: false, start: false });
  assert.deepEqual(padSelectStart(null), { select: false, start: false });
});

test('Deck viewer detection and its display size', () => {
  assert.equal(isDeckViewer(parseLaunchParams('?steam=1'), 1920, 1080), true);
  assert.equal(isDeckViewer(parseLaunchParams('?mode=game&res=deck'), 1920, 1080), true);
  assert.equal(isDeckViewer(parseLaunchParams('?mode=game&res=1920x1080'), 1920, 1080), false);
  assert.equal(isDeckViewer(parseLaunchParams(''), 1280, 800), true); // the Deck's own screen, plain HCPC
  assert.equal(isDeckViewer(parseLaunchParams(''), 800, 1280), true);
  assert.equal(isDeckViewer(parseLaunchParams(''), 1920, 1080), false);
  assert.deepEqual(deckDisplaySize(parseLaunchParams('?steam=1')), { width: 1280, height: 800 });
  assert.deepEqual(deckDisplaySize(parseLaunchParams('?res=1600x900')), { width: 1600, height: 900 });
});

test('a desktop link after a game stream in the same tab is a desktop stream', () => {
  const store = new Map();
  const storage = { getItem: (k) => store.get(k) ?? null, setItem: (k, v) => store.set(k, v), removeItem: (k) => store.delete(k) };
  assert.equal(resolveLaunch('?mode=game&res=deck&limits=0,0,0', storage).game, true);
  assert.equal(resolveLaunch('', storage).game, true); // reload keeps game mode
  assert.equal(resolveLaunch('?limits=0,0,0', storage).game, false);
  assert.equal(resolveLaunch('', storage).game, false);
});
