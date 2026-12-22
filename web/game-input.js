// Game input for hosts that support it (Linux GNOME/KDE/X11 hosts advertise
// relativePointer and gamepads in /api/status):
//   - Game mode: full screen, pointer lock with raw relative mouse motion and
//     keyboard lock, so games that turn the camera with the mouse work and
//     keys such as Esc reach the game. Hold Esc (or press it, without
//     keyboard lock) to leave.
//   - Gamepads: the browser's controllers are sent to the host, which shows
//     them to games as Xbox 360 pads.
// Other hosts never see these messages.

const BUTTON_COUNT = 17; // W3C standard gamepad buttons
const PAD_HEARTBEAT_MS = 100; // resend unchanged state so a lost frame cannot leave a button held
const PAD_REPEAT_MS = 8; // the same just after a change: frames can get lost, and a tap is over before the next heartbeat
const PAD_REPEAT_FOR_MS = 40;
const PAD_POLL_MS = 4;
const MAX_PADS = 4;

export function padState(pad) {
  let buttons = 0;
  const n = Math.min(BUTTON_COUNT, pad.buttons?.length || 0);
  for (let i = 0; i < n; i++) {
    const b = pad.buttons[i];
    if (b && (b.pressed || b.value > 0.5)) buttons |= 1 << i;
  }
  const axes = [0, 1, 2, 3].map((i) => {
    const v = Number(pad.axes?.[i]) || 0;
    return Math.abs(v) < 0.02 ? 0 : Math.max(-1, Math.min(1, v));
  });
  const trig = (i) => Math.max(0, Math.min(1, Number(pad.buttons?.[i]?.value) || 0));
  return { buttons: buttons >>> 0, axes, lt: trig(6), rt: trig(7) };
}

const sameState = (a, b) =>
  a && b && a.buttons === b.buttons && a.lt === b.lt && a.rt === b.rt && a.axes.every((v, i) => v === b.axes[i]);

export function installGameInput({ stage, button, send, getHost, setHostCursor, skipPad, desktopPad, onPadButtons, onActiveChange, win = window, doc = document }) {
  let armed = false;
  let held = 0; // mouse buttons held under pointer lock (bit per button)
  const locked = () => doc.pointerLockElement === stage;

  function releaseHeld() {
    for (let b = 0; b < 5; b++) {
      if (held & (1 << b)) send({ type: 'pointer', action: 'button', button: b, down: false });
    }
    held = 0;
  }

  async function lock() {
    stage.focus?.({ preventScroll: true });
    try {
      if (!doc.fullscreenElement && doc.documentElement.requestFullscreen) {
        await doc.documentElement.requestFullscreen({ navigationUI: 'hide' });
      }
    } catch {
      // Full screen is optional; pointer lock works in a window too.
    }
    try {
      // Raw (unaccelerated) motion where supported, as games expect.
      await stage.requestPointerLock({ unadjustedMovement: true });
    } catch {
      try {
        await stage.requestPointerLock();
      } catch {
        // Denied (no user gesture, or just released): the next click retries.
      }
    }
    // In full screen, keep every key (Esc included) for the game.
    if (doc.fullscreenElement) win.navigator.keyboard?.lock?.().catch(() => {});
  }

  function setArmed(next) {
    armed = next;
    button?.setAttribute('aria-pressed', String(armed));
    // The local cursor is hidden under pointer lock: have the host draw its
    // cursor into the stream instead (menus, launchers, Big Picture).
    setHostCursor?.(armed);
    if (armed) {
      lock();
    } else {
      releaseHeld();
      if (locked()) doc.exitPointerLock?.();
      // Back to the viewer's normal full-screen key handling.
      if (doc.fullscreenElement) win.navigator.keyboard?.lock?.(['Escape']).catch(() => {});
    }
    onActiveChange?.(armed);
  }

  button?.addEventListener('click', () => setArmed(!armed));

  doc.addEventListener('pointerlockchange', () => {
    if (!locked()) {
      releaseHeld();
      // Esc in a window ends game mode; in full screen it may be a held-Esc exit too.
      if (armed && !doc.fullscreenElement) setArmed(false);
    }
  });
  doc.addEventListener('fullscreenchange', () => {
    if (armed && !doc.fullscreenElement) setArmed(false);
  });

  // While locked, take mouse events before the normal (absolute) handlers.
  const capture = { capture: true };
  const swallow = (event) => {
    if (!locked()) return false;
    event.stopImmediatePropagation();
    event.preventDefault();
    return true;
  };
  const supportsRaw = 'onpointerrawupdate' in win;
  const onMotion = (event) => {
    if (!locked()) return;
    event.stopImmediatePropagation();
    // pointerrawupdate arrives first; skip the matching pointermove then.
    if (supportsRaw && event.type !== 'pointerrawupdate') return;
    const dx = event.movementX || 0;
    const dy = event.movementY || 0;
    if (dx || dy) send({ type: 'pointer', action: 'rel', dx, dy });
  };
  if (supportsRaw) win.addEventListener('pointerrawupdate', onMotion, capture);
  win.addEventListener('pointermove', onMotion, capture);
  win.addEventListener('mousemove', (e) => { if (locked()) e.stopImmediatePropagation(); }, capture);
  for (const type of ['pointerdown', 'pointerup']) win.addEventListener(type, swallow, capture);
  win.addEventListener('mousedown', (event) => {
    if (!locked()) {
      // Game mode on but the lock was lost (Esc in full screen): click to resume.
      if (armed && stage.contains(event.target)) {
        event.stopImmediatePropagation();
        event.preventDefault();
        lock();
      }
      return;
    }
    swallow(event);
    if (event.button < 0 || event.button > 4 || held & (1 << event.button)) return;
    held |= 1 << event.button;
    send({ type: 'pointer', action: 'button', button: event.button, down: true });
  }, capture);
  win.addEventListener('mouseup', (event) => {
    if (!swallow(event)) return;
    if (!(held & (1 << event.button))) return;
    held &= ~(1 << event.button);
    send({ type: 'pointer', action: 'button', button: event.button, down: false });
  }, capture);
  win.addEventListener('wheel', (event) => {
    if (!swallow(event)) return;
    const scale = event.deltaMode === 1 ? 40 : event.deltaMode === 2 ? 800 : 1;
    send({ type: 'wheel', dx: event.deltaX * scale, dy: event.deltaY * scale, modifiers: 0 });
  }, { capture: true, passive: false });
  win.addEventListener('contextmenu', (e) => { if (locked()) e.preventDefault(); }, capture);
  win.addEventListener('blur', releaseHeld);

  // ---- Gamepads ----
  const slots = new Map(); // browser pad index -> host slot 0..3
  const last = new Map(); // slot -> { state, at }
  let pollTimer = 0; let guideUntil = 0;

  function slotFor(index) {
    if (slots.has(index)) return slots.get(index);
    const used = new Set(slots.values());
    for (let s = 0; s < MAX_PADS; s++) {
      if (!used.has(s)) {
        slots.set(index, s);
        return s;
      }
    }
    return -1;
  }

  function poll() {
    const pads = win.navigator.getGamepads?.() || [];
    const now = performance.now();
    if (onPadButtons) {
      // Select + Start on any pad (the exit chord), whatever the host supports.
      let select = false;
      let start = false;
      for (const pad of pads) {
        if (!pad?.connected || pad.mapping !== 'standard') continue;
        select = select || Boolean(pad.buttons?.[8]?.pressed);
        start = start || Boolean(pad.buttons?.[9]?.pressed);
      }
      onPadButtons(select, start, now);
    }
    if (desktopPad) { for (const p of pads) if (p?.connected && p.mapping === 'standard') desktopPad(p, now); return; } if (!getHost()?.gamepads) return;
    for (const pad of pads) {
      if (!pad || !pad.connected) continue;
      // The Steam Deck's own controls go raw through WebHID when that is on.
      if (skipPad?.(pad)) continue;
      const slot = slotFor(pad.index);
      if (slot < 0) continue;
      const state = padState(pad); if ((state.buttons & 0xc00) === 0xc00) state.buttons = (state.buttons & ~0xc00) | 0x10000; if (now < guideUntil) state.buttons |= 0x10000;
      const prev = last.get(slot);
      const same = prev && sameState(prev.state, state);
      const pressed = prev && prev.state.buttons === state.buttons ? prev.pressed : now;
      if (same && now - prev.at < (now - pressed < PAD_REPEAT_FOR_MS ? PAD_REPEAT_MS : PAD_HEARTBEAT_MS)) continue;
      if (send({ type: 'gamepad', index: slot, ...state }) !== false) last.set(slot, { state, at: now, pressed });
    }
  }

  function ensurePolling() {
    const any = [...(win.navigator.getGamepads?.() || [])].some((p) => p?.connected);
    if (any && !pollTimer) pollTimer = win.setInterval(poll, PAD_POLL_MS);
    if (!any && pollTimer) {
      win.clearInterval(pollTimer);
      pollTimer = 0;
    }
  }

  win.addEventListener('gamepadconnected', ensurePolling);
  // A launcher that feeds its own controllers says when a button changed, so no tap falls between two polls.
  win.addEventListener('tailremote-pad-changed', () => { if (pollTimer) poll(); });
  win.addEventListener('gamepaddisconnected', (event) => {
    // Let go of the keys and mouse buttons it held.
    desktopPad?.({ index: event.gamepad.index, connected: false, buttons: [], axes: [] }, performance.now());
    const slot = slots.get(event.gamepad.index);
    if (slot !== undefined) {
      slots.delete(event.gamepad.index);
      last.delete(slot);
      send({ type: 'gamepad-off', index: slot });
    }
    ensurePolling();
  });

  // A game's rumble, for the controller in that slot.
  win.addEventListener('tailremote-pad-rumble', ({ detail }) => {
    for (const pad of win.navigator.getGamepads?.() || []) {
      if (!pad?.connected || slots.get(pad.index) !== detail?.index) continue;
      const motor = pad.vibrationActuator;
      const level = (v) => Math.max(0, Math.min(1, Number(v) || 0));
      const strongMagnitude = level(detail.strong);
      const weakMagnitude = level(detail.weak);
      const done = strongMagnitude || weakMagnitude
        ? motor?.playEffect?.('dual-rumble', { startDelay: 0, duration: Math.max(1, Math.min(5000, Number(detail.ms) || 0)), strongMagnitude, weakMagnitude })
        : motor?.reset?.();
      done?.catch?.(() => {}); // not every controller has motors
    }
  });

  return {
    // Host status changed (new connection): show the button where it works,
    // and resend pad state to a host that has just connected.
    refresh() {
      const host = getHost();
      const finePointer = win.matchMedia?.('(any-pointer: fine)')?.matches ?? true;
      if (button) button.hidden = !(host?.relativePointer && finePointer);
      if (!host?.relativePointer && armed) setArmed(false);
      else if (armed) setHostCursor?.(true); // a new session starts without it
      last.clear();
      ensurePolling();
    },
    isActive: () => armed, pulseGuide() { guideUntil = performance.now() + 250; ensurePolling(); },
  };
}
