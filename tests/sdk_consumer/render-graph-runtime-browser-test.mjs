// Installed-SDK RG3 runtime generations on WebGPU. render_graph_runtime.cpp renders
// two cooked offscreen graphs (opaque static, and masked with per-draw uniform values)
// from their compiled headers, then decodes each graph's WGSL `.lurgrt` generation,
// activates it twice through RenderGraphActivation and compares every exported RGBA8
// byte, read back through the RHI, inside Wasm.
import assert from 'node:assert/strict';
import {readFile, writeFile, mkdir, access} from 'node:fs/promises';
import {createServer} from 'node:http';
import {resolve, sep} from 'node:path';
import {createRequire} from 'node:module';
const require = createRequire(new URL('../../tools/web-browser-tests/package.json', import.meta.url));
const {chromium} = require('playwright');
const root = resolve(process.argv[2]);
const output = resolve(process.argv[3] || 'out/render-graph-runtime-browser');
// render_graph_runtime.cpp activates the generation this many times; a shorter run cannot pass.
const GENERATION_COUNT = 2;
// The opaque graph, then the masked graph with per-draw uniforms; the run ends on the last one.
const LAST_FIXTURE = 1;
await mkdir(output, {recursive:true});
for (const fixture of ['render-graph-runtime', 'render-graph-browser-configurations']) {
  for (const extension of ['html', 'js', 'wasm']) await access(resolve(root, fixture + '.' + extension));
}
const server = createServer(async (request, response) => {
  const pathname = new URL(request.url, 'http://localhost').pathname;
  const path = resolve(root, '.' + pathname);
  if (!path.startsWith(root + sep)) {response.writeHead(403).end(); return;}
  try {
    const bytes = await readFile(path);
    response.writeHead(200, {'Content-Type':path.endsWith('.wasm') ? 'application/wasm' : path.endsWith('.js') ? 'text/javascript' : 'text/html'}).end(bytes);
  }
  catch {response.writeHead(404).end();}
});
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const useHardware = process.env.LUDUS_QA_GPU === 'hardware';
const args = useHardware
  ? ['--enable-unsafe-webgpu', '--no-proxy-server',
     ...(process.platform === 'darwin' ? ['--use-angle=metal'] :
         process.platform === 'linux' ? ['--enable-features=Vulkan,VulkanFromANGLE', '--use-angle=vulkan'] : [])]
  : ['--enable-unsafe-webgpu', '--enable-features=Vulkan', '--use-webgpu-adapter=swiftshader',
     '--use-angle=swiftshader', '--use-vulkan=swiftshader', '--disable-vulkan-surface', '--enable-unsafe-swiftshader'];
const report = {kind:useHardware ? 'hardware requested' : 'Chromium with SwiftShader', args, cases:[], console:[]};
let browser, page;
try {
  browser = await chromium.launch({headless:true, args});
  const pin = JSON.parse(await readFile(new URL('../../config/shader_toolchain.json',import.meta.url))).wgsl_validator;
  assert.equal(browser.version(),pin.chromium_version);
  report.version = browser.version();
  const context = await browser.newContext({viewport:{width:200,height:160},deviceScaleFactor:1});
  page = await context.newPage();
  const errors = [];
  page.on('pageerror', error => errors.push(String(error)));
  page.on('console', message => {
    report.console.push({scenario:'render-graph-runtime-webgpu',type:message.type(),text:message.text()});
    if (message.type() === 'error') errors.push(message.text());
  });
  await page.goto(`http://127.0.0.1:${server.address().port}/render-graph-runtime.html?backend=webgpu`);
  await page.waitForFunction(() => ['passed','failed'].includes(document.querySelector('#status')?.dataset.state),null,{timeout:60000});
  const status = await page.locator('#status').evaluate(node => ({...node.dataset}));
  assert.equal(status.state,'passed',JSON.stringify({status,errors}));
  assert.equal(status.backend,'webgpu',JSON.stringify(status));
  assert.equal(Number(status.generation),GENERATION_COUNT,JSON.stringify(status));
  assert.equal(Number(status.fixture),LAST_FIXTURE,JSON.stringify(status));
  assert.equal(status.mismatches,'0',JSON.stringify(status));
  assert.notEqual(status.center,'0','the compiled graph must draw the triangle');
  assert.deepEqual(errors,[]);
  report.cases.push({scenario:'render-graph-runtime-webgpu',outcome:'passed',fixtures:LAST_FIXTURE + 1,generations:GENERATION_COUNT,mismatches:0,center:Number(status.center)});
  await context.close();
  // Each navigation starts a fresh device. The executable embeds the same cooked graph and
  // leaves both the graph asset's default and the request fixed to Compute.
  const graphAsset = new URL('rg2/browser_fallback/main.lurender.json', import.meta.url);
  const savedGraph = await readFile(graphAsset);
  const worldAsset = new URL('rg2/browser_fallback/panel.world.json', import.meta.url);
  const savedWorld = await readFile(worldAsset);
  const readMaterial = world => {
    const panel = world.entities.find(({id}) => id === 'browser-fallback.panel');
    const {r, g, b} = panel.components.renderable;
    return [r, g, b];
  };
  const baselineMaterial = readMaterial(JSON.parse(savedWorld));
  const packagedApp = await readFile(resolve(root, 'render-graph-browser-configurations.wasm'));
  const launch = async (scenario, {
    backend = 'auto', hideWebGpu = false, hideHdr = false, control = '', material = baselineMaterial, minimumHdr = false,
    reordered = false, enableAnisotropy = false,
  } = {}) => {
    const context = await browser.newContext({viewport:{width:360,height:180},deviceScaleFactor:1});
    await context.addInitScript(({hideWebGpu, hideHdr, material, enableAnisotropy}) => {
      if (hideWebGpu) Object.defineProperty(navigator, 'gpu', {get: () => undefined});
      if (material) globalThis.worldMaterial = material;
      const requestAdapter = globalThis.GPU?.prototype.requestAdapter;
      if (requestAdapter) GPU.prototype.requestAdapter = async function (...arguments_) {
        const adapter = await requestAdapter.apply(this, arguments_);
        if (adapter) {
          const {vendor, architecture, isFallbackAdapter} = adapter.info;
          globalThis.graphAdapter = {vendor, architecture, isFallbackAdapter};
        }
        return adapter;
      };
      const gl = WebGL2RenderingContext.prototype;
      const getExtension = gl.getExtension;
      const shaderSource = gl.shaderSource;
      gl.getExtension = function (name) {
        if (name === 'EXT_color_buffer_float') {
          const debug = getExtension.call(this, 'WEBGL_debug_renderer_info');
          if (debug) globalThis.graphAdapter = this.getParameter(debug.UNMASKED_RENDERER_WEBGL);
          if (enableAnisotropy) globalThis.anisotropyEnabled =
            Boolean(getExtension.call(this, 'EXT_texture_filter_anisotropic'));
          if (hideHdr) return null;
        }
        return getExtension.call(this, name);
      };
      gl.shaderSource = function (shader, source) {
        if (globalThis.breakNextGraphShader) {
          globalThis.breakNextGraphShader = false;
          source += '\ninvalid controlled preparation failure';
        }
        return shaderSource.call(this, shader, source);
      };
    }, {hideWebGpu, hideHdr, material, enableAnisotropy});
    try {
      page = await context.newPage();
      const errors = [];
      page.on('pageerror', error => errors.push(String(error)));
      page.on('console', message => report.console.push({scenario,type:message.type(),text:message.text()}));
      await page.goto(`http://127.0.0.1:${server.address().port}/render-graph-browser-configurations.html?backend=${backend}&control=${control}${reordered ? '&reordered' : ''}`);
      await page.waitForFunction(() => ['passed','failed'].includes(document.querySelector('#status')?.dataset.state), null, {timeout:60000});
      const result = await page.evaluate(() => {
        const node = document.querySelector('#status');
        return { ...node.dataset, message:node.textContent, selections:globalThis.selections,
          preparationFailure:globalThis.preparationFailure, anisotropyEnabled:globalThis.anisotropyEnabled, adapter:globalThis.graphAdapter };
      });
      assert.equal(result.state, 'passed', JSON.stringify({scenario, result, errors}));
      assert.deepEqual(errors, []);
      assert.equal(result.requested, 'Compute');
      assert.match(result.recipe, /^[0-9a-f]{64}$/);
      result.pixel = result.pixel.split(',').map(Number);
      assert.ok(result.pixel[0] > 0 && result.pixel[0] < 255, JSON.stringify({scenario, result}));
      assert.equal(result.pixel[3], 255);
      if (minimumHdr && result.hdr === '0') {
        report.cases.push({scenario, outcome:'skipped', reason:'[capability-unavailable:rgba16float-color-attachment]', ...result});
      } else {
        report.cases.push({scenario, outcome:'passed', ...result});
      }
      return result;
    } catch (error) {
      report.lastStatus = await page.locator('#status').evaluate(node => ({
        text:node.textContent, ...node.dataset, selections:globalThis.selections,
      })).catch(() => null);
      throw error;
    } finally {
      await context.close();
    }
  };
  const originalWebGpu = await launch('compute-explicit-webgpu', {backend:'webgpu'});
  const auto = await launch('same-package-auto-falls-back-without-webgpu', {hideWebGpu:true, hideHdr:true});
  const returned = await launch('same-package-auto-returns-to-webgpu');
  assert.deepEqual([originalWebGpu.effective, auto.effective, returned.effective], ['Compute','Linear8','Compute']);
  assert.deepEqual([originalWebGpu.backend, auto.backend, returned.backend], ['webgpu','webgl2','webgpu']);
  assert.equal(auto.webGpuAttempted, '1');
  assert.deepEqual(originalWebGpu.pixel, [124,156,143,255]);
  assert.deepEqual(returned.pixel, originalWebGpu.pixel);
  assert.equal(returned.recipe, originalWebGpu.recipe);
  assert.deepEqual(auto.selections[0].reasons, ['compute dispatch','writable shader storage','cooked shaders for this backend']);
  assert.equal(auto.selections[0].missingHdr, true);
  assert.equal(auto.compute, '0');
  assert.equal(auto.storage, '0');
  assert.equal(auto.hdr, '0');
  assert.deepEqual(auto.pixel, [64,128,191,255]);
  assert.deepEqual(await readFile(graphAsset), savedGraph);
  assert.deepEqual(await readFile(worldAsset), savedWorld);
  assert.equal(JSON.parse(savedGraph).default, 'Compute');
  assert.deepEqual(await readFile(resolve(root, 'render-graph-browser-configurations.wasm')), packagedApp);
  const explicit = await launch('explicit-webgl2-linear', {backend:'webgl2', hideHdr:true});
  assert.equal(explicit.effective, 'Linear8');
  assert.deepEqual(explicit.pixel, auto.pixel);
  assert.equal(explicit.recipe, auto.recipe);

  const hdr = await launch('explicit-webgl2-hdr-when-available', {backend:'webgl2', minimumHdr:true});
  if (hdr.hdr === '1') {
    assert.equal(hdr.effective, 'Hdr16');
    assert.notEqual(hdr.recipe, auto.recipe);
    assert.deepEqual(hdr.pixel, [137,188,225,255]);
    const reordered = await launch('reordered-with-an-unrelated-capability', {
      backend:'webgl2', reordered:true, enableAnisotropy:true,
    });
    assert.equal(reordered.anisotropyEnabled, true);
    assert.equal(reordered.effective, hdr.effective);
    assert.equal(reordered.recipe, hdr.recipe);
    assert.deepEqual(reordered.pixel, hdr.pixel);
    const reduced = await launch('reordered-package-without-hdr', {backend:'webgl2', reordered:true, hideHdr:true});
    assert.equal(reduced.effective, auto.effective);
    assert.equal(reduced.recipe, auto.recipe);
    assert.deepEqual(reduced.pixel, auto.pixel);
  }

  for (const [control, missingHdr] of [['noRaster',false], ['hdrOnly',true]]) {
    const rejected = await launch('unsupported-' + control + '-retains-frame', {backend:'webgl2', hideHdr:true, control});
    assert.equal(rejected.effective, '');
    assert.equal(rejected.rejectedStage, 'capability admission');
    assert.equal(rejected.selections.at(-1).missingHdr, missingHdr);
    assert.match(rejected.message, /unsupported.*Build a compatible raster configuration or launch on a WebGPU device/);
    assert.deepEqual(rejected.pixel, auto.pixel);
  }
  const repaired = await launch('selected-raster-preparation-fails-and-is-repaired', {
    backend:'webgl2', hideHdr:true, control:'broken',
  });
  assert.deepEqual(repaired.selections.map(selection => selection.effective), ['Linear8','Linear8','Linear8']);
  assert.equal(repaired.preparationFailure.effective, 'Linear8');
  assert.match(repaired.preparationFailure.stage, /setup|pipeline preparation/);
  assert.match(repaired.preparationFailure.message, /Fix the shader errors and rebuild Linear8/);
  assert.deepEqual(repaired.pixel, auto.pixel);

  const editedWorld = JSON.parse(savedWorld);
  const renderable = editedWorld.entities[0].components.renderable;
  Object.assign(renderable, {r:0.5, g:0.25});
  const editedWorldPath = resolve(output, 'edited-panel.world.json');
  await writeFile(editedWorldPath, JSON.stringify(editedWorld, null, 2) + '\n');
  const material = readMaterial(JSON.parse(await readFile(editedWorldPath)));
  const updatedCompute = await launch('material-revision-webgpu', {backend:'webgpu', material});
  const updatedRaster = await launch('material-revision-webgl2', {hideWebGpu:true, hideHdr:true, material});
  assert.equal(updatedCompute.effective,'Compute');
  assert.equal(updatedRaster.effective,'Linear8');
  assert.equal(updatedCompute.recipe, originalWebGpu.recipe);
  assert.equal(updatedRaster.recipe, auto.recipe);
  assert.deepEqual(updatedRaster.pixel, [128,64,191,255]);
  assert.deepEqual(updatedCompute.pixel.slice(0,3),
    [originalWebGpu.pixel[1], originalWebGpu.pixel[0], originalWebGpu.pixel[2]]);
  report.outcome = 'passed';
} catch (error) {
  report.outcome='failed'; report.error=String(error);
  report.lastStatus ??= page ? await page.locator('#status').evaluate(node => ({text:node.textContent,...node.dataset})).catch(() => null) : null;
  // The page reports its step, capture sub-step and last RasterStatus; show them beside a timeout.
  console.error('Last fixture status:', JSON.stringify(report.lastStatus));
  throw error;
} finally {
  await writeFile(resolve(output,'report.json'),JSON.stringify(report,null,2)+'\n');
  await browser?.close(); await new Promise(resolve => server.close(resolve));
}
