// Steam Deck controller passthrough (experimental), for hosts that advertise
// steamDeck in /api/status. On a Steam Deck, Chrome's WebHID reads the
// controller's raw 64-byte reports (back buttons, trackpads, gyro and all)
// and the host replays them on a virtual Steam Deck controller, so Steam on
// the host applies its own Steam Input layouts. The real controller is only
// read: no settings are sent to it.

const DECK = { vendorId: 0x28de, productId: 0x1205, usagePage: 0xffff };
const REPORT = 64;

export const isDeckPad = (pad) => /28de/i.test(pad?.id || '') || /steam/i.test(pad?.id || '');
export const isDeckReport = (bytes) =>
  bytes.length === REPORT && bytes[0] === 0x01 && bytes[1] === 0x00 && bytes[2] === 0x09;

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

export function installSteamDeck({ button, send, getHost, onButtons, win = window }) {
  const hid = win.navigator.hid;
  let device = null;
  let hello = null;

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
    onButtons?.(bytes);
    send({ type: 'steamdeck', data: bytes });
  }

  async function start(dev) {
    if (device === dev) return;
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
      send(hello);
      dev.addEventListener('inputreport', onReport);
    } catch {
      device = null;
    }
    sync();
  }

  function stop() {
    if (!device) return;
    device.removeEventListener('inputreport', onReport);
    device.close?.().catch?.(() => {});
    device = null;
    hello = null;
    send({ type: 'steamdeck-off' });
    sync();
  }

  function sync() {
    const host = getHost();
    if (!button) return;
    const deckHere = [...(win.navigator.getGamepads?.() || [])].some((p) => p && isDeckPad(p));
    button.hidden = !(hid && host?.steamDeck && (device || deckHere));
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
        if (hello) send(hello);
        return;
      }
      const granted = (await hid.getDevices?.()) || [];
      const dev = granted.find(hasVendorCollection);
      if (dev) await start(dev);
    },
    isActive: () => Boolean(device),
  };
}
