// Run tools/web-edge-parity-probe in a browser: the edge_hit and edge_visibility structured-record GPU tests on WebGPU,
// against the CPU twin compiled to Wasm. The probe prints one line per failed comparison and one result line.
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {resolve} from 'node:path';
import {chromium} from 'playwright';

const root = resolve(process.argv[2] ?? 'out/build/web-emscripten-development', 'tools/web-edge-parity-probe');
const pin = JSON.parse(await readFile(new URL('../../config/shader_toolchain.json', import.meta.url))).wgsl_validator;
const files = {'/': ['index.html', 'text/html'], '/index.js': ['index.js', 'text/javascript'],
  '/index.wasm': ['index.wasm', 'application/wasm']};
const caseCount = 3;
// Three cold pipelines and the CPU twin; SwiftShader compiles on the CPU.
const timeoutMilliseconds = 20 * 60 * 1000;

const mode = process.env.LUDUS_QA_GPU ?? 'swiftshader';
assert.ok(['hardware', 'swiftshader'].includes(mode), 'Set LUDUS_QA_GPU to hardware or swiftshader');
const args = ['--enable-unsafe-webgpu'];
if (mode === 'swiftshader') {
  args.push('--enable-features=Vulkan', '--use-webgpu-adapter=swiftshader', '--use-angle=swiftshader',
    '--use-vulkan=swiftshader', '--disable-vulkan-surface', '--enable-unsafe-swiftshader');
} else if (process.platform === 'linux') {
  args.push('--enable-features=Vulkan', '--use-angle=vulkan', '--disable-vulkan-surface');
}
// The pinned Chromium is the default. LUDUS_QA_BROWSER names another installed Chromium; the report records its version.
const executablePath = process.env.LUDUS_QA_BROWSER;
const browser = await chromium.launch(executablePath ? {executablePath, args} : {channel: 'chromium', args});
try {
  if (!executablePath) assert.equal(browser.version(), pin.chromium_version);
  const page = await browser.newPage();
  // A loopback origin enables WebGPU. Serve the built probe from memory.
  await page.route('http://127.0.0.1/**', async route => {
    const file = files[new URL(route.request().url()).pathname];
    if (!file) return route.fulfill({status: 404, body: ''});
    return route.fulfill({contentType: file[1], body: await readFile(resolve(root, file[0]))});
  });
  const output = [];
  const finished = new Promise((accept, reject) => {
    page.on('console', message => {
      const text = message.text();
      output.push(text);
      console.log(text);
      if (text.startsWith('LUDUS_WEB_TEST_RESULT')) accept(text);
    });
    page.on('pageerror', error => reject(error));
    page.on('crash', () => reject(Error('The probe page crashed')));
    setTimeout(() => reject(Error('The probe did not finish')), timeoutMilliseconds).unref();
  });
  // The probe can fail before the page finishes loading; the await below still reports it.
  finished.catch(() => {});
  await page.goto('http://127.0.0.1/');
  const result = await finished;
  const adapter = await page.evaluate(async () => {
    const gpu = await navigator.gpu.requestAdapter();
    const {vendor, architecture, device, description, isFallbackAdapter} = gpu.info;
    return {vendor, architecture, device, description, isFallbackAdapter};
  });
  if (mode === 'hardware') {
    assert.equal(adapter.isFallbackAdapter, false, JSON.stringify(adapter));
    assert.doesNotMatch(JSON.stringify(adapter), /swiftshader|llvmpipe|lavapipe|warp/i);
  } else {
    assert.match(adapter.architecture, /swiftshader/i);
  }
  const counts = /^LUDUS_WEB_TEST_RESULT passed=(\d+) failed=0 skipped=0 assertions=(\d+)$/.exec(result);
  assert.ok(counts, result);
  assert.equal(Number(counts[1]), caseCount);
  const assertions = Number(counts[2]);
  assert.ok(assertions > 0, result);
  assert.equal(output.some(line => line.includes('FAILED')), false);
  console.log(JSON.stringify({browser: browser.version(), args, adapter, cases: caseCount, assertions}));
} finally {
  await browser.close();
}
