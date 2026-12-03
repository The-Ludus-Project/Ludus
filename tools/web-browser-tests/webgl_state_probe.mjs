// Browser-side benchmark instrumentation. Run CPU timing, state inspection and
// timer queries in separate windows so state comparison and GPU polling cannot
// contribute to the CPU encode distribution.
export function installWebGlStateProbe({selector, frameSelector, endMethod = 'flush'}) {
  const prototype = WebGL2RenderingContext.prototype;
  const getContext = HTMLCanvasElement.prototype.getContext;
  let context;
  let adapter;
  let capture;
  let batch;
  let state;
  let stopInspection = [];
  let rememberFramebuffer;

  HTMLCanvasElement.prototype.getContext = function (type, ...parameters) {
    const result = getContext.call(this, type, ...parameters);
    if (type === 'webgl2' && result && this.matches(selector)) {
      context = result;
      const debug = context.getExtension('WEBGL_debug_renderer_info');
      adapter = {
        renderer: context.getParameter(debug ? debug.UNMASKED_RENDERER_WEBGL : context.RENDERER),
        vendor: context.getParameter(debug ? debug.UNMASKED_VENDOR_WEBGL : context.VENDOR),
        version: context.getParameter(context.VERSION),
      };
    }
    return result;
  };

  function wrap(method, observe) {
    const original = prototype[method];
    const descriptor = Object.getOwnPropertyDescriptor(prototype, method);
    prototype[method] = function (...parameters) {
      if (this !== context || !capture) return original.apply(this, parameters);
      return observe.call(this, original, parameters);
    };
    return () => {
      if (descriptor) Object.defineProperty(prototype, method, descriptor);
      else delete prototype[method];
    };
  }

  function beginBatch() {
    batch = {start: performance.now(), onSurface: false};
    if (capture.mode === 'state') {
      batch.calls = {};
      batch.draws = [];
      batch.uploads = 0;
      batch.uploadsAfterDraw = 0;
    }
    if (capture.mode === 'gpu' && capture.timer && !capture.timer.pending) {
      const {extension, query} = capture.timer;
      context.beginQuery(extension.TIME_ELAPSED_EXT, query);
      batch.hasQuery = true;
    }
  }

  let drawFramebuffer;
  wrap('bindFramebuffer', (original, parameters) => {
    if (!batch) beginBatch();
    const [target, framebuffer] = parameters;
    if (target !== context.READ_FRAMEBUFFER) drawFramebuffer = framebuffer;
    rememberFramebuffer?.(target, framebuffer);
    return original.apply(context, parameters);
  });

  const drawMethods = ['drawArrays', 'drawArraysInstanced', 'drawElements', 'drawElementsInstanced'];
  for (const method of drawMethods) {
    wrap(method, (original, parameters) => {
      if (batch) {
        batch.onSurface ||= drawFramebuffer === null;
        if (capture.mode === 'state') batch.draws.push({method, parameters, onSurface: drawFramebuffer === null});
      }
      return original.apply(context, parameters);
    });
  }

  // Portable raster submits via flush. The packaged fullscreen consumer ends
  // its frame with the backend's getError check and presents implicitly.
  wrap(endMethod, (original, parameters) => {
    if (batch?.hasQuery) {
      const {extension} = capture.timer;
      context.endQuery(extension.TIME_ELAPSED_EXT);
      capture.timer.pending = true;
      capture.timer.shouldReport = batch.onSurface;
    }
    const result = original.apply(context, parameters);
    if (!batch) return result;
    if (batch.onSurface) {
      if (capture.mode === 'cpu') capture.encode.push(performance.now() - batch.start);
      if (capture.mode === 'state') capture.frames.push(batch);
    }
    batch = undefined;
    return result;
  });

  // Thanks to Khronos' EXT_disjoint_timer_query_webgl2 specification for the
  // asynchronous query and disjoint rules. Reject outstanding results on disjoint.
  // https://registry.khronos.org/webgl/extensions/EXT_disjoint_timer_query_webgl2/
  function pollTimer() {
    const timer = capture?.timer;
    if (!timer?.pending) return;
    const {extension, query} = timer;
    if (context.isContextLost()) {
      ++capture.gpu.unavailable;
    } else if (context.getParameter(extension.GPU_DISJOINT_EXT)) {
      ++capture.gpu.disjoint;
    } else if (!context.getQueryParameter(query, context.QUERY_RESULT_AVAILABLE)) {
      return;
    } else if (timer.shouldReport) {
      const nanoseconds = context.getQueryParameter(query, context.QUERY_RESULT);
      if (Number.isSafeInteger(nanoseconds) && nanoseconds > 0) capture.gpu.samples.push(nanoseconds / 1e6);
      else ++capture.gpu.unavailable;
    }
    timer.pending = false;
  }

  // Thanks to Andre Weissflog, "A Tour of sokol_gfx.h", "Pipeline Creation Parameters",
  // https://floooh.github.io/2017/07/29/sokol-gfx-tour.html#pipeline-creation-parameters.
  // Use the context-local model to observe unchanged values while forwarding every call.
  // Keys include implicit WebGL owners: VAO for vertex/index state, texture unit for textures, and
  // program for sampler uniforms. Only inspect categories used by this renderer.
  function inspectState() {
    const remember = (category, key, values) => {
      const previous = state.values.get(key);
      state.values.set(key, values);
      if (!batch) return;
      const calls = batch.calls[category] ??= {total: 0, redundant: 0};
      ++calls.total;
      if (previous?.length === values.length && previous.every((value, index) => value === values[index])) {
        ++calls.redundant;
      }
    };
    rememberFramebuffer = (target, framebuffer) => {
      const read = state.values.get('readFramebuffer');
      const draw = state.values.get('drawFramebuffer');
      if (target === context.FRAMEBUFFER) {
        // This call changes two bindings. Count one redundant call only if both match.
        state.values.set('framebufferPair', [read?.[0], draw?.[0]]);
        remember('framebuffer', 'framebufferPair', [framebuffer, framebuffer]);
        state.values.set('readFramebuffer', [framebuffer]);
        state.values.set('drawFramebuffer', [framebuffer]);
      } else {
        remember('framebuffer', target === context.READ_FRAMEBUFFER ? 'readFramebuffer' : 'drawFramebuffer',
          [framebuffer]);
      }
    };
    const ids = new WeakMap();
    let nextId = 0;
    const identity = object => {
      if (object === null) return 0;
      if (!ids.has(object)) ids.set(object, ++nextId);
      return ids.get(object);
    };
    const inspect = (method, record) => stopInspection.push(wrap(method, (original, parameters) => {
      record(parameters);
      return original.apply(context, parameters);
    }));
    const record = (method, category, keyCount = 0) =>
      inspect(method, parameters => remember(category, [method, ...parameters.slice(0, keyCount)].join('/'),
        parameters.slice(keyCount)));

    inspect('useProgram', ([program]) => {
      state.program = identity(program);
      remember('program', 'program', [program]);
    });
    inspect('bindVertexArray', ([array]) => {
      state.array = identity(array);
      remember('vertexArray', 'vertexArray', [array]);
    });
    inspect('bindBuffer', ([target, buffer]) => {
      if (target === context.ARRAY_BUFFER) state.arrayBuffer = buffer;
      const key = target === context.ELEMENT_ARRAY_BUFFER ? 'element/' + state.array : 'buffer/' + target;
      remember(target === context.UNIFORM_BUFFER ? 'uniformBuffer' : 'vertexInput', key, [buffer]);
    });
    inspect('vertexAttribPointer', ([index, ...parameters]) =>
      remember('vertexInput', `pointer/${state.array}/${index}`, [state.arrayBuffer, ...parameters]));
    inspect('vertexAttribDivisor', ([index, divisor]) =>
      remember('vertexInput', `divisor/${state.array}/${index}`, [divisor]));
    for (const [method, isEnabled] of [['enableVertexAttribArray', true], ['disableVertexAttribArray', false]]) {
      inspect(method, ([index]) => remember('vertexInput', `attribute/${state.array}/${index}`, [isEnabled]));
    }
    for (const [method, isEnabled] of [['enable', true], ['disable', false]]) {
      inspect(method, ([capability]) => remember('capabilities', 'capability/' + capability, [isEnabled]));
    }
    for (const method of ['bindBufferRange', 'bindBufferBase']) {
      inspect(method, ([target, index, buffer, ...range]) => {
        remember('uniformBinding', `indexed/${target}/${index}`, [buffer, ...range]);
        // Indexed binds also change the target's generic buffer binding.
        state.values.set('buffer/' + target, [buffer]);
      });
    }
    inspect('activeTexture', ([unit]) => {
      state.unit = unit;
      remember('texture', 'activeTexture', [unit]);
    });
    inspect('bindTexture', ([target, texture]) =>
      remember('texture', `texture/${state.unit}/${target}`, [texture]));
    record('bindSampler', 'sampler', 1);
    inspect('uniform1i', ([location, value]) => {
      if (location !== null) remember('samplerUniform', `uniform/${state.program}/${identity(location)}`, [value]);
    });
    for (const method of ['viewport', 'scissor']) record(method, 'viewportScissor');
    for (const method of ['depthFunc', 'depthMask', 'colorMask', 'blendEquation', 'blendFunc']) {
      record(method, 'fixedFunction');
    }
    for (const method of ['stencilFuncSeparate', 'stencilOpSeparate', 'stencilMaskSeparate']) {
      record(method, 'stencil', 1);
    }
    for (const method of ['bufferData', 'bufferSubData', 'texImage2D', 'texImage3D', 'texSubImage2D', 'texSubImage3D']) {
      inspect(method, () => {
        if (!batch) return;
        ++batch.uploads;
        if (batch.draws.length) ++batch.uploadsAfterDraw;
      });
    }
  }

  addEventListener('DOMContentLoaded', () => {
    new MutationObserver(records => {
      if (!capture || capture.mode !== 'cpu') return;
      for (const {target} of records) {
        if (!target.matches(frameSelector)) continue;
        const frame = Number(target.dataset.frames);
        if (frame > 0 && frame !== capture.lastFrame) {
          capture.lastFrame = frame;
          capture.presented.push(performance.now());
        }
      }
    }).observe(document.body, {attributes: true, attributeFilter: ['data-frames'], subtree: true});
  });

  globalThis.qaWebGl = {
    getAdapter: () => adapter,
    start(mode) {
      if (!context || context.isContextLost() || capture) throw Error('A live, idle WebGL 2 probe is required');
      capture = {mode, frames: [], encode: [], presented: []};
      drawFramebuffer = undefined;
      if (mode === 'state') {
        state = {values: new Map(), array: 0, program: 0, unit: context.TEXTURE0};
        inspectState();
      }
      if (mode === 'gpu') {
        capture.gpu = {samples: [], disjoint: 0, unavailable: 0, unfinished: 0};
        const extension = context.getExtension('EXT_disjoint_timer_query_webgl2');
        const bits = extension && context.getQuery(extension.TIME_ELAPSED_EXT, extension.QUERY_COUNTER_BITS_EXT);
        const query = bits && context.createQuery();
        capture.gpu.timer = query ? 'available' : 'unavailable';
        capture.gpu.validBits = query ? bits : 0;
        if (query) {
          context.getParameter(extension.GPU_DISJOINT_EXT);
          capture.timer = {extension, query};
        }
      }
    },
    isComplete(count) {
      pollTimer();
      if (capture.mode === 'cpu') return Math.min(capture.encode.length, capture.presented.length) >= count;
      if (capture.mode === 'state') return capture.frames.length >= count;
      return capture.gpu.timer === 'unavailable' || capture.gpu.samples.length >= count;
    },
    stop() {
      pollTimer();
      const {timer, ...result} = capture;
      if (timer) {
        if (batch?.hasQuery) context.endQuery(timer.extension.TIME_ELAPSED_EXT);
        if (timer.pending) ++result.gpu.unfinished;
        context.deleteQuery(timer.query);
      }
      for (const restore of stopInspection.reverse()) restore();
      stopInspection = [];
      capture = batch = state = rememberFramebuffer = undefined;
      return result;
    },
  };
}
