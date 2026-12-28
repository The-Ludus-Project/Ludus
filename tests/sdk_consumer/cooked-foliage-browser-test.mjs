// Mounts the World scene the Editor cooked (cooked_foliage/foliage.luscn) in Chromium with the installed SDK. The page
// decodes the scene, compares its plants with the Editor's export manifest and draws them. WebGPU, WebGL 2 and Auto
// without WebGPU must mount the same placement set. See docs/architecture/foliage.md#check-a-cooked-scene-against-its-world.
import assert from 'node:assert/strict';
import {access, mkdir, readFile, writeFile} from 'node:fs/promises';
import {createServer} from 'node:http';
import {resolve, sep} from 'node:path';
import {createRequire} from 'node:module';
const require = createRequire(new URL('../../tools/web-browser-tests/package.json', import.meta.url));
const {chromium} = require('playwright');
const root = resolve(process.argv[2]);
const output = resolve(process.argv[3] || 'out/cooked-foliage-browser');
const PAGE = 'cooked-foliage';
const TIMEOUT_MILLISECONDS = 120000;
// Values of the public rhi::Backend enumeration.
const BACKEND = {webgpu: 1, webgl2: 2};
const manifest = JSON.parse(await readFile(new URL('cooked_foliage/foliage.json', import.meta.url)));
const expected = manifest.foliage[0];
await mkdir(output, {recursive: true});
for (const extension of ['html', 'js', 'wasm']) await access(resolve(root, `${PAGE}.${extension}`));
const server = createServer(async (request, response) => {
  const path = resolve(root, '.' + new URL(request.url, 'http://localhost').pathname);
  if (!path.startsWith(root + sep)) {response.writeHead(403).end(); return;}
  try {
    const bytes = await readFile(path);
    response.writeHead(200, {'Content-Type': path.endsWith('.wasm') ? 'application/wasm' : path.endsWith('.js') ? 'text/javascript' : 'text/html'}).end(bytes);
  }
  catch {response.writeHead(404).end();}
});
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const args = ['--enable-unsafe-webgpu', '--enable-features=Vulkan', '--use-webgpu-adapter=swiftshader', '--use-angle=swiftshader', '--use-vulkan=swiftshader', '--disable-vulkan-surface', '--enable-unsafe-swiftshader'];
const report = {kind: 'real Chromium software GPU; physical GPU acceptance separate', expected, cases: [], console: []};
const scenarios = [
  {name: 'webgpu', backend: 'webgpu', expected: BACKEND.webgpu},
  {name: 'webgl2', backend: 'webgl2', expected: BACKEND.webgl2},
  {name: 'auto-fallback', backend: 'auto', expected: BACKEND.webgl2, hideWebGpu: true},
];
let browser;
try {
  browser = await chromium.launch({headless: true, args});
  const pin = JSON.parse(await readFile(new URL('../../config/shader_toolchain.json', import.meta.url))).wgsl_validator;
  report.version = browser.version();
  assert.equal(report.version, pin.chromium_version);
  for (const scenario of scenarios) {
    report.scenario = scenario.name;
    const context = await browser.newContext();
    if (scenario.hideWebGpu) await context.addInitScript(() => Object.defineProperty(navigator, 'gpu', {get: () => undefined}));
    const page = await context.newPage();
    const errors = [];
    page.on('pageerror', error => errors.push(String(error)));
    page.on('console', message => report.console.push({scenario: scenario.name, type: message.type(), text: message.text()}));
    await page.goto(`http://127.0.0.1:${server.address().port}/${PAGE}.html?backend=${scenario.backend}`);
    await page.waitForFunction(() => ['passed', 'failed'].includes(document.querySelector('#status')?.dataset.state), null, {timeout: TIMEOUT_MILLISECONDS});
    const status = await page.locator('#status').evaluate(node => ({text: node.textContent, ...node.dataset}));
    const detail = JSON.stringify(status);
    await page.locator('#image').screenshot({path: resolve(output, `${scenario.name}.png`)});
    assert.equal(status.state, 'passed', detail);
    assert.equal(Number(status.backend), scenario.expected, detail);
    assert.equal(Number(status.placements), expected.placements, detail);
    assert.deepEqual(errors, []);
    report.cases.push({scenario: scenario.name, outcome: 'passed', status});
    await context.close();
  }
  report.outcome = 'passed';
} catch (error) {
  report.outcome = 'failed'; report.error = String(error);
  throw error;
} finally {
  await writeFile(resolve(output, 'report.json'), JSON.stringify(report, null, 2) + '\n');
  await browser?.close(); await new Promise(resolve => server.close(resolve));
}
