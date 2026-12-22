// Launch parameters: a launcher (for example a Steam Deck device picker) opens
// the viewer with a query string to start it in game streaming mode.
//
//   ?mode=game        low-latency game streaming (also: game=1)
//   &steam=1          open Steam Big Picture on the host (first viewer only)
//   &res=deck         stream at 1280x800, the Steam Deck's screen
//   &res=WxH          stream no larger than W x H (for example res=1920x1080)
//   &res=native       this device's own screen size (the default in game mode)
//
// Game mode and res survive a reload of the page (sessionStorage); steam is
// asked for once per page load, and the host opens Big Picture only for the
// first viewer, so a reload never pulls a running game back to the menu.

const TRUE = new Set(['1', 'true', 'yes', 'on']);
const STORE_KEY = 'tailremote.launch';
const DECK = { width: 1280, height: 800 };

function parseRes(value) {
  if (!value) return null;
  const v = String(value).toLowerCase();
  if (v === 'deck') return { ...DECK };
  if (v === 'native') return null;
  const m = /^(\d{3,4})x(\d{3,4})$/.exec(v);
  if (!m) return null;
  const width = Number(m[1]);
  const height = Number(m[2]);
  if (width < 320 || width > 7680 || height < 240 || height > 4320) return null;
  return { width, height };
}

export function parseLaunchParams(search) {
  const q = new URLSearchParams(String(search || '').replace(/^\?/, ''));
  const mode = (q.get('mode') || '').toLowerCase();
  const steam = TRUE.has((q.get('steam') || '').toLowerCase()) || (q.get('steam') || '').toLowerCase() === 'bigpicture';
  const game = mode === 'game' || TRUE.has((q.get('game') || '').toLowerCase());
  return { game, steam, res: parseRes(q.get('res')) };
}

// The URL wins; otherwise what an earlier load of this tab stored (a reload has no parameters).
// The Deck opens every stream in one tab: a new link without game mode is a desktop stream.
export function resolveLaunch(search, storage) {
  const fromUrl = parseLaunchParams(search);
  if (fromUrl.game || fromUrl.steam || fromUrl.res) {
    try {
      if (fromUrl.game) storage?.setItem(STORE_KEY, JSON.stringify({ game: true, res: fromUrl.res }));
    } catch {}
    return fromUrl;
  }
  if (String(search || '').replace(/^\?/, '')) {
    try { storage?.removeItem(STORE_KEY); } catch {}
    return fromUrl;
  }
  try {
    const saved = JSON.parse(storage?.getItem(STORE_KEY) || 'null');
    if (saved?.game) return { game: true, steam: false, res: parseRes(saved.res ? `${saved.res.width}x${saved.res.height}` : null) };
  } catch {}
  return fromUrl;
}

// Largest stream size for the offer in game mode: res if given, else the
// device's own screen in physical pixels (1280x800 on a Steam Deck).
export function gameMaxSize(launch, screenWidth, screenHeight, dpr = 1) {
  if (launch?.res) return { maxWidth: launch.res.width, maxHeight: launch.res.height };
  const w = Math.floor(Math.round((screenWidth || 0) * (dpr || 1)) / 2) * 2;
  const h = Math.floor(Math.round((screenHeight || 0) * (dpr || 1)) / 2) * 2;
  if (!(w >= 320 && h >= 240)) return null;
  return { maxWidth: w, maxHeight: h };
}

export const launch =
  typeof location !== 'undefined'
    ? resolveLaunch(location.search, typeof sessionStorage !== 'undefined' ? sessionStorage : null)
    : parseLaunchParams('');

// A Steam Deck viewer: a launcher asked for Steam or the Deck's size, or this
// screen is the Deck's (1280x800). Chrome on a Deck reports no touch points, so
// the screen size alone counts.
export function isDeckViewer(launchParams, screenWidth, screenHeight) {
  if (launchParams?.steam) return true;
  if (launchParams?.res?.width === DECK.width && launchParams.res.height === DECK.height) return true;
  const w = Math.max(screenWidth || 0, screenHeight || 0);
  const h = Math.min(screenWidth || 0, screenHeight || 0);
  return w === DECK.width && h === DECK.height;
}

// The size of the virtual display made for a Deck viewer.
export function deckDisplaySize(launchParams) {
  return launchParams?.res ? { ...launchParams.res } : { ...DECK };
}
