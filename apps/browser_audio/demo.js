const byId = id => document.getElementById(id);
const ready = 1;
const stopping = 4;
const failed = 5;
const [ok, pending] = [0, 1];
const causes = ['Waiting for start', 'Out of range', 'Muted by user', 'Below threshold', 'Group quota',
  'Global budget', 'Waiting for fade slot', 'Stopping', 'Stream starved'];
const options = new URLSearchParams(location.search);
const isTesting = options.has('verify');
const states = ['Starting', 'Ready', 'Suspended', 'Closed', 'Closing', 'Failed'];
const events = [];
const contexts = new Map();
const testControls = isTesting && crossOriginIsolated
  ? new Int32Array(new SharedArrayBuffer(Int32Array.BYTES_PER_ELEMENT * 3)) : undefined;
const sourceGenerations = [0, 0];
let nextSource = 0;
let pendingFetch;
let reportGeneration = 0;
let engine;

function showAction(message) {
  byId('action').textContent = message;
}

function statusName(status) {
  return engine.UTF8ToString(engine._DescribeStatus(status));
}

// Copy directly into one bounded Wasm staging buffer, including when the
// response is compressed or has no declared length. The consumer borrows it
// synchronously and the decoder takes its own copy before returning Pending.
async function readResource(path, limit, controller, consume) {
  const url = path.split('/').map(encodeURIComponent).join('/');
  const response = await fetch(url, { signal: controller.signal, mode: 'same-origin', redirect: 'error' });
  if (!response.ok || !response.body) {
    controller.abort();
    throw new Error(`Fetch returned HTTP ${response.status} for ${path}. Deploy the complete audio package.`);
  }
  const reader = response.body.getReader();
  const length = Number(response.headers.get('content-length'));
  const tooLarge = () => new Error(`${path} exceeds ${limit} bytes. Use a smaller export.`);
  let pointer = 0;
  let capacity = 0;
  let size = 0;
  try {
    if (length > limit) throw tooLarge();
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      if (value.length > limit - size) throw tooLarge();
      if (size + value.length > capacity) {
        capacity = Math.min(limit, Math.max(length || 0, size + value.length, capacity * 2));
        const next = engine._realloc(pointer, capacity);
        if (!next) throw new Error(`Cannot allocate ${capacity} bytes for ${path}. Close audio and retry.`);
        pointer = next;
      }
      engine.HEAPU8.set(value, pointer + size);
      size += value.length;
    }
    if (!size) throw new Error(`${path} is empty. Redeploy the audio package.`);
    return consume(pointer, size);
  } finally {
    if (pointer) engine._free(pointer);
    await reader.cancel().catch(() => {});
    reader.releaseLock();
  }
}

const acquisitions = [];
async function prepare(index, isStream = false) {
  if (pendingFetch) throw new Error('A clip is already being prepared. Wait for it to finish.');
  const generation = engine._GetAudioGeneration();
  const sourceGeneration = ++nextSource;
  const controller = new AbortController();
  pendingFetch = controller;
  const started = performance.now();
  let downloadBytes = 0;
  let encodedBytes = 0;
  let peakBreak = 0;
  function sampleMemory() {
    if (!isTesting) return;
    const address = engine._emscripten_get_sbrk_ptr();
    peakBreak = Math.max(peakBreak, Atomics.load(new Uint32Array(engine.HEAPU8.buffer, address, 1), 0));
  }
  function verifyCurrent() {
    if (pendingFetch !== controller || generation !== engine._GetAudioGeneration()) {
      throw new Error('Clip preparation was cancelled.');
    }
  }
  function readDocument(path, resolve) {
    return readResource(path, engine._GetDocumentLimit(), controller, (pointer, size) => {
      verifyCurrent();
      downloadBytes += size;
      const result = resolve(pointer, size);
      sampleMemory();
      if (!result) throw new Error(`Invalid ${path}. Check v1 IDs, routing and source references, then retry.`);
      return engine.UTF8ToString(result);
    });
  }
  try {
    const definition = await readDocument('catalog.json', (pointer, size) => engine._ReadCatalog(pointer, size, index));
    const source = await readDocument(definition, engine._ReadDefinition);
    await readResource(source, engine._GetEncodedLimit(), controller, (pointer, size) => {
      verifyCurrent();
      encodedBytes = size;
      const status = isStream ? engine._BeginStream(pointer, size) : engine._BeginClip(pointer, size);
      sampleMemory();
      if (status !== pending) throw new Error(`${statusName(status)} for ${source}. Check audio readiness and retry.`);
    });
    for (;;) {
      await new Promise(resolve => setTimeout(resolve, 8));
      verifyCurrent();
      const status = isStream ? engine._PollStream() : engine._PollClip(index);
      sampleMemory();
      if (status === pending) continue;
      if (status !== ok) throw new Error(`${statusName(status)} for ${source}. Check its encoding and loop bounds.`);
      if (!isStream) sourceGenerations[index] = sourceGeneration;
      if (isTesting) acquisitions.push({generation, sourceGeneration, definition, source, isStream,
        downloadBytes: downloadBytes + encodedBytes, encodedBytes, readyMs: performance.now() - started,
        residentBytes: engine._GetResidentBytes(), ringBytes: engine._GetRingBytes(),
        sampledPeakBreakBytes: peakBreak, wasmBytes: engine.HEAPU8.byteLength});
      return sourceGeneration;
    }
  } catch (error) {
    verifyCurrent();
    if (error instanceof TypeError) throw new Error('Audio download failed. Check the connection and package location, then retry.');
    throw error;
  } finally {
    if (pendingFetch === controller) {
      engine._ClearCandidate();
      pendingFetch = undefined;
    }
  }
}

function start(event) {
  if (!event.isTrusted) return;
  if (engine._GetCloseStatus() === ok) {
    sourceGenerations.fill(0);
    byId('mute').checked = false;
    byId('duck').checked = false;
  }
  const status = engine._OpenAudio(Number(byId('rate').value));
  showAction(status === pending ? '' : statusName(status));
}

function close() {
  pendingFetch?.abort();
  engine._ClearCandidate();
  pendingFetch = undefined;
  engine._CloseAudio();
}

function report(generation, event, value) {
  reportGeneration = generation;
  if (isTesting) events.push({ generation, event, value });
  if ((event === 'failure' || event === 'close-failure') && generation === engine._GetAudioGeneration()) {
    showAction(value);
  }
}

let faultAfterBoot = false;
let releaseLateBoot;
let isStackProbeEnabled = false;
const fixture = {
  report,
  onContext(context, generation) { contexts.set(generation, { context }); },
  onContextReleased(generation) {
    const entry = contexts.get(generation);
    if (isTesting && entry) {
      entry.context = null;
      delete entry.commandProbe;
    } else {
      contexts.delete(generation);
    }
  },
  suspend() { return contexts.get(reportGeneration)?.context?.suspend(); },
};

if (isTesting) {
  fixture.controls = () => testControls;
  fixture.onCommandProbe = (generation, probe) => { contexts.get(generation).commandProbe = probe; };
  fixture.beforePublication = generation => {
    const probe = contexts.get(generation).commandProbe;
    Atomics.and(probe, 0, ~2);
    const deadline = performance.now() + 180;
    while (performance.now() < deadline) {
      // Hold this owner's release while the real Worklet keeps rendering.
    }
  };
  fixture.stackProbe = () => isStackProbeEnabled;
  fixture.afterWorkletBoot = async (generation, fail) => {
    if (faultAfterBoot) {
      faultAfterBoot = false;
      const release = new Promise(resolve => { releaseLateBoot = resolve; });
      fail('Injected failure after Worklet acquisition');
      await release;
    }
    const entry = contexts.get(generation);
    if (entry?.context?.state !== 'closed') await entry.context.audioWorklet.addModule('capture.js');
  };
  fixture.tap = (context, generation) => {
    const ringFrames = 65536;
    const samples = new Float32Array(new SharedArrayBuffer(ringFrames * 2 * Float32Array.BYTES_PER_ELEMENT));
    const counters = new Uint32Array(new SharedArrayBuffer(3 * Uint32Array.BYTES_PER_ELEMENT));
    Object.assign(contexts.get(generation), { samples, counters, ringFrames });
    return new AudioWorkletNode(context, 'ludus-audio-capture', {
      numberOfInputs: 1, numberOfOutputs: 1, outputChannelCount: [2],
      processorOptions: { samples, counters, ringFrames },
    });
  };
}

function update() {
  engine._ServiceAudio();
  const current = engine._GetAudioState();
  const generation = engine._GetAudioGeneration();
  const rate = engine._GetAudioRate();
  byId('status').textContent = generation ? `${states[current]} · ${rate} Hz · Session ${generation}` : 'Audio engine loaded';
  byId('playback').disabled = current !== ready;
  byId('gym').disabled = current !== ready;
  byId('suspend').disabled = current !== ready;
  byId('close').disabled = !generation || engine._GetCloseStatus() === ok || current === stopping;
  byId('start').disabled = current === failed || current === stopping;
  byId('rate').disabled = Boolean(generation) && engine._GetCloseStatus() !== ok;
  const filter = Number(byId('filter').value);
  const voiceCauses = [engine._GetVoiceSilence(0), engine._GetVoiceSilence(1)];
  byId('silence').textContent = voiceCauses.flatMap((flags, index) =>
    filter && !(flags & filter) ? [] : [`Voice ${index + 1} ${causes.filter((_, bit) => flags & (1 << bit)).join(', ') || '—'}`]
  ).join(' · ');
  requestAnimationFrame(update);
}

async function play(index) {
  try {
    if (!sourceGenerations[index]) await prepare(index);
    const status = engine._PlayClip(index, Number(byId('pan').value), byId('loop').checked,
      Number(byId('speed').value));
    showAction(statusName(status));
  } catch (error) {
    showAction(error.message);
  }
}

if (!globalThis.crossOriginIsolated || !globalThis.isSecureContext || typeof AudioWorkletNode !== 'function' ||
    typeof Worker !== 'function' || typeof SharedArrayBuffer !== 'function') {
  byId('status').textContent = 'Browser audio needs AudioWorklet and HTTPS or localhost with COOP same-origin and COEP require-corp.';
} else {
  engine = globalThis.Module = {
    ludusAudioFixture: fixture,
    onRuntimeInitialized() {
      byId('start').onclick = start;
      byId('close').onclick = close;
      byId('suspend').onclick = () => fixture.suspend();
      byId('music').onclick = () => play(0);
      byId('effect').onclick = () => play(1);
      byId('stream').onclick = async () => {
        try {
          await prepare(0, true);
          showAction(statusName(engine._PlayPreparedStream()));
        } catch (error) {
          showAction(error.message);
        }
      };
      byId('stop').onclick = () => engine._StopPlayback();
      byId('mute').onchange = event => showAction(statusName(engine._MuteMusic(event.target.checked)));
      byId('duck').onchange = event => showAction(statusName(engine._DuckMusic(event.target.checked)));
      byId('group').onclick = async () => {
        try {
          if (!sourceGenerations[0]) await prepare(0);
          showAction(statusName(engine._StartGym(byId('split').checked)));
        } catch (error) {
          showAction(error.message);
        }
      };
      byId('reentry').onclick = () => engine._AllowGymReentry();
      causes.forEach((name, bit) => byId('filter').add(new Option(name, 1 << bit)));
      if (isTesting) {
        globalThis.audioEvidence = {
          engine, events, prepare, sourceGenerations, acquisitions,
          suspend: fixture.suspend,
          failAfterBoot: () => { faultAfterBoot = true; },
          releaseLateBoot: () => releaseLateBoot?.(),
          enableStackProbe: () => { isStackProbeEnabled = true; },
          triggerProcessorError: () => Atomics.store(testControls, 0, 1),
          holdWorker: () => { Atomics.store(testControls, 2, 0); Atomics.store(testControls, 1, 1); },
          isWorkerHeld: () => Atomics.load(testControls, 2) === 1,
          releaseWorker() { Atomics.store(testControls, 1, 0); Atomics.notify(testControls, 1); },
          setConsumerHold(shouldHold) {
            const probe = contexts.get(reportGeneration).commandProbe;
            if (shouldHold) Atomics.or(probe, 0, 1);
            else Atomics.and(probe, 0, ~1);
          },
          holdNextPublication() { Atomics.or(contexts.get(reportGeneration).commandProbe, 0, 2); },
          publishGains: (count, value, isMusic = true) => statusName(engine._SetProbeGains(count, isMusic ? 0 : 1, value)),
          appliedCommands: () => engine._GetAppliedCommands(),
          commandRoom: () => engine._GetCommandRoom(),
          commandCapacity: () => engine._GetCommandCapacity(),
          prepareStream: () => prepare(0, true),
          playStream: () => statusName(engine._PlayPreparedStream()),
          starvations: () => engine._GetStreamStarvations(),
          loadMaximumVoices: () => statusName(engine._OpenStackLoad()),
          mixedVoices: () => engine._GetMixedVoiceCount(),
          capture(generation, frames) {
            const { samples, counters, ringFrames } = contexts.get(generation);
            const end = Atomics.load(counters, 0);
            const begin = Math.max(0, end - Math.min(frames, ringFrames / 2));
            const left = [];
            const right = [];
            for (let frame = begin; frame < end; ++frame) {
              const index = frame % ringFrames * 2;
              left.push(samples[index]);
              right.push(samples[index + 1]);
            }
            return { begin, end, left, right, quanta: Atomics.load(counters, 1), gaps: Atomics.load(counters, 2) };
          },
          state() { return engine._GetAudioState(); },
          getFrame() { return engine._GetAudioFrame(); },
          generation() { return engine._GetAudioGeneration(); },
          getRate() { return engine._GetAudioRate(); },
          status() { return statusName(engine._GetAudioStatus()); },
          closeStatus() { return statusName(engine._GetCloseStatus()); },
          play: (index, pan = -1, rate = 1) => statusName(engine._PlayClip(index, pan, true, rate)),
        };
      }
      update();
    },
  };
  const script = document.createElement('script');
  script.src = 'browser-audio.js';
  script.onerror = () => { byId('status').textContent = 'Could not load browser-audio.js. Deploy all files in the package.'; };
  document.head.append(script);
}
