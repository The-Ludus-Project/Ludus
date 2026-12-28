// Private host bridge for the Emscripten 7.0.5 shared-memory runtime.
// Thanks to the Emscripten authors for wasm_worker.js and audio_worklet.js.
// The same emitted script boots the main page, decoder and AudioWorklet. Only
// the bootstrap uses the SDK's versioned worker protocol. Ludus owns the node
// and retirement, and copies directly from a preallocated planar output view.
const LudusBrowserAudio = (() => {
  const state = { pending: 0, ready: 1, suspended: 2, failed: 3, closing: 4, closed: 5, closeFailed: 6 };
  const active = 1;
  const retired = 2;
  const sessions = new Map();
  // Nonzero Wasm Worker ids. Emscripten 7.0.5 allocates its own in C only for
  // emscripten_create_wasm_worker(), which this module never calls.
  let nextWorkerId = 1;
  const processorName = 'ludus-audio';
  // This guard lives outside the Wasm heap. Late JS can observe retirement
  // without touching a freed stack, PCM allocation, renderer or decoder job.
  const makeGate = (words = 1) => new Int32Array(new SharedArrayBuffer(words * Int32Array.BYTES_PER_ELEMENT));
  const routeEnabled = 1;
  const enter = gate => Atomics.compareExchange(gate, 0, 0, active) === 0;
  const leave = gate => Atomics.and(gate, 0, ~active);
  const retire = gate => Atomics.or(gate, 0, retired);
  const isRetired = gate => Atomics.load(gate, 0) === retired;
  const fixture = () => Module['ludusAudioFixture'];
  const report = (session, event, value) => fixture()?.['report']?.(session.generation, event, value);
  const fail = (session, error) => {
    if (session.isClosing || session.error) return;
    session.error = String(error);
    retire(session.renderGate);
    report(session, 'failure', session.error);
  };
  const isSupported = () =>
    globalThis.isSecureContext && globalThis.crossOriginIsolated &&
    typeof SharedArrayBuffer === 'function' && typeof AudioContext === 'function' &&
    typeof AudioWorkletNode === 'function' && typeof Worker === 'function' &&
    Atomics.isLockFree(4) && Atomics.isLockFree(8);

  function resume(generation) {
    const session = sessions.get(generation);
    if (!session || session.isClosing || session.error || !navigator.userActivation?.isActive) return false;
    session.context.resume().catch(error => fail(session, error));
    return true;
  }

  function open(generation, rate) {
    let context;
    try {
      if (!navigator.userActivation?.isActive) return 0;
      const renderGate = makeGate(2);
      const workerGate = makeGate();
      context = new AudioContext({ latencyHint: 'interactive', sampleRate: rate });
      const session = {
        generation, context, renderGate, workerGate,
        node: null, worker: null, setup: null, isNodeReady: false, isWorkerReady: false,
        isClosing: false, isContextClosed: false, closeError: null, error: null,
      };
      sessions.set(generation, session);
      fixture()?.['onContext']?.(context, generation);
      report(session, 'context-acquired', context.sampleRate);
      if (!context.audioWorklet) {
        fail(session, 'AudioWorklet unavailable. Use a supported browser and HTTPS or localhost.');
      } else {
        resume(generation);
      }
      return context.sampleRate;
    } catch (error) {
      if (context && !sessions.has(generation)) context.close().catch(() => {});
      fixture()?.['report']?.(generation, 'failure', String(error));
      return -1;
    }
  }

  function workerOptions(stackLowestAddress, stackSize) {
    return { wwID: nextWorkerId++, wasm: wasmModule, wasmMemory, stackLowestAddress, stackSize };
  }

  async function acquireWorklet(session, url, options) {
    await session.context.audioWorklet.addModule(url);
    if (session.isClosing || session.error) return;
    const controls = fixture()?.['controls']?.(session.generation);
    const node = new AudioWorkletNode(session.context, processorName, {
      numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [2],
      processorOptions: { ...options, controls },
    });
    session.node = node;
    report(session, 'node-acquired');
    node.onprocessorerror = () => fail(session, 'AudioWorklet processorerror');
    const booted = new Promise(resolve => {
      session.cancelWorkletBoot = resolve;
      node.port.onmessage = () => resolve(true);
    });
    // The fixture can hold a real constructor acknowledgment until close begins.
    if (!(await booted)) return;
    await fixture()?.['afterWorkletBoot']?.(session.generation, error => fail(session, error));
    if (session.isClosing || session.error) {
      report(session, 'late-worklet-completion');
      return;
    }
    const tap = fixture()?.['tap']?.(session.context, session.generation);
    if (tap) {
      session.tap = tap;
      node.connect(tap);
      tap.connect(session.context.destination);
    } else {
      node.connect(session.context.destination);
    }
    session.isNodeReady = true;
    report(session, 'worklet-ready');
  }

  function start(generation, render, renderer, workletStack, workletBytes, workerStack, workerBytes,
                 maxFrames, workletThreadLocalBytes, commandProbe, refill) {
    const session = sessions.get(generation);
    if (!session || session.isClosing || session.error) return;
    try {
      const url = locateFile('browser-audio.js');
      if (fixture()?.['stackProbe']?.()) {
        // SDK wasm_worker_initialize.S rounds TLS to 16 and writes the stack
        // cookie at the bottom of the stack. Exclude TLS and that cookie.
        const end = workletStack + workletBytes;
        const firstUsable = workletStack + Math.ceil(workletThreadLocalBytes / 16) * 16 + 16;
        HEAPU8.fill(0xa5, firstUsable, end);
        session.measureStack = () => {
          let firstWrite = firstUsable;
          while (firstWrite < end && HEAPU8[firstWrite] === 0xa5) ++firstWrite;
          report(session, 'stack-observed', {
            reservation: workletBytes, threadLocalBytes: workletThreadLocalBytes,
            observedBytes: end - firstWrite, decoderReservation: workerBytes,
          });
        };
      }
      fixture()?.['onCommandProbe']?.(generation, new Int32Array(HEAPU8.buffer, commandProbe, 1));
      const worker = new Worker(url, { name: 'em-ww' });
      session.worker = worker;
      report(session, 'worker-acquired');
      worker.onmessage = event => {
        if (session.isClosing || session.error || event.data !== 'ludus-decoder-ready') return;
        session.isWorkerReady = true;
        report(session, 'worker-ready');
      };
      worker.onerror = () => fail(session, 'Audio decoder worker failed');
      worker.postMessage({
        boot: workerOptions(workerStack, workerBytes), gate: session.workerGate,
        controls: fixture()?.['controls']?.(generation), refill, renderer,
      });
      session.setup = acquireWorklet(session, url, {
        boot: workerOptions(workletStack, workletBytes), gate: session.renderGate,
        render, renderer, maxFrames,
      }).catch(error => fail(session, error)).finally(() => { session.setup = null; });
    } catch (error) {
      fail(session, error);
    }
  }

  function getState(generation) {
    const session = sessions.get(generation);
    if (!session) return state.closed;
    if (session.isClosing) {
      if (session.closeError) return state.closeFailed;
      const isQuiescent = isRetired(session.workerGate) && isRetired(session.renderGate);
      if (session.isContextClosed && !session.setup && isQuiescent) return state.closed;
      return state.closing;
    }
    if (session.context.state === 'closed') fail(session, 'AudioContext closed unexpectedly');
    if (session.error) return state.failed;
    if (!session.isNodeReady || !session.isWorkerReady) return state.pending;
    const isRunning = session.context.state === 'running';
    Atomics.store(session.renderGate, routeEnabled, Number(isRunning));
    return isRunning ? state.ready : state.suspended;
  }

  function decode(generation, decodeEntry, job) {
    const session = sessions.get(generation);
    if (!session || session.isClosing || session.error || !session.isWorkerReady) return false;
    try {
      session.worker.postMessage({ decodeEntry, job });
      return true;
    } catch (error) {
      fail(session, error);
      return false;
    }
  }

  // Thanks to Weimer and Necula, Finding and Preventing Run-Time Error
  // Handling Mistakes (OOPSLA 2004, §§1–2), for tracking cleanup obligations.
  // The same retirement path discharges partial acquisition and normal close.
  // https://people.eecs.berkeley.edu/~necula/Papers/rte_oopsla04.pdf
  function close(generation) {
    const session = sessions.get(generation);
    if (!session || session.isClosing) return;
    session.isClosing = true;
    retire(session.renderGate);
    retire(session.workerGate);
    report(session, 'closing');
    // Cancel unresolved bootstrap message delivery. Any acknowledged setup
    // continuation is drained before getState can return Closed.
    session.cancelWorkletBoot?.(false);
    if (session.node) {
      session.node.onprocessorerror = null;
      session.node.port.onmessage = null;
      session.node.port.close();
      session.node.disconnect();
      report(session, 'node-retired');
      session.node = null;
    }
    if (session.tap) {
      session.tap.disconnect();
      session.tap = null;
    }
    const closed = () => {
      session.isContextClosed = true;
      report(session, 'context-closed');
    };
    if (session.context.state === 'closed') {
      closed();
    } else {
      session.context.close().then(closed, error => {
        if (session.context.state === 'closed') closed();
        else {
          session.closeError = error;
          report(session, 'close-failure', 'AudioContext close failed. Reload the page to release the device.');
        }
      });
    }
  }

  function release(generation) {
    const session = sessions.get(generation);
    if (!session || getState(generation) !== state.closed) return;
    // Retirement above proved there is no Wasm activation on either stack.
    // Worker.terminate() alone does not provide this acknowledgment.
    if (session.worker) {
      session.worker.onmessage = null;
      session.worker.onerror = null;
      session.worker.terminate();
      report(session, 'worker-retired');
    }
    session.measureStack?.();
    fixture()?.['onContextReleased']?.(generation);
    report(session, 'storage-retired');
    sessions.delete(generation);
  }

  if (ENVIRONMENT_IS_AUDIO_WORKLET) {
    class LudusAudioProcessor extends AudioWorkletProcessor {
      constructor({ processorOptions: options }) {
        super();
        this.gate = options.gate;
        if (!enter(this.gate)) return;
        try {
          startWasmWorker(options.boot);
          this.render = getWasmTableEntry(options.render);
          this.renderer = options.renderer;
          this.maxFrames = options.maxFrames;
          this.controls = options.controls;
          this.port.postMessage(true);
        } finally {
          leave(this.gate);
        }
      }

      // Thanks to Spoonhower et al., Eventrons (PLDI 2006, pp. 283–294), for
      // isolating deadline-sensitive work from preparation and control.
      // https://research.ibm.com/publications/eventrons-a-safe-programming-construct-for-high-frequency-hard-real-time-applications
      process(_inputs, outputs) {
        if (!enter(this.gate)) return false;
        try {
          // A host may call an unconnected source. Readiness is owner-gated
          // even on those callbacks, so partial setup cannot advance transport.
          if (!Atomics.load(this.gate, routeEnabled)) return true;
          if (this.controls && Atomics.exchange(this.controls, 0, 0)) {
            // Acceptance-only fault after a live node has emitted engine PCM.
            throw new Error('injected audio processorerror');
          }
          const output = outputs[0];
          if (!output || output.length !== 2) return true;
          const frames = output[0].length;
          if (frames === 0 || frames > this.maxFrames || output[1].length !== frames) return true;
          const firstSample = this.render(this.renderer, frames) / Float32Array.BYTES_PER_ELEMENT;
          // Direct bounded copy. The host owns output arrays. No typed views
          // or per-quantum messages, allocations, waits, or logs are created here.
          for (let frame = 0; frame < frames; ++frame) {
            output[0][frame] = HEAPF32[firstSample + frame];
            output[1][frame] = HEAPF32[firstSample + frames + frame];
          }
          return true;
        } finally {
          leave(this.gate);
        }
      }
    }
    registerProcessor(processorName, LudusAudioProcessor);
  } else if (ENVIRONMENT_IS_WASM_WORKER) {
    globalThis.onmessage = event => {
      const { boot, gate, controls, refill, renderer } = event.data;
      if (!enter(gate)) return;
      try {
        startWasmWorker(boot);
        globalThis.onmessage = message => {
          if (!enter(gate)) return;
          try {
            if (controls && Atomics.load(controls, 1)) {
              Atomics.store(controls, 2, 1);
              Atomics.wait(controls, 1, 1, 5000);
            }
            if (Atomics.load(gate, 0) === active) {
              getWasmTableEntry(message.data.decodeEntry)(message.data.job);
            }
          } finally {
            leave(gate);
          }
        };
        const refillStreams = getWasmTableEntry(refill);
        function serviceStreams() {
          if (!enter(gate)) return;
          try {
            refillStreams(renderer);
          } finally {
            leave(gate);
          }
          setTimeout(serviceStreams, 4);
        }
        setTimeout(serviceStreams, 4);
        globalThis.postMessage('ludus-decoder-ready');
      } finally {
        leave(gate);
      }
    };
  }

  function beforePublication(generation) {
    fixture()?.['beforePublication']?.(generation);
  }

  return { isSupported, open, start, resume, getState, decode, close, release, beforePublication };
})();
