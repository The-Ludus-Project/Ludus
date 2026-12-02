// Acceptance-only pass-through downstream of the engine node and upstream of
// the destination. Publish complete captured quanta through a bounded ring.
class LudusAudioCapture extends AudioWorkletProcessor {
  constructor({ processorOptions: { samples, counters, ringFrames } }) {
    super();
    this.samples = samples;
    this.counters = counters;
    this.ringFrames = ringFrames;
    this.written = 0;
    this.lastEnd = 0;
  }

  process(inputs, outputs) {
    const input = inputs[0];
    const output = outputs[0];
    const frames = output[0].length;
    if (this.lastEnd && this.lastEnd !== currentFrame) Atomics.add(this.counters, 2, 1);
    this.lastEnd = currentFrame + frames;
    for (let frame = 0; frame < frames; ++frame) {
      const index = (this.written + frame) % this.ringFrames * 2;
      const left = input[0]?.[frame] ?? 0;
      const right = input[1]?.[frame] ?? 0;
      this.samples[index] = output[0][frame] = left;
      this.samples[index + 1] = output[1][frame] = right;
    }
    this.written += frames;
    Atomics.add(this.counters, 1, 1);
    Atomics.store(this.counters, 0, this.written);
    return true;
  }
}

registerProcessor('ludus-audio-capture', LudusAudioCapture);
