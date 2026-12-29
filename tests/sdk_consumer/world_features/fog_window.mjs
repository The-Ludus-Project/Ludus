// Rasterize the installed renderer's ComposeFog on a physical WebGPU adapter. No scene or sky tables
// are needed for this dark Sun control. Only the point light emits and the two dry rays have no light.
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {mkdtemp, readFile, rm} from 'node:fs/promises';
import {createServer} from 'node:http';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

async function render(code) {
  const adapter = await navigator.gpu.requestAdapter({powerPreference: 'high-performance'});
  if (!adapter || adapter.info.isFallbackAdapter !== false) throw Error('Physical WebGPU adapter required');
  const device = await adapter.requestDevice();
  device.pushErrorScope('validation');
  const module = device.createShaderModule({code});
  const pipeline = await device.createRenderPipelineAsync({
    layout: 'auto', vertex: {module, entryPoint: 'Full'},
    fragment: {module, entryPoint: 'FogMain', targets: [{format: 'rgba32float'}]},
  });
  const target = device.createTexture({size: [6, 1], format: 'rgba32float',
    usage: GPUTextureUsage.COPY_SRC | GPUTextureUsage.RENDER_ATTACHMENT});
  const blank = device.createTexture({size: [256, 256], format: 'rgba8unorm', usage: GPUTextureUsage.TEXTURE_BINDING});
  const group = device.createBindGroup({layout: pipeline.getBindGroupLayout(0),
    entries: [{binding: 0, resource: blank.createView()}]});
  const data = device.createBuffer({size: 256, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
  const encoder = device.createCommandEncoder();
  const pass = encoder.beginRenderPass({colorAttachments: [{view: target.createView(), loadOp: 'clear',
    clearValue: [0, 0, 0, 0], storeOp: 'store'}]});
  pass.setPipeline(pipeline);
  pass.setBindGroup(0, group);
  pass.draw(3);
  pass.end();
  encoder.copyTextureToBuffer({texture: target}, {buffer: data, bytesPerRow: 256}, [6, 1]);
  device.queue.submit([encoder.finish()]);
  const error = await device.popErrorScope();
  if (error) throw Error(error.message);
  await data.mapAsync(GPUMapMode.READ);
  const pixels = Array.from(new Float32Array(data.getMappedRange(), 0, 24));
  const {vendor, architecture, description, isFallbackAdapter} = adapter.info;
  return {vendor, architecture, description, isFallbackAdapter, platform: navigator.userAgent, pixels};
}

const shader = await readFile(process.argv[2], 'utf8') + `
@vertex fn Full(@builtin(vertex_index) i:u32) -> @builtin(position) vec4f {
  return vec4f(vec2f(f32((i<<1u)&2u), f32(i&2u))*2.0-1.0, 0., 1.);
}`;
const page = `<!doctype html><script type="module">
const render = ${render};
const result = await render(await (await fetch('/shader')).text()).catch(error => ({error:String(error)}));
await fetch('/result', {method:'POST', body:JSON.stringify(result)});
</script>`;
assert.ok(process.env.CHROME, 'Set CHROME to the Chromium executable');
const profile = await mkdtemp(join(tmpdir(), 'ludus-fog-'));
const result = Promise.withResolvers();
const server = createServer(async (request, response) => {
  if (request.url === '/result' && request.method === 'POST') {
    let bytes = '';
    for await (const chunk of request) bytes += chunk;
    response.end();
    result.resolve(bytes);
  } else if (request.url === '/shader') {
    response.end(shader);
  } else if (request.url === '/') {
    response.writeHead(200, {'Content-Type': 'text/html'}).end(page);
  } else {
    response.writeHead(404).end();
  }
});
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const browser = spawn(process.env.CHROME, ['--headless=new', '--no-first-run', '--disable-background-networking',
  '--enable-unsafe-webgpu', '--user-data-dir=' + profile, 'http://127.0.0.1:' + server.address().port],
  {stdio: 'inherit'});
const timeout = setTimeout(() => result.reject(Error('WebGPU readback timed out')), 120000);
browser.once('error', result.reject);
browser.once('exit', () => result.reject(Error('Chromium exited before readback')));
try {
  const report = JSON.parse(await result.promise);
  console.log(report);
  assert.equal(report.error, undefined);
  assert.equal(report.isFallbackAdapter, false);
  const {pixels} = report;
  // Same projected shadow union and coefficients as the native 32,768-point integral.
  for (const [index, separation] of [-1, 0.625, 0, 4].entries()) {
    let reference = 0;
    const step = 8 / 32768;
    for (let i = 0; i < 32768; ++i) {
      const z = 4 - (i + 0.5) * step;
      if (separation === 4 || (separation >= 0 && Math.abs(z) >= (separation - 0.5) * 4 / 2.05 &&
          Math.abs(z) <= (separation + 0.5) * 4 / 1.95)) continue;
      const square = 16 + z * z;
      const depth = 0.150018 * (4 - z + Math.sqrt(square)) + 2 * 0.000018;
      reference += Math.exp(-depth) * (1 - square * square / 16 ** 4) ** 2 / square;
    }
    reference *= 0.15 * 0.8 * 240 * step / (4 * Math.PI);
    assert.ok(Math.abs(pixels[4 * index] - reference) <= (reference === 0 ? 1e-6 : 0.025));
    assert.ok(Math.abs(pixels[4 * index + 1] - Math.exp(-1.2)) < 1e-5);
  }
  for (const [index, distance] of [[4, 11], [5, 5]]) {
    const depth = (distance - 2) * 0.1 / Math.E + Math.min(distance - 2, 8) * 0.15;
    assert.ok(Math.abs(pixels[4 * index + 1] - Math.exp(-depth)) < 1e-4);
  }
} finally {
  clearTimeout(timeout);
  server.close();
  server.closeAllConnections();
  if (browser.pid && browser.exitCode === null && browser.signalCode === null) {
    const closed = new Promise(resolve => browser.once('close', resolve));
    browser.kill();
    const deadline = setTimeout(() => browser.kill('SIGKILL'), 5000);
    await closed;
    clearTimeout(deadline);
  }
  await rm(profile, {recursive: true, force: true, maxRetries: 5});
}
