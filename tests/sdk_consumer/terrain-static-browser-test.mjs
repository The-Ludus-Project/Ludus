// Installed-SDK T2 static terrain adapter in Chromium. terrain_static.cpp draws the cooked Lagazuoi crop and the
// two-material palette ramp through Ludus::GraphicsTerrain on the portable raster profile and compares each readback
// with the native GPU suite's CPU oracles: depth-tested indexed 16-bit draws, Rgba8Unorm attachments and four
// ordinary sampled material textures per palette. Forced WebGPU, forced WebGL 2 and Auto without WebGPU must all
// match. See docs/modules/graphics/terrain.md#browser-acceptance.
import assert from 'node:assert/strict';
import {readFile, writeFile, mkdir, access} from 'node:fs/promises';
import {createServer} from 'node:http';
import {resolve, sep} from 'node:path';
import {createRequire} from 'node:module';
const require = createRequire(new URL('../../tools/web-browser-tests/package.json', import.meta.url));
const {chromium} = require('playwright');
const root = resolve(process.argv[2]);
const output = resolve(process.argv[3] || 'out/terrain-static-browser');
// Values shared with terrain_static.cpp, terrain_static_scenes.h and the public rhi::Backend enumeration.
const BACKEND = {webgpu: 1, webgl2: 2};
const WIDTH = 160;
const HEIGHT = 120;
await mkdir(output, {recursive: true});
for (const name of ['terrain_static.html', 'terrain_static.js', 'terrain_static.wasm']) await access(resolve(root, name));
const server = createServer(async (request, response) => {
  const pathname = new URL(request.url, 'http://localhost').pathname;
  const path = resolve(root, '.' + pathname);
  if (!path.startsWith(root + sep)) {response.writeHead(403).end(); return;}
  try {
    const bytes = await readFile(path);
    response.writeHead(200, {'Content-Type': path.endsWith('.wasm') ? 'application/wasm' : path.endsWith('.js') ? 'text/javascript' : 'text/html'}).end(bytes);
  }
  catch {response.writeHead(404).end();}
});
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const args = ['--enable-unsafe-webgpu', '--enable-features=Vulkan', '--use-webgpu-adapter=swiftshader', '--use-angle=swiftshader', '--use-vulkan=swiftshader', '--disable-vulkan-surface', '--enable-unsafe-swiftshader'];
const report = {kind: 'real Chromium software GPU; physical GPU acceptance separate', args, cases: [], console: []};
const scenarios = [
  {name: 'webgpu', backend: 'webgpu', expected: BACKEND.webgpu},
  {name: 'webgl2', backend: 'webgl2', expected: BACKEND.webgl2},
  {name: 'auto-fallback', backend: 'auto', expected: BACKEND.webgl2, hideWebGpu: true},
];
let browser, page, current;
try {
  browser = await chromium.launch({headless: true, args});
  const pin = JSON.parse(await readFile(new URL('../../config/shader_toolchain.json', import.meta.url))).wgsl_validator;
  assert.equal(browser.version(), pin.chromium_version);
  report.version = browser.version();
  for (const scenario of scenarios) {
    current = scenario.name;
    const context = await browser.newContext();
    await context.addInitScript(({hideWebGpu}) => {
      window.__qaAdapter = null;
      if (hideWebGpu) Object.defineProperty(navigator, 'gpu', {get: () => undefined});
      if (!navigator.gpu) return;
      const requestAdapter = navigator.gpu.requestAdapter.bind(navigator.gpu);
      navigator.gpu.requestAdapter = async (...args) => {
        const adapter = await requestAdapter(...args);
        if (adapter && adapter.info) window.__qaAdapter = {vendor: adapter.info.vendor, architecture: adapter.info.architecture, description: adapter.info.description};
        return adapter;
      };
    }, {hideWebGpu: scenario.hideWebGpu === true});
    page = await context.newPage();
    const errors = [];
    page.on('pageerror', error => errors.push(String(error)));
    page.on('console', message => report.console.push({scenario: scenario.name, type: message.type(), text: message.text()}));
    await page.goto(`http://127.0.0.1:${server.address().port}/terrain_static.html?backend=${scenario.backend}`);
    await page.waitForFunction(() => ['passed', 'failed'].includes(document.querySelector('#status')?.dataset.state), null, {timeout: 120000});
    const status = await page.locator('#status').evaluate(node => ({...node.dataset}));
    const adapter = await page.evaluate(() => window.__qaAdapter);
    const detail = JSON.stringify({status, adapter});
    assert.equal(status.state, 'passed', detail);
    assert.equal(Number(status.backend), scenario.expected, detail);
    // Lagazuoi: every compared pixel matches the CPU ray cast; the view covers most of the crop and some sky.
    assert.equal(status.case0Mismatches, '0', detail);
    assert.ok(Number(status.case0Terrain) > WIDTH * HEIGHT / 3, detail);
    assert.ok(Number(status.case0Sky) > WIDTH * HEIGHT / 20, detail);
    // Palette ramp: every pixel matches the analytic blend.
    assert.equal(status.case1Mismatches, '0', detail);
    assert.equal(Number(status.case1Compared), WIDTH * HEIGHT, detail);
    // T3: two stitched seams and a finest-cell hole at a grazing angle.
    assert.equal(status.case2Mismatches, '0', detail);
    assert.equal(Number(status.case2Compared), WIDTH * HEIGHT, detail);
    // T2 motion precision (#3444): shared indexed edge near zero and at X = 50 km (30 km anchor offset with
    // mesh-space grid anchor subtraction), crossing the anchor boundary in both directions with zero gaps.
    for (const index of [3, 4]) {
      assert.equal(status[`case${index}Crossings`], '2', detail);
      assert.equal(status[`case${index}Held`], '0', detail);
      assert.equal(status[`case${index}Gaps`], '0', detail);
      assert.equal(status[`case${index}MinRows`], '144', detail);
      assert.ok(Number(status[`case${index}MaxStepMilliPx`]) <= 50, detail);
      assert.ok(Number(status[`case${index}MaxContMilliPx`]) <= 100, detail);
    }
    if (scenario.hideWebGpu) assert.equal(adapter, null, detail);
    assert.deepEqual(errors, []);
    report.cases.push({scenario: scenario.name, outcome: 'passed', status, adapter});
    await context.close();
  }
  report.outcome = 'passed';
} catch (error) {
  report.outcome = 'failed'; report.error = String(error); report.scenario = current;
  report.lastStatus = page ? await page.locator('#status').evaluate(node => ({text: node.textContent, ...node.dataset})).catch(() => null) : null;
  throw error;
} finally {
  await writeFile(resolve(output, 'report.json'), JSON.stringify(report, null, 2) + '\n');
  await browser?.close(); await new Promise(resolve => server.close(resolve));
}
