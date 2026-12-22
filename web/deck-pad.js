const KEYS = { 0: 'Enter', 1: 'Escape', 2: 'Backspace', 3: 'Space', 4: 'PageUp', 5: 'PageDown', 12: 'ArrowUp', 13: 'ArrowDown', 14: 'ArrowLeft', 15: 'ArrowRight' };
const MOUSE = { 7: 0, 6: 2, 11: 0 };
const curve = (v) => (Math.abs(v) < 0.12 ? 0 : Math.sign(v) * ((Math.abs(v) - 0.12) / 0.88) ** 2);

// A controller as mouse and keyboard, for desktop streams (never while a game is streamed:
// games get the controller itself). Every controller has its own state.
export function createDeskPad(send) {
  const pads = new Map();
  return (pad, now) => {
    let one = pads.get(pad.index);
    if (!one) pads.set(pad.index, (one = createOne(send)));
    one(pad, now);
    if (!pad.connected) pads.delete(pad.index);
  };
}

function createOne(send) {
let prev = 0;
let t = 0;
let ax = 0;
let ay = 0;
return (pad, now) => {
let b = 0;
for (let i = 0; i < 16; i++) if (pad.buttons[i]?.pressed || pad.buttons[i]?.value > 0.5) b |= 1 << i;
const changed = b ^ prev;
for (let i = 0; i < 16; i++) {
if (!(changed & (1 << i))) continue;
const down = Boolean(b & (1 << i));
if (i in KEYS) send({ type: 'key', action: down ? 'down' : 'up', code: KEYS[i], modifiers: 0, repeat: false });
else if (i in MOUSE) send({ type: 'pointer', action: 'button', button: MOUSE[i], down });
}
prev = b;
const dt = t ? Math.min(50, now - t) / 1000 : 0;
t = now;
ax += curve(pad.axes[2] || 0) * 1400 * dt;
ay += curve(pad.axes[3] || 0) * 1400 * dt;
const ix = Math.trunc(ax);
const iy = Math.trunc(ay);
if (ix || iy) {
ax -= ix;
ay -= iy;
send({ type: 'pointer', action: 'rel', dx: ix, dy: iy });
}
const sx = curve(pad.axes[0] || 0) * 900 * dt;
const sy = curve(pad.axes[1] || 0) * 900 * dt;
if (sx || sy) send({ type: 'wheel', dx: sx, dy: sy, modifiers: 0 });
};
}
