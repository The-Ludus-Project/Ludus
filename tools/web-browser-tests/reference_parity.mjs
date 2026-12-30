// Exercise both RT1 traversals in Wasm. A second page tests admission using only a synthetic adapter identity.
import assert from 'node:assert/strict';
import {execFile} from 'node:child_process';
import {readFile} from 'node:fs/promises';
import {resolve} from 'node:path';
import {promisify} from 'node:util';
import {chromium} from 'playwright';

const root = resolve(process.argv[2] ?? 'out/build/web-emscripten-development', 'tools/web-reference-parity-probe');
const files = new Map([['/', ['index.html', 'text/html']], ['/index.js', ['index.js', 'text/javascript']],
  ['/index.wasm', ['index.wasm', 'application/wasm']]]);
const pin = JSON.parse(await readFile(new URL('../../config/shader_toolchain.json', import.meta.url))).wgsl_validator;
const args = ['--enable-unsafe-webgpu'];
if (process.platform === 'linux') args.push('--enable-features=Vulkan', '--use-angle=vulkan', '--disable-vulkan-surface');
const executablePath = process.env.LUDUS_QA_BROWSER;
const browser = await chromium.launch(executablePath ? {executablePath, args} : {channel: 'chromium', args});

// Sample just this browser's GPU process. External driver compiler processes and swap are outside this measure.
async function observeMemory() {
  const session = await browser.newBrowserCDPSession();
  const {processInfo} = await session.send('SystemInfo.getProcessInfo');
  const gpu = processInfo.find(process => process.type.toLowerCase() === 'gpu');
  assert.ok(gpu, 'Chromium did not report a GPU process');
  const sample = async () => Number((await promisify(execFile)('ps', ['-o', 'rss=', '-p', String(gpu.id)])).stdout);
  const baselineKiB = await sample();
  let peakKiB = baselineKiB;
  let samples = 0;
  let timer;
  let failure;
  const poll = async () => {
    try {
      peakKiB = Math.max(peakKiB, await sample());
      ++samples;
      if (timer) timer = setTimeout(poll, 100);
    } catch (error) {
      failure = error;
    }
  };
  timer = setTimeout(poll, 100);
  return () => {
    clearTimeout(timer);
    timer = undefined;
    if (failure) throw failure;
    assert.ok(peakKiB > 0 && samples > 0, 'No GPU memory samples');
    return {baselineKiB, peakKiB, samples};
  };
}

async function run(synthetic) {
  const page = await browser.newPage();
  await page.route('http://127.0.0.1/**', async route => {
    const file = files.get(new URL(route.request().url()).pathname);
    if (!file) return route.fulfill({status: 404, body: ''});
    return route.fulfill({contentType: file[1], body: await readFile(resolve(root, file[0]))});
  });
  await page.addInitScript(synthetic => {
    // Observe the adapter the engine uses. A second requestAdapter could return another device.
    const requestDevice = GPUAdapter.prototype.requestDevice;
    const report = window.rt1 = {synthetic, pipelines: []};
    GPUAdapter.prototype.requestDevice = function (...parameters) {
      const {vendor, architecture, device, description, isFallbackAdapter} = this.info;
      report.adapter = {vendor, architecture, device, description, isFallbackAdapter};
      if (synthetic) {
        Object.defineProperty(this, 'info', {value: {vendor: 'intel', architecture: 'gen-9', device: '',
          description: '', isFallbackAdapter, subgroupMinSize: this.info.subgroupMinSize,
          subgroupMaxSize: this.info.subgroupMaxSize}});
      }
      report.expectRejection = this.info.vendor === 'intel' && this.info.architecture === 'gen-9';
      return requestDevice.apply(this, parameters);
    };
    const createModule = GPUDevice.prototype.createShaderModule;
    GPUDevice.prototype.createShaderModule = function (descriptor) {
      if (report.expectRejection && /fn (TraceMain|ReduceMain)\(/.test(descriptor.code)) {
        throw Error('RT1 reached shader creation on Intel gen-9');
      }
      return createModule.call(this, descriptor);
    };
    const createPipeline = GPUDevice.prototype.createComputePipelineAsync;
    GPUDevice.prototype.createComputePipelineAsync = async function (descriptor) {
      const entry = descriptor.compute.entryPoint;
      if (report.expectRejection) throw Error('Unexpected pipeline on Intel gen-9: ' + entry);
      const start = performance.now();
      const pipeline = await createPipeline.call(this, descriptor);
      report.pipelines.push({entry, milliseconds: performance.now() - start});
      return pipeline;
    };
  }, synthetic);
  const pairs = [];
  let rejected = false;
  const result = new Promise((accept, reject) => {
    page.on('console', message => {
      const line = message.text();
      console.log(line);
      if (line.includes('RT1 pair seed=')) pairs.push(line);
      if (line.includes('RT1 Unsupported')) rejected = true;
      if (line.includes('FAILED:') || line.includes('Aborted(')) reject(Error(line));
      if (line.startsWith('LUDUS_WEB_TEST_RESULT')) accept(line);
    });
    page.on('pageerror', reject);
    page.on('crash', () => reject(Error('RT1 page crashed')));
    setTimeout(() => reject(Error('RT1 browser probe timed out')), 10 * 60 * 1000).unref();
  });
  result.catch(() => {});
  const finishMemory = synthetic ? undefined : await observeMemory();
  try {
    await page.goto('http://127.0.0.1/', {waitUntil: 'commit'});
    const counts = await result;
    const report = await page.evaluate(() => window.rt1);
    console.log(JSON.stringify({browser: browser.version(), args, ...report, pairs, counts}));
    assert.match(counts, /^LUDUS_WEB_TEST_RESULT passed=1 failed=0 skipped=0 assertions=[1-9]\d*$/);
    assert.equal(report.adapter.isFallbackAdapter, false);
    assert.doesNotMatch(JSON.stringify(report.adapter), /swiftshader|llvmpipe|lavapipe|warp/i);
    assert.equal(rejected, report.expectRejection);
    if (synthetic) assert.ok(rejected);
    if (rejected) {
      assert.deepEqual(report.pipelines, []);
      assert.deepEqual(pairs, []);
    } else {
      assert.deepEqual(report.pipelines.map(item => item.entry).sort(), ['ReduceMain', 'TraceMain']);
      assert.equal(pairs.length, 2);
    }
  } finally {
    if (finishMemory) console.log(JSON.stringify({gpuProcess: finishMemory()}));
    await page.close();
  }
}

try {
  if (!executablePath) assert.equal(browser.version(), pin.chromium_version);
  await run(true);
  await run(false);
} finally {
  await browser.close();
}
