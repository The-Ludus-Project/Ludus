// Offline rejection experiment on the packaged exports. Only the reconstruction is a standalone WebGPU
// kernel. The input is the real 128 x 64 view march. No history is used to draw the 256 x 128 reference.
export async function compareHistory() {
  const width = 256;
  const height = 128;
  const count = width * height;
  const adapter = await navigator.gpu.requestAdapter();
  if (!adapter || adapter.info.isFallbackAdapter) throw Error('History probe needs a physical WebGPU adapter');
  if (adapter.info.vendor !== globalThis.cloudAdapter.vendor || adapter.info.architecture !== globalThis.cloudAdapter.architecture)
    throw Error('History and march adapters differ');
  const device = await adapter.requestDevice({requiredFeatures: ['timestamp-query']});
  const frame = name => globalThis.cloudFrames.find(entry => entry.name === name + '.rgba').pixels;
  function transmission(size, pose) {
    const clear = frame(size + '-clear');
    const cloud = frame(size + '-' + pose);
    return Float32Array.from({length: clear.length / 4}, (_, index) => {
      const green = 4 * index + 1;
      return clear[green] ? cloud[green] / clear[green] : -1;
    });
  }
  const poses = ['gated', 'reveal'];
  const reference = poses.map(pose => transmission('grazing', pose));
  const reduced = poses.map(pose => transmission('half', pose));
  for (const [pose, rays] of reduced.entries()) {
    for (let i = 0; i < rays.length; ++i) {
      const index = 2 * (i % (width / 2)) + 2 * width * Math.floor(i / (width / 2));
      if (rays[i] !== reference[pose][index]) throw Error('Reduced ray differs from reference at ' + index);
    }
  }

  // One ray at the even pixel of each 2 x 2 tile. A one-pixel opaque strip terminates short rays
  // before the layer. Neither variant can borrow a long ray from another tile or march an extra ray.
  const module = device.createShaderModule({code: `
    @group(0) @binding(0) var<storage, read> low: array<f32>;
    @group(0) @binding(1) var<storage, read> previous: array<vec4f>;
    @group(0) @binding(2) var<storage, read_write> result: array<vec4f>;
    @group(0) @binding(3) var<uniform> settings: vec4u;
    @compute @workgroup_size(8, 8)
    fn Reconstruct(@builtin(global_invocation_id) pixel: vec3u) {
      let index = pixel.y * 256u + pixel.x;
      let source = select(pixel.xy, vec2u(255, 127) - pixel.xy, settings.z != 0u);
      let tile = source / 2u;
      let current = low[tile.y * 128u + tile.x];
      let short = pixel.x == settings.x;
      let absent = !short && (tile.x * 2u == settings.x || current < 0.0);
      var value = select(current, 1.0, short || absent);
      let depth = select(0.0, 1.0, short);
      var accepted = 0.0;
      if (settings.y != 0u && !absent) {
        let old = previous[index];
        if (old.y == depth && old.w == 0.0 && abs(old.x - value) <= 0.0625) {
          value = mix(value, old.x, 0.5);
          accepted = 1.0;
        }
      }
      result[index] = vec4f(value, depth, accepted, select(0.0, 1.0, absent));
    }`});
  const pipeline = await device.createComputePipelineAsync({layout: 'auto', compute: {module, entryPoint: 'Reconstruct'}});
  const buffer = (size, usage) => device.createBuffer({size, usage});
  const usage = GPUBufferUsage;
  const low = buffer(reduced[0].byteLength, usage.STORAGE | usage.COPY_DST);
  const settings = buffer(16, usage.UNIFORM | usage.COPY_DST);
  const pair = [0, 1].map(() => buffer(count * 16, usage.STORAGE | usage.COPY_SRC));
  const bindings = pair.map((output, i) => device.createBindGroup({
    layout: pipeline.getBindGroupLayout(0),
    entries: [low, pair[1 - i], output, settings].map((buffer, binding) => ({binding, resource: {buffer}})),
  }));
  const queries = device.createQuerySet({type: 'timestamp', count: 2});
  const times = buffer(16, usage.QUERY_RESOLVE | usage.COPY_SRC);
  const read = buffer(count * 16 + 16, usage.COPY_DST | usage.MAP_READ);
  const results = [];
  const outside = width;
  const routes = {
    // Hold after the fast displacement and its reversal. A hard 180 degree roll invalidates history.
    wind: [[0], [1], [1], [0], [0], [0, outside, true], [0, outside, true]],
    depth: [128, 129, 130, 131, 130, 129, 128].map(x => [0, x]),
  };
  for (const [route, steps] of Object.entries(routes)) {
    for (const history of [false, true]) {
      for (let repeat = 0; repeat <= 20; ++repeat) {
        for (const [step, [pose, edge = outside, roll = false]] of steps.entries()) {
          const cut = step === 0 || roll !== Boolean(steps[step - 1][2]);
          device.queue.writeBuffer(low, 0, reduced[pose]);
          device.queue.writeBuffer(settings, 0, new Uint32Array([edge, history && !cut, roll, 0]));
          const encoder = device.createCommandEncoder();
          const pass = encoder.beginComputePass({timestampWrites: {
            querySet: queries, beginningOfPassWriteIndex: 0, endOfPassWriteIndex: 1,
          }});
          pass.setPipeline(pipeline);
          pass.setBindGroup(0, bindings[step % 2]);
          pass.dispatchWorkgroups(width / 8, height / 8);
          pass.end();
          encoder.resolveQuerySet(queries, 0, 2, times, 0);
          encoder.copyBufferToBuffer(times, 0, read, 0, 16);
          if (repeat === 1) encoder.copyBufferToBuffer(pair[step % 2], 0, read, 16, count * 16);
          device.queue.submit([encoder.finish()]);
          await read.mapAsync(GPUMapMode.READ);
          const data = read.getMappedRange();
          const ticks = new BigUint64Array(data, 0, 2);
          if (repeat > 0) {
            const row = {route, history, repeat, step, pose: poses[pose], ns: Number(ticks[1] - ticks[0])};
            if (repeat === 1) {
              const values = new Float32Array(data, 16);
              let samples = 0, error = 0, missing = 0, haze = 0, rejected = 0, uncovered = 0, absent = 0;
              let clear = 0, residual = 0, dense = 0, late = 0;
              for (let i = 0; i < count; i++) {
                const index = roll ? count - 1 - i : i;
                const short = i % width === edge;
                const actual = values[4 * i];
                const expected = short ? 1 : reference[pose][index];
                if (expected < 0) continue;
                samples++;
                const delta = actual - expected;
                error += Math.abs(delta);
                missing += Math.max(delta, 0);
                haze += Math.max(-delta, 0);
                if (!values[4 * i + 2]) rejected++;
                if (route === 'depth' && step > 0 && i % width === steps[step - 1][1]) {
                  uncovered++;
                  absent += values[4 * i + 3];
                }
                if (route === 'wind' && reference[1][index] === 1 && reference[0][index] < 0.9) {
                  if (pose === 1) { clear++; residual += Math.max(1 - actual, 0); }
                  else { dense++; if (actual >= 0.9) late++; }
                }
              }
              row.metrics = {samples, mean: error / samples, missing: missing / samples, haze: haze / samples,
                rejected, uncovered, absent, clear, residual: clear && residual / clear, dense, late};
            }
            results.push(row);
          }
          read.unmap();
        }
      }
    }
  }
  device.destroy();
  return results;
}
