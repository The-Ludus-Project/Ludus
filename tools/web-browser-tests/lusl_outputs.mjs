// Run the two WGSL artifacts of the renderer's output initializer test directly.
// This exercises browser compilation and copy-out, independently of the native RHI.
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {resolve} from 'node:path';
import {chromium} from 'playwright';

const root = resolve(process.argv[2] ?? 'out/build/linux-clang-debug',
  'modules/graphics/renderer/ludus-shaders/ludus_renderer_render_tests');
const pin = JSON.parse(await readFile(new URL('../../config/shader_toolchain.json', import.meta.url))).wgsl_validator;
const kernels = await Promise.all(['lusl_outputs', 'slang_outputs'].map(name =>
  readFile(resolve(root, name, name + '.compute.wgsl'), 'utf8')));

// outputs.lusl writes eight words per invocation in a single group. Check both
// implementations against the host as well as one another, including float bits.
const threadCount = 64;
const bits = value => new Uint32Array(new Float32Array([value]).buffer)[0];
const expected = [];
for (let id = 0; id < threadCount; ++id) {
  const early = id % 3 === 0;
  const success = id % 3 === 1;
  expected.push(Number(success), 0, bits(early ? 0 : id), bits(success ? 2 : 0),
    bits(success ? id * 0.25 : 0.25), early ? 0xffffffff : id, 1, id + 1);
}

const mode = process.env.LUDUS_QA_GPU ?? 'swiftshader';
assert.ok(['hardware', 'swiftshader'].includes(mode), 'Set LUDUS_QA_GPU to hardware or swiftshader');
const args = ['--enable-unsafe-webgpu'];
if (mode === 'swiftshader') {
  args.push('--enable-features=Vulkan', '--use-webgpu-adapter=swiftshader', '--use-angle=swiftshader',
    '--use-vulkan=swiftshader', '--disable-vulkan-surface', '--enable-unsafe-swiftshader');
} else if (process.platform === 'linux') {
  args.push('--enable-features=Vulkan', '--use-angle=vulkan', '--disable-vulkan-surface');
}
const browser = await chromium.launch({channel: 'chromium', args});
try {
  assert.equal(browser.version(), pin.chromium_version);
  const page = await browser.newPage();
  // A loopback origin enables WebGPU. Serve the empty document in memory.
  await page.route('http://127.0.0.1/', route => route.fulfill({contentType: 'text/html', body: '<!doctype html>'}));
  await page.goto('http://127.0.0.1/');
  const {adapter, results} = await page.evaluate(async ({kernels, size}) => {
    const gpu = await navigator.gpu?.requestAdapter();
    if (!gpu) throw Error('No WebGPU adapter. Check Chromium GPU support and the selected LUDUS_QA_GPU mode.');
    const {vendor, architecture, device, description, isFallbackAdapter} = gpu.info;
    const context = await gpu.requestDevice();
    const results = [];
    for (const code of kernels) {
      context.pushErrorScope('validation');
      const pipeline = await context.createComputePipelineAsync({
        layout: 'auto', compute: {module: context.createShaderModule({code})}
      });
      const buffer = context.createBuffer({size, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC,
        mappedAtCreation: true});
      new Uint32Array(buffer.getMappedRange()).fill(0xffffffff);
      buffer.unmap();
      const readback = context.createBuffer({size, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
      const encoder = context.createCommandEncoder();
      const pass = encoder.beginComputePass();
      pass.setPipeline(pipeline);
      pass.setBindGroup(0, context.createBindGroup({layout: pipeline.getBindGroupLayout(0),
        entries: [{binding: 0, resource: {buffer}}]}));
      pass.dispatchWorkgroups(1);
      pass.end();
      encoder.copyBufferToBuffer(buffer, 0, readback, 0, size);
      context.queue.submit([encoder.finish()]);
      const error = await context.popErrorScope();
      if (error) throw Error(error.message);
      await readback.mapAsync(GPUMapMode.READ);
      results.push(Array.from(new Uint32Array(readback.getMappedRange())));
      readback.destroy();
      buffer.destroy();
    }
    context.destroy();
    return {adapter: {vendor, architecture, device, description, isFallbackAdapter}, results};
  }, {kernels, size: expected.length * Uint32Array.BYTES_PER_ELEMENT});
  assert.equal(adapter.isFallbackAdapter, mode === 'swiftshader', JSON.stringify(adapter));
  if (mode === 'hardware') {
    assert.doesNotMatch(JSON.stringify(adapter), /swiftshader|llvmpipe|lavapipe|warp/i);
  } else {
    assert.match(adapter.architecture, /swiftshader/i);
  }
  const [lusl, slang] = results;
  assert.deepEqual(lusl, slang);
  assert.deepEqual(lusl, expected);
  console.log(JSON.stringify({chromium: browser.version(), args, adapter, threadCount, matchedWords: lusl.length}));
} finally {
  await browser.close();
}
