// Exit button: ends the stream cleanly, then goes back to whatever opened the
// viewer. A launcher (for example the Steam Deck device picker) passes
//
//   ?return=<url-encoded http(s) URL>
//
// and Exit navigates there. Without it Exit closes the window; a tab the
// browser will not close shows "Stream ended" instead. Only http and https
// URLs without credentials are followed, so a crafted link cannot run script
// or open a file. The value survives a reload of the tab (sessionStorage).

export const RETURN_PARAM = 'return';
const STORE_KEY = 'tailremote.return';

export function safeReturnUrl(value, base) {
  if (typeof value !== 'string' || !value || value.length > 2000) return null;
  let u;
  try {
    u = new URL(value, base);
  } catch {
    return null;
  }
  if (u.protocol !== 'http:' && u.protocol !== 'https:') return null;
  if (u.username || u.password) return null;
  return u.href;
}

export function resolveReturn(search, base, storage) {
  const q = new URLSearchParams(String(search || '').replace(/^\?/, ''));
  const fromUrl = safeReturnUrl(q.get(RETURN_PARAM), base);
  if (fromUrl) {
    try { storage?.setItem(STORE_KEY, fromUrl); } catch {}
    return fromUrl;
  }
  try {
    return safeReturnUrl(storage?.getItem(STORE_KEY), base);
  } catch {
    return null;
  }
}

// Select + Start (View + Menu on a Steam Deck) held together for holdMs fires
// once; it fires again only after both were let go.
export function createExitChord({ holdMs = 1200, onFire }) {
  let since = 0;
  let fired = false;
  return {
    update(select, start, now) {
      if (!(select && start)) {
        since = 0;
        fired = false;
        return false;
      }
      if (!since) since = now;
      if (!fired && now - since >= holdMs) {
        fired = true;
        onFire?.();
        return true;
      }
      return false;
    },
  };
}

// Steam Deck raw report (64 bytes, header 01 00 09 40): buttons are in byte
// 9, View = bit 4, Menu = bit 6 (as the Linux hid-steam driver reads them).
export function deckSelectStart(bytes) {
  const b9 = bytes?.[9] ?? 0;
  return { select: Boolean(b9 & 0x10), start: Boolean(b9 & 0x40) };
}

// Standard-mapping gamepad: button 8 = Select/View/Back, 9 = Start/Menu.
export function padSelectStart(pad) {
  if (!pad || pad.mapping !== 'standard') return { select: false, start: false };
  return { select: Boolean(pad.buttons?.[8]?.pressed), start: Boolean(pad.buttons?.[9]?.pressed) };
}
