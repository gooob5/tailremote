// Print the browser's WebRTC video receive codecs (used to pick an e2e browser).
import { chromium } from 'playwright';
const exe = process.env.CHROME || undefined;
const b = await chromium.launch({ executablePath: exe, args: ['--no-sandbox'] });
const p = await b.newPage();
const caps = await p.evaluate(() => RTCRtpReceiver.getCapabilities('video').codecs.map(c => c.mimeType + ' ' + (c.sdpFmtpLine || '')));
console.log(caps.filter(c => /H26/.test(c)).join('\n') || 'no H.264/H.265');
await b.close();
