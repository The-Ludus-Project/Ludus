// Installed-SDK layered terrain material in Chromium. terrain_layers.cpp draws the native GPU suite's scenes through the
// installed clustered raster recipe and compares base colour, normal and roughness with the suite's CPU oracle on forced
// WebGPU, forced WebGL 2 and Auto without WebGPU.
// By default it runs on the SwiftShader software adapter and only on WebGPU: SwiftShader's WebGL 2 driver spends minutes
// on the clustered debug recipe and loses the context, with or without layered terrain. LUDUS_BROWSER_DEFAULT_ADAPTER=1
// uses the browser's default adapter for physical qualification, runs every scenario and requires a hardware adapter. LUDUS_QA_BROWSER names
// another Chromium executable, whose version is recorded instead of pinned, and LUDUS_BROWSER_ARGS adds
// space-separated browser flags. See docs/modules/graphics/terrain.md#layered-terrain-in-a-browser.
import assert from 'node:assert/strict';
import {readFile, writeFile, mkdir, access} from 'node:fs/promises';
import {createServer} from 'node:http';
import {arch, platform, release} from 'node:os';
import {resolve, sep} from 'node:path';
import {createRequire} from 'node:module';
const require = createRequire(new URL('../../tools/web-browser-tests/package.json', import.meta.url));
const {chromium} = require('playwright');
const root = resolve(process.argv[2]);
const output = resolve(process.argv[3] || 'out/terrain-layers-browser');
// Values shared with terrain_layers.cpp, terrain_layers_oracle.h and the public rhi::Backend enumeration.
const BACKEND = {webgpu: 1, webgl2: 2};
const IMAGES = 31 * 3;
const CODE_TOLERANCE = 3;
const NORMAL_CODE_TOLERANCE = 6;
const isDefaultAdapter = process.env.LUDUS_BROWSER_DEFAULT_ADAPTER === '1';
const executablePath = process.env.LUDUS_QA_BROWSER || undefined;
const extraArgs = (process.env.LUDUS_BROWSER_ARGS || '').split(' ').filter(argument => argument !== '');
await mkdir(output, {recursive: true});
for (const name of ['terrain_layers.html', 'terrain_layers.js', 'terrain_layers.wasm']) await access(resolve(root, name));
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
const software = ['--enable-unsafe-webgpu', '--enable-features=Vulkan', '--use-webgpu-adapter=swiftshader', '--use-angle=swiftshader', '--use-vulkan=swiftshader', '--disable-vulkan-surface', '--enable-unsafe-swiftshader'];
const args = [...(isDefaultAdapter ? [] : software), ...extraArgs];
const report = {
  kind: isDefaultAdapter ? 'real Chromium on the default adapter' : 'real Chromium software GPU; physical GPU acceptance separate',
  args, host: {platform: platform(), release: release(), arch: arch()}, cases: [], console: [],
};
const allScenarios = [
  {name: 'webgpu', backend: 'webgpu', expected: BACKEND.webgpu},
  {name: 'webgl2', backend: 'webgl2', expected: BACKEND.webgl2},
  {name: 'auto-fallback', backend: 'auto', expected: BACKEND.webgl2, hideWebGpu: true},
];
const scenarios = allScenarios.filter(scenario => isDefaultAdapter || scenario.expected === BACKEND.webgpu);
report.skipped = allScenarios.filter(scenario => !scenarios.includes(scenario))
  .map(scenario => ({scenario: scenario.name, reason: 'SwiftShader WebGL 2 loses its context compiling the clustered debug recipe'}));
for (const {scenario, reason} of report.skipped) console.log(`Skipped ${scenario}: ${reason}`);
let browser, page, current;
try {
  // The headless shell exposes no hardware adapter; the full browser in headless mode does.
  browser = await chromium.launch({headless: true, args,
    ...(executablePath ? {executablePath} : isDefaultAdapter ? {channel: 'chromium'} : {})});
  report.version = browser.version();
  if (!executablePath) {
    const pin = JSON.parse(await readFile(new URL('../../config/shader_toolchain.json', import.meta.url))).wgsl_validator;
    assert.equal(report.version, pin.chromium_version);
  }
  for (const scenario of scenarios) {
    current = scenario.name;
    const context = await browser.newContext();
    await context.addInitScript(({hideWebGpu}) => {
      window.__qaAdapter = null;
      window.__qaRenderer = null;
      const getContext = HTMLCanvasElement.prototype.getContext;
      HTMLCanvasElement.prototype.getContext = function(kind, ...rest) {
        const context = getContext.call(this, kind, ...rest);
        if (kind === 'webgl2' && context) {
          const extension = context.getExtension('WEBGL_debug_renderer_info');
          window.__qaRenderer = context.getParameter(extension ? extension.UNMASKED_RENDERER_WEBGL : context.RENDERER);
        }
        return context;
      };
      if (hideWebGpu) Object.defineProperty(navigator, 'gpu', {get: () => undefined});
      if (!navigator.gpu) return;
      const requestAdapter = navigator.gpu.requestAdapter.bind(navigator.gpu);
      navigator.gpu.requestAdapter = async (...args) => {
        const adapter = await requestAdapter(...args);
        if (adapter && adapter.info) window.__qaAdapter = {vendor: adapter.info.vendor, architecture: adapter.info.architecture, device: adapter.info.device, description: adapter.info.description, isFallbackAdapter: adapter.info.isFallbackAdapter ?? adapter.isFallbackAdapter ?? null};
        return adapter;
      };
    }, {hideWebGpu: scenario.hideWebGpu === true});
    page = await context.newPage();
    const errors = [];
    page.on('pageerror', error => errors.push(String(error)));
    page.on('console', message => report.console.push({scenario: scenario.name, type: message.type(), text: message.text()}));
    await page.goto(`http://127.0.0.1:${server.address().port}/terrain_layers.html?backend=${scenario.backend}`);
    await page.waitForFunction(() => ['passed', 'failed'].includes(document.querySelector('#status')?.dataset.state), null, {timeout: 240000});
    const status = await page.locator('#status').evaluate(node => ({...node.dataset}));
    const {adapter, renderer} = await page.evaluate(() => ({adapter: window.__qaAdapter, renderer: window.__qaRenderer}));
    const detail = JSON.stringify({status, adapter, renderer});
    assert.equal(status.state, 'passed', detail);
    assert.equal(Number(status.backend), scenario.expected, detail);
    // Every case in every debug view, so a truncated run cannot pass.
    assert.equal(Number(status.compared), IMAGES, detail);
    assert.ok(Number(status.color) <= CODE_TOLERANCE, detail);
    assert.ok(Number(status.normal) <= NORMAL_CODE_TOLERANCE, detail);
    assert.ok(Number(status.roughness) <= CODE_TOLERANCE, detail);
    if (scenario.hideWebGpu) assert.equal(adapter, null, detail);
    if (isDefaultAdapter && scenario.expected === BACKEND.webgpu) assert.equal(adapter?.isFallbackAdapter, false, detail);
    if (isDefaultAdapter && scenario.expected === BACKEND.webgl2) {
      assert.ok(renderer && !/swiftshader|llvmpipe|softpipe/i.test(renderer), detail);
    }
    assert.deepEqual(errors, []);
    report.cases.push({scenario: scenario.name, outcome: 'passed', status, adapter, renderer});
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
