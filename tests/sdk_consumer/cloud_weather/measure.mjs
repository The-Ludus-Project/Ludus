// Run the installed WebGPU replay on a physical adapter. Optional render-pass timestamps are collected
// separately from the RHI frame query. Resolve them on the queue after the application's command buffer.
import assert from 'node:assert/strict';
import {compareHistory} from './history.mjs';
import {access, mkdir, readFile, writeFile} from 'node:fs/promises';
import {createServer} from 'node:http';
import {createRequire} from 'node:module';
import {resolve} from 'node:path';
const require = createRequire(new URL('../../../tools/web-browser-tests/package.json', import.meta.url));
const {chromium} = require('playwright');
const [build, output, native] = process.argv.slice(2);
assert.ok(build && output, 'Usage: node measure.mjs <web-build> <output> [native-frames]');
await mkdir(output, {recursive: true});
const resources = new Map([
  ['/', ['index.html', 'text/html']],
  ['/cloud_weather.js', ['cloud_weather.js', 'text/javascript']],
  ['/cloud_weather.wasm', ['cloud_weather.wasm', 'application/wasm']],
]);
for (const [file] of resources.values()) await access(resolve(build, file));
const server = createServer(async (request, response) => {
  if (request.url === '/favicon.ico') return response.writeHead(204).end();
  const resource = resources.get(request.url);
  if (!resource) return response.writeHead(404).end();
  try {
    const bytes = await readFile(resolve(build, resource[0]));
    response.writeHead(200, {'Content-Type': resource[1]}).end(bytes);
  } catch {
    response.writeHead(404).end();
  }
});

// The WebGPU RHI exposes aggregate frame timings only. Instrument the local test's render encoders,
// keeping the application's own timestamp writes intact. No shader, exposure or camera changes.
function measurePasses() {
  const requestDevice = GPUAdapter.prototype.requestDevice;
  GPUAdapter.prototype.requestDevice = async function (...args) {
    const selected = await requestDevice.apply(this, args);
    const {vendor, architecture, device, description, isFallbackAdapter} = this.info;
    globalThis.cloudAdapter = {vendor, architecture, device, description, isFallbackAdapter,
      timestamps: selected.features.has('timestamp-query')};
    return selected;
  };
  // Browser validation scopes can carry the only actionable diagnostic for a failed shader or pipeline.
  const pop = GPUDevice.prototype.popErrorScope;
  GPUDevice.prototype.popErrorScope = async function () {
    const error = await pop.call(this);
    if (error) console.error(error.message);
    return error;
  };
  const devices = new WeakMap();
  const batches = new WeakMap();
  const results = [];
  globalThis.cloudPasses = results;
  const create = GPUDevice.prototype.createCommandEncoder;
  GPUDevice.prototype.createCommandEncoder = function (...args) {
    const encoder = create.apply(this, args);
    if (this.features.has('timestamp-query')) devices.set(encoder, this);
    return encoder;
  };
  const begin = GPUCommandEncoder.prototype.beginRenderPass;
  const finish = GPUCommandEncoder.prototype.finish;
  const submit = GPUQueue.prototype.submit;
  GPUCommandEncoder.prototype.beginRenderPass = function (descriptor) {
    const device = devices.get(this);
    if (!device || !globalThis.cloudSample?.sample || descriptor.timestampWrites) {
      return begin.call(this, descriptor);
    }
    if (!batches.has(this)) {
      const queries = device.createQuerySet({type: 'timestamp', count: 128});
      batches.set(this, {device, queries, ...globalThis.cloudSample, labels: []});
    }
    const {queries, labels} = batches.get(this);
    const first = 2 * labels.length;
    if (first >= queries.count) throw Error('Cloud timing query capacity exceeded');
    labels.push(descriptor.label || descriptor.colorAttachments[0]?.view.label || '');
    return begin.call(this, {...descriptor, timestampWrites: {
      querySet: queries, beginningOfPassWriteIndex: first, endOfPassWriteIndex: first + 1,
    }});
  };
  GPUCommandEncoder.prototype.finish = function (...args) {
    const commands = finish.apply(this, args);
    if (batches.has(this)) batches.set(commands, batches.get(this));
    return commands;
  };
  GPUQueue.prototype.submit = function (commands) {
    submit.call(this, commands);
    for (const command of commands) {
      if (!batches.has(command)) continue;
      const {device, queries, view, sample, labels} = batches.get(command);
      const size = 16 * labels.length;
      const storage = device.createBuffer({size, usage: GPUBufferUsage.QUERY_RESOLVE | GPUBufferUsage.COPY_SRC});
      const read = device.createBuffer({size, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST});
      const encoder = create.call(device);
      encoder.resolveQuerySet(queries, 0, 2 * labels.length, storage, 0);
      encoder.copyBufferToBuffer(storage, 0, read, 0, size);
      submit.call(this, [finish.call(encoder)]);
      const submitted = Date.now();
      results.push(read.mapAsync(GPUMapMode.READ).then(() => {
        const ticks = new BigUint64Array(read.getMappedRange());
        return {view, sample, submitted, passes: labels.map((label, index) => ({
          label, ns: Number(ticks[2 * index + 1] - ticks[2 * index]),
        }))};
      }).finally(() => {
        read.destroy();
        storage.destroy();
        queries.destroy();
      }));
    }
  };
}

function compare(actual, reference) {
  assert.equal(actual.length, reference.length);
  let sum = 0;
  let maximum = 0;
  for (let i = 0; i < actual.length; i++) {
    if (i % 4 === 3) continue;
    const difference = Math.abs(actual[i] - reference[i]);
    sum += difference;
    maximum = Math.max(maximum, difference);
  }
  return {mean: sum / (actual.length * 0.75), maximum};
}

await new Promise(ready => server.listen(0, '127.0.0.1', ready));
let browser;
try {
  browser = await chromium.launch({
    executablePath: process.env.CHROME,
    args: ['--enable-unsafe-webgpu', '--enable-features=Vulkan', '--use-angle=vulkan', '--disable-vulkan-surface'],
  });
  const page = await browser.newPage();
  const errors = [];
  const log = [];
  page.on('pageerror', error => { errors.push(error.message); console.error(error); });
  page.on('console', message => { log.push(message.text()); console.log(message.text()); });
  await page.addInitScript(measurePasses);
  await page.goto('http://127.0.0.1:' + server.address().port);
  await page.waitForFunction(() => ['passed', 'failed'].includes(document.querySelector('output').dataset.state) ||
    document.querySelector('output').textContent.startsWith('Aborted'), null, {timeout: 600000});
  const result = await page.locator('output').textContent();
  const identity = await page.evaluate(() => globalThis.cloudAdapter);
  console.log(browser.version(), identity);
  assert.ok(identity, 'No WebGPU device selected: ' + result);
  assert.equal(identity.isFallbackAdapter, false, 'A fallback adapter cannot qualify this run');
  const passes = await page.evaluate(() => Promise.all(globalThis.cloudPasses));
  const differences = {};
  const names = await page.evaluate(() => globalThis.cloudFrames.map(frame => frame.name));
  for (const name of names) {
    assert.match(name, /^[a-z0-9-]+\.rgba$/);
    const bytes = await page.evaluate(key => {
      const {pixels} = globalThis.cloudFrames.find(frame => frame.name === key);
      const chunks = [];
      for (let i = 0; i < pixels.length; i += 8192) chunks.push(String.fromCharCode(...pixels.subarray(i, i + 8192)));
      return btoa(chunks.join(''));
    }, name);
    const pixels = Buffer.from(bytes, 'base64');
    await writeFile(resolve(output, name), pixels);
    if (native) differences[name] = compare(pixels, await readFile(resolve(native, name)));
  }
  // In this linear graph the last render pass resolves Deferred/Lighting. The RHI frame query also
  // includes the earlier shadow pass. Never substitute CPU or presentation timings for either.
  const p95 = values => values.toSorted((a, b) => a - b)[Math.ceil(values.length * 0.95) - 1];
  const timings = {};
  for (const view of new Set(passes.map(entry => entry.view))) {
    const samples = passes.filter(entry => entry.view === view);
    const frames = log.filter(line => line.includes(' ' + view + ' sample=') && line.includes('frame_ns='));
    assert.equal(samples.length, 20);
    assert.equal(frames.length, samples.length);
    timings[view] = {lightingNs: p95(samples.map(entry => entry.passes.at(-1).ns)),
      frameNs: p95(frames.map(line => Number(line.match(/frame_ns=(\d+)/)[1])))};
  }
  const report = {browser: browser.version(), identity, result, errors, differences, timings, passes, log};
  await writeFile(resolve(output, 'report.json'), JSON.stringify(report, null, 2));
  console.log(result, differences);
  assert.deepEqual(errors, []);
  assert.match(result, /^passed/);
  if (identity.timestamps) assert.ok(passes.length > 0, 'Timestamp queries produced no samples');
  for (const [name, {mean}] of Object.entries(differences)) assert.ok(mean <= 2, name + ' mean RGB error ' + mean);
  if (process.env.CLOUD_HISTORY === '1') {
    const history = await page.evaluate(compareHistory);
    // Pair steady-state samples by ordinal, without claiming these independent passes ran in one frame.
    for (const row of history) {
      const view = 'half-' + row.pose + '.rgba';
      const march = passes.find(entry => entry.view === view && entry.sample === row.repeat);
      row.combinedNs = march.passes.at(-1).ns + row.ns;
    }
    await writeFile(resolve(output, 'history.json'), JSON.stringify(history, null, 2));
  }
} finally {
  await browser?.close();
  server.close();
}
