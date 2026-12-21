// Microphone samples as 20 ms frames of 16-bit mono.
class MicFrames extends AudioWorkletProcessor {
  constructor() {
    super();
    this.frame = new Int16Array(480);
    this.n = 0;
  }

  process(inputs) {
    const input = inputs[0]?.[0];
    if (!input) return true;
    for (let i = 0; i < input.length; i++) {
      this.frame[this.n++] = Math.max(-1, Math.min(1, input[i])) * 32767;
      if (this.n === this.frame.length) {
        this.port.postMessage(this.frame.slice().buffer);
        this.n = 0;
      }
    }
    return true;
  }
}
registerProcessor('tr-mic', MicFrames);
