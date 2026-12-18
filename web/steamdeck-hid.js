// Steam Deck controller passthrough (experimental), for hosts that advertise
// steamDeck in /api/status. On a Steam Deck, Chrome's WebHID reads the
// controller's raw 64-byte reports (back buttons, trackpads, gyro and all)
// and the host replays them on a virtual Steam Deck controller, so Steam on
// the host applies its own Steam Input layouts.
//
// The real controller is only read, with one exception. A Deck whose Steam is
// not running is in "lizard mode" (trackpads move the mouse, buttons type
// keys); it may send no state reports, or reports whose gyro and accelerometer
// fields stay zero. If, 1.5 s after starting, no report has arrived or none
// has carried motion data, the viewer sends what SDL's Steam Deck driver sends
// to turn lizard mode off (and feeds its watchdog once a second, as SDL does),
// and sends the commands that turn it back on when the passthrough stops.
// SDL sends nothing to enable the IMU: on a Deck it reports by default.
// Untested on a real Deck.

const DECK = { vendorId: 0x28de, productId: 0x1205, usagePage: 0xffff };
const REPORT = 64;

export const isDeckPad = (pad) => /28de/i.test(pad?.id || '') || /steam/i.test(pad?.id || '');
export const isDeckReport = (bytes) =>
  bytes.length === REPORT && bytes[0] === 0x01 && bytes[1] === 0x00 && bytes[2] === 0x09;

// Valve controller commands (SDL steam/controller_constants.h, hid-steam).
const CMD_CLEAR_MAPPINGS = 0x81; // no key or mouse emulation from buttons
const CMD_DEFAULT_MAPPINGS = 0x85; // lizard mode's key mappings back
const CMD_WRITE_REGISTERS = 0x87;
const CMD_DEFAULT_SETTINGS = 0x8e;
// SDL_hidapi_steamdeck.c DisableDeckLizardMode(): smooth absolute mouse 0x18 = 0,
// left and right trackpad mode (7, 8) = none (7), click pressure (0x34, 0x35) = 0xffff.
export const LIZARD_OFF = [
  [CMD_CLEAR_MAPPINGS],
  [CMD_WRITE_REGISTERS, 15, 0x18, 0, 0, 0x07, 0x07, 0, 0x08, 0x07, 0, 0x34, 0xff, 0xff, 0x35, 0xff, 0xff],
];
// Gyro and accelerometer on: setting 0x30 (hid-steam's gyro mode, SDL's IMU mode) = 0x18.
// SDL sends nothing for a Deck, whose sensors are on by default; a Deck still reading
// zeros after lizard mode is off gets this too. Harmless where it is already set.
export const IMU_ENABLE = [[CMD_WRITE_REGISTERS, 3, 0x30, 0x18, 0]];
// SDL's watchdog feed: without it the firmware turns lizard mode back on.
export const LIZARD_WATCHDOG = [[CMD_CLEAR_MAPPINGS], [CMD_WRITE_REGISTERS, 3, 0x08, 0x07, 0]];
export const WATCHDOG_MS = 1000;
// Gyro and accelerometer words in a state report (bytes 24..35).
export const hasMotion = (bytes) => bytes.subarray(24, 36).some((b) => b !== 0);
export const LIZARD_ON = [[CMD_DEFAULT_MAPPINGS], [CMD_DEFAULT_SETTINGS]];
export const SILENCE_MS = 1500;

const toHex = (bytes) => Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');

// A feature reply as 64 bytes (drop a leading report-ID byte if present).
export function featureBytes(view) {
  let b = new Uint8Array(view.buffer, view.byteOffset, view.byteLength);
  if (b.length === REPORT + 1 && b[0] === 0) b = b.subarray(1);
  return b.subarray(0, REPORT);
}

const hasVendorCollection = (device) =>
  device.vendorId === DECK.vendorId && device.productId === DECK.productId &&
  (device.collections || []).some((c) => c.usagePage === DECK.usagePage);

// Passthrough only makes sense when Steam on the host will read the virtual
// controller. Without a running Steam the Deck stays an ordinary pointer
// device: Chrome gets its trackpads as mouse and scroll wheel, and the host
// gets the usual Xbox-style gamepad. Hosts that do not report it are assumed ready.
const hostCanTake = (host) => Boolean(host?.steamDeck) && host.steamRunning !== false;

export function installSteamDeck({ button, send, getHost, onButtons, alwaysShow = false, refreshHost, win = window }) {
  const hid = win.navigator.hid;
  let device = null;
  let hello = null;
  let granted = false; // WebHID already lets this page open a Deck
  let reports = 0;
  let lizardOff = false;
  let silenceTimer = null;
  let watchdog = null;
  let helloTimer = null;
  let motionSeen = false;
  const setTimer = (fn, ms) => (win.setTimeout ? win.setTimeout(fn, ms) : setTimeout(fn, ms));
  const clearTimer = (id) => (win.clearTimeout ? win.clearTimeout(id) : clearTimeout(id));

  async function sendCommands(dev, commands) {
    for (const cmd of commands) {
      const out = new Uint8Array(REPORT);
      out.set(cmd);
      try {
        await dev.sendFeatureReport(0, out);
      } catch {
        return false;
      }
    }
    return true;
  }

  async function query(cmd) {
    const out = new Uint8Array(REPORT);
    out.set(cmd);
    for (let attempt = 0; attempt < 3; attempt++) {
      await device.sendFeatureReport(0, out);
      const reply = featureBytes(await device.receiveFeatureReport(0));
      // Steam on the Deck shares the controller: retry if its reply came back instead.
      if (reply[0] === cmd[0]) return reply;
    }
    return new Uint8Array(0);
  }

  function onReport(event) {
    const bytes = new Uint8Array(event.data.buffer, event.data.byteOffset, event.data.byteLength);
    if (!isDeckReport(bytes)) return;
    reports++;
    if (hasMotion(bytes)) motionSeen = true;
    onButtons?.(bytes);
    send({ type: 'steamdeck', data: bytes });
  }

  let starting = null;
  // One start at a time; a second caller waits for the first.
  function start(dev) {
    if (device === dev) return Promise.resolve();
    if (!starting) starting = doStart(dev).finally(() => { starting = null; });
    return starting;
  }

  async function doStart(dev) {
    try {
      if (!dev.opened) await dev.open();
      device = dev;
      let attrs = new Uint8Array(0);
      let serial = new Uint8Array(0);
      try {
        attrs = await query([0x83]);
        serial = await query([0xae, 0x15, 0x01]);
      } catch {
        // The host falls back to generic values.
      }
      hello = { type: 'steamdeck-hello', attrs: toHex(attrs), serial: toHex(serial) };
      announce();
      reports = 0;
      motionSeen = false;
      dev.addEventListener('inputreport', onReport);
      // Silent controller, or one with no gyro and accel data: lizard mode is on.
      silenceTimer = setTimer(async () => {
        silenceTimer = null;
        if (device !== dev || (reports > 0 && motionSeen)) return;
        lizardOff = await sendCommands(dev, LIZARD_OFF);
        if (lizardOff) await sendCommands(dev, IMU_ENABLE);
        if (lizardOff && device === dev && !watchdog && win.setInterval) {
          watchdog = win.setInterval(() => sendCommands(dev, LIZARD_WATCHDOG), WATCHDOG_MS);
        }
        sync();
      }, SILENCE_MS);
    } catch {
      device = null;
    }
    sync();
  }

  // The host only creates the virtual controller on this message, and the data
  // channel may not be open yet (or may be a previous session's): keep trying
  // until the send goes out. refresh() sends it again for a new session.
  function announce() {
    if (helloTimer !== null) clearTimer(helloTimer);
    helloTimer = null;
    if (!device || !hello) return;
    if (send(hello) === false) helloTimer = setTimer(announce, 500);
  }

  function stop() {
    if (!device) return;
    const dev = device;
    if (helloTimer !== null) clearTimer(helloTimer);
    helloTimer = null;
    if (watchdog !== null) win.clearInterval(watchdog);
    watchdog = null;
    if (silenceTimer !== null) clearTimer(silenceTimer);
    silenceTimer = null;
    dev.removeEventListener('inputreport', onReport);
    const restore = lizardOff;
    lizardOff = false;
    (async () => {
      if (restore) await sendCommands(dev, LIZARD_ON); // give the Deck its mouse and keys back
      dev.close?.().catch?.(() => {});
    })();
    device = null;
    hello = null;
    send({ type: 'steamdeck-off' });
    sync();
  }

  function sync() {
    const host = getHost();
    if (!button) return;
    const deckHere = [...(win.navigator.getGamepads?.() || [])].some((p) => p && isDeckPad(p));
    button.hidden = !(hid && host?.steamDeck && (device || granted || deckHere || alwaysShow));
    button.setAttribute('aria-pressed', String(Boolean(device)));
  }

  if (hid) {
    // Clicking asks Chrome for the controller (a one-time chooser); clicking again stops.
    button?.addEventListener('click', async () => {
      if (device) {
        stop();
        return;
      }
      try {
        const [dev] = await hid.requestDevice({ filters: [DECK] });
        if (dev) await start(dev);
      } catch {
        // Chooser closed.
      }
    });
    hid.addEventListener?.('disconnect', (event) => {
      if (event.device === device) stop();
    });
    win.addEventListener('gamepadconnected', sync);
    win.addEventListener('gamepaddisconnected', sync);
    hid.addEventListener?.('connect', () => ensure());
    // A controller connected before this page loaded raises no event, and
    // Chrome hides gamepads until a button is pressed: look at what WebHID
    // already lets this page open, now and until a Deck turns up.
    ensure();
    // Chrome forgets a WebHID grant for a device without a serial number when
    // it restarts, and requestDevice() always shows its chooser and needs a
    // click or tap. In a launcher session ask on the first one, instead of
    // leaving the Deck button to be found.
    if (alwaysShow && win.document?.addEventListener) {
      const ask = () => {
        if (device || granted || !getHost()?.steamDeck) return;
        win.document.removeEventListener('pointerdown', ask, true);
        button?.click?.();
      };
      win.document.addEventListener('pointerdown', ask, true);
    }
    if (win.setInterval) {
      win.setInterval(async () => {
        if (device) return;
        // Big Picture was just launched by the host: wait for Steam to be up.
        const host = getHost();
        if (granted && host?.steamDeck && host.steamRunning === false) await refreshHost?.();
        ensure();
      }, 3000);
    }
  }

  // Granted device present -> show the button, and start when the host can take it.
  async function ensure() {
    if (!hid) return;
    try {
      const list = (await hid.getDevices?.()) || [];
      const dev = list.find(hasVendorCollection);
      granted = Boolean(dev);
      sync();
      if (dev && !device && hostCanTake(getHost())) await start(dev);
    } catch {
      // WebHID refused: the button still asks.
    }
  }

  return {
    // New host status (connection): reopen a controller granted before and
    // re-announce it to a host session that has just started.
    async refresh() {
      sync();
      if (!hid || !getHost()?.steamDeck) {
        if (device) stop();
        return;
      }
      if (device) {
        announce();
        return;
      }
      await ensure();
    },
    isActive: () => Boolean(device),
    lizardOff: () => lizardOff,
    reportCount: () => reports,
  };
}
