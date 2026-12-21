// Game streaming sends this device's microphone to the host, as Remote Play does.
export async function startMic(send, onError = () => {}) {
  try {
    const stream = await navigator.mediaDevices.getUserMedia({
      audio: { channelCount: 1, echoCancellation: true, noiseSuppression: true, autoGainControl: true },
    });
    const ctx = new AudioContext({ sampleRate: 24000 });
    await ctx.audioWorklet.addModule(new URL('./mic-worklet.js', import.meta.url));
    const node = new AudioWorkletNode(ctx, 'tr-mic', { numberOfOutputs: 0 });
    node.port.onmessage = ({ data }) => send({ type: 'mic', data });
    ctx.createMediaStreamSource(stream).connect(node);
    await ctx.resume();
    return true;
  } catch (e) {
    onError(e);
    return false;
  }
}
