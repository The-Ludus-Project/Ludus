// Test-only acceptance for the actual Qt/Wasm editor and engine WebGPU/WebGL 2 renderer.
import assert from 'node:assert/strict';
import {createServer} from 'node:http';
import {mkdir, readFile, writeFile} from 'node:fs/promises';
import {resolve, sep} from 'node:path';
import {chromium} from 'playwright';
import {PNG} from 'pngjs';
import {qualifyImportFrames} from './editor_import_frames.mjs';
import {measureWebGlState} from './editor_webgl_state.mjs';
import {qualifyWorldEdits} from './editor_world_edit.mjs';
import {qualifyAuthoredGraph} from './editor_authored_graph.mjs';

const commandLine = process.argv.slice(2);
const shouldMeasureState = commandLine.includes('--webgl-state');
const shouldTestAuthoredGraph = commandLine.includes('--authored-graph');
const shouldTestOnlyImportFrames = commandLine.includes('--import-frames');
const [editorPath, outputPath, sdkPath] = commandLine.filter(argument => !argument.startsWith('--'));
assert.ok(!shouldTestAuthoredGraph || sdkPath, '--authored-graph needs the installed browser SDK prefix');
const root = resolve(editorPath || '../../out/editor-pages');
const defaultOutput = shouldMeasureState ? '../../out/webgl-state-qa' : '../../out/editor-viewport-qa';
const output = resolve(outputPath || defaultOutput);
await mkdir(output, {recursive: true});
const launchArgs = process.env.LUDUS_QA_GPU === 'hardware'
  ? ['--enable-unsafe-webgpu', '--no-proxy-server',
     ...(process.platform === 'darwin' ? ['--use-angle=metal'] :
         shouldTestAuthoredGraph && process.platform === 'linux'
           ? ['--enable-features=Vulkan,VulkanFromANGLE', '--use-angle=vulkan'] : [])]
  : ['--enable-unsafe-webgpu', '--enable-features=Vulkan', '--use-webgpu-adapter=swiftshader',
    '--use-angle=swiftshader', '--use-vulkan=swiftshader', '--disable-vulkan-surface', '--enable-unsafe-swiftshader'];
const report = {kind: process.env.LUDUS_QA_GPU || 'software-GPU', launchArgs, cases: [], errors: []};
// The imported start camera sees the triangle's +Z front face; PBRT cameras are now honored.
const source = Buffer.from(`LookAt 0 0 4 0 0 0 0 1 0
Camera "perspective" "float fov" [45]
WorldBegin
LightSource "infinite" "rgb L" [0.2 0.2 0.2]
LightSource "distant" "point3 from" [0 2 2] "point3 to" [0 0 0] "rgb L" [2 2 2]
Material "diffuse" "rgb reflectance" [0.8 0.15 0.05]
Shape "trianglemesh" "point3 P" [-1 -1 0 1 -1 0 0 1 0] "integer indices" [0 1 2]
WorldEnd
`);
const server = createServer(async (request, response) => {
  const pathname = new URL(request.url, 'http://localhost').pathname;
  const file = resolve(root, '.' + (pathname.endsWith('/') ? pathname + 'index.html' : pathname));
  if (!file.startsWith(root + sep)) { response.writeHead(403).end(); return; }
  try {
    const bytes = await readFile(file);
    const type = file.endsWith('.wasm') ? 'application/wasm' : file.endsWith('.js') ? 'text/javascript'
      : file.endsWith('.css') ? 'text/css' : file.endsWith('.png') ? 'image/png' : 'text/html';
    response.writeHead(200, {'Content-Type': type, 'Cache-Control': 'no-store'}).end(bytes);
  } catch { response.writeHead(404).end(); }
});
await new Promise(done => server.listen(0, '127.0.0.1', done));
const headless = process.env.LUDUS_QA_HEADED !== '1';
const browser = await chromium.launch({executablePath: process.env.LUDUS_QA_BROWSER || undefined, args: launchArgs, headless});
report.headless = headless;
report.browser = browser.version();
const base = `http://127.0.0.1:${server.address().port}`;
const canvas = page => page.locator('.ludus-gpu-viewport').last();
const frames = page => canvas(page).getAttribute('data-frames').then(Number);
// The World tab follows Project Settings. Nothing docks left of the documents by default (#3647), so the tab spans
// about x 175-262 named World and 176-335 named gpu.world.json; x 212 stays inside both.
const WORLD_TAB = {x: 212, y: 195};
// Project Settings, the first tab, spans about x 16-150.
const PROJECT_SETTINGS_TAB = {x: 80, y: 195};
// New World, Open World and Import scene share the World menu in the World header (#3652). The header is right-aligned
// after the breadcrumb, so the menu sits beside Viewport and Map while no import report or Play This World is shown.
const WORLD_MENU = {x: 927, y: 294};
async function click(page, x, y) {
  // Qt/Wasm processes hover and button events on separate event-loop turns.
  await page.mouse.move(x, y);
  await page.waitForTimeout(100);
  await page.mouse.click(x, y, {delay: 50});
  // Qt consumes input and relayouts its canvas on the event-loop/animation turn.
  await page.waitForTimeout(200);
}
async function open(page, query = '', {beforeNewWorld, shouldCreateWorld = true} = {}) {
  page.on('pageerror', error => report.errors.push(error.message));
  await page.goto(base + '/' + query, {waitUntil: 'domcontentloaded'});
  await page.waitForFunction(() => document.body.dataset.editorState === 'ready', null, {timeout: 60000});
  // A fresh profile has no stored keymap, so the editor first asks for one in a modal
  // window. Its title is DOM text; Enter accepts the default Ludus keymap.
  const keymapChooser = page.getByText('Choose a keymap', {exact: true});
  await keymapChooser.waitFor({timeout: 30000});
  await page.keyboard.press('Enter', {delay: 50});
  await keymapChooser.waitFor({state: 'hidden', timeout: 10000});
  await beforeNewWorld?.();
  if (!shouldCreateWorld) return;
  // Fixed desktop acceptance geometry. Qt controls are canvas-drawn, without DOM locators.
  await click(page, WORLD_TAB.x, WORLD_TAB.y);
  await click(page, WORLD_MENU.x, WORLD_MENU.y);
  await click(page, 968, 321); // New World…, the World menu's first item.
  // The World belongs in the mounted project. A native browser Save picker cannot select that path.
  const worldPicker = page.getByText('New World', {exact: true});
  await worldPicker.waitFor({timeout: 10000});
  await click(page, 680, 666); // Save dialog filename.
  await page.keyboard.type('gpu.world.json');
  await page.keyboard.press('Enter', {delay: 50});
  await worldPicker.waitFor({state: 'hidden', timeout: 10000});
}
// The Import report button appears after an import and moves the World menu, with its popups, to the left.
const IMPORT_REPORT_WIDTH = 154;
async function previewScene(page, scene, {hasImportReport = false} = {}) {
  const shift = hasImportReport ? IMPORT_REPORT_WIDTH : 0;
  await click(page, WORLD_MENU.x - shift, WORLD_MENU.y);
  await click(page, 972 - shift, 378); // Import scene…, the World menu's third item, opens its sources to the right.
  await page.screenshot({path: resolve(output, 'import-menu.png')});
  const chooser = page.waitForEvent('filechooser', {timeout: 10000});
  await click(page, 1188 - shift, 405); // Scene files or .zip…
  await (await chooser).setFiles({name: 'scene.pbrt', mimeType: 'text/plain', buffer: scene});
  await page.waitForTimeout(500);
  await page.screenshot({path: resolve(output, 'import-preview.png')});
}
async function startPreviewedImport(page) {
  // Import previewed scene: actual SceneCook + MEMFS publication. The World header is one row again, so the import
  // plan's buttons sit directly under it; 432 would now press Discard preview.
  await click(page, 1020, 399);
}
async function importScene(page, scene = source) {
  await previewScene(page, scene);
  await startPreviewedImport(page);
}
async function selectShading(page, mode) {
  const rectangle = await canvas(page).boundingBox();
  await click(page, rectangle.x + 100, rectangle.y - 28);
  // The popup can open above or below the toolbar. Choose its stable enum order through the keyboard.
  const selectedIndex = ['solid', 'albedo', 'lit'].indexOf(mode);
  assert.ok(selectedIndex >= 0);
  for (const key of ['Home', ...Array(selectedIndex).fill('ArrowDown'), 'Enter']) {
    await page.keyboard.press(key, {delay: 50});
    await page.waitForTimeout(100);
  }
}
async function rendered(page, previous = 0, isRecovering = false) {
  await page.waitForFunction(({count, isRecovering}) => {
    const surface = [...document.querySelectorAll('.ludus-gpu-viewport')].at(-1);
    return (!isRecovering && document.querySelector('#screen').dataset.viewportError) ||
      (surface?.style.display === 'block' && Number(surface.dataset.frames) > count + 2);
  }, {count: previous, isRecovering}, {timeout: 30000});
  report.gpuDiagnostics = await page.evaluate(() => globalThis.qaGpuErrors || []);
  assert.equal(await page.locator('#screen').getAttribute('data-viewport-error'), '');
  await page.evaluate(() => new Promise(done => requestAnimationFrame(() => requestAnimationFrame(done))));
}
function isNeutral(pixel) {
  return Math.min(...pixel) > 32 && Math.max(...pixel) - Math.min(...pixel) <= 2;
}
function isWarm(pixel) {
  return pixel[0] > pixel[1] + 30 && pixel[0] > pixel[2] + 30;
}
// Nothing blocks the fixture's directional light, so every row of its flat triangle has one color. A shadow map
// that stores its depth slope in the wrong direction shadows the triangle in horizontal bands (#4407).
function assertEvenlyLit(image, reference, api) {
  assert.ok(image.rowSpread <= 2, `${api} Lit must not shadow itself: rows differ by ${image.rowSpread} of 255`);
  assert.ok(image.geometry.every((value, index) => Math.abs(value - reference.geometry[index]) <= 2),
    `${api} Lit color ${image.geometry} must match WebGPU's ${reference.geometry}`);
}
async function shot(page, name) {
  const box = await canvas(page).boundingBox();
  assert.ok(box && box.width > 1 && box.height > 1);
  const bytes = await page.screenshot({clip: box});
  await writeFile(resolve(output, name + '.png'), bytes);
  const image = PNG.sync.read(bytes);
  let lit = 0, warm = 0;
  for (let offset = 0; offset < image.data.length; offset += 4) {
    const [red, green, blue] = image.data.subarray(offset, offset + 3);
    if (Math.max(red, green, blue) > 32) ++lit;
    if (red > green + 30 && red > blue + 30) ++warm;
  }
  const center = (Math.floor(image.height / 2) * image.width + Math.floor(image.width / 2)) * 4;
  // The World axes cross the exact center and remain colored in Solid mode.
  // Sample a small fixture-triangle interior patch away from those thin lines.
  const geometryPatch = [];
  const sampleX = Math.floor(image.width / 2) + 10;
  const sampleY = Math.floor(image.height / 2) - 10;
  for (let y = -2; y <= 2; ++y) for (let x = -2; x <= 2; ++x) {
    const offset = ((sampleY + y) * image.width + sampleX + x) * 4;
    geometryPatch.push([...image.data.subarray(offset, offset + 3)]);
  }
  const geometry = [0, 1, 2].map(channel => geometryPatch.map(pixel => pixel[channel])
    .sort((a, b) => a - b)[Math.floor(geometryPatch.length / 2)]);
  // The largest channel difference down the triangle, in rows above the World axes and the viewport's status text.
  const columnRows = Array.from({length: 40}, (_, row) => {
    const offset = ((Math.floor(image.height / 2) - 50 + row) * image.width + sampleX) * 4;
    return image.data.subarray(offset, offset + 3);
  });
  const rowSpread = Math.max(...[0, 1, 2].map(channel => {
    const values = columnRows.map(pixel => pixel[channel]);
    return Math.max(...values) - Math.min(...values);
  }));
  report.geometrySamples ??= {};
  report.geometrySamples[name] = geometry;
  report.rowSpreads ??= {};
  report.rowSpreads[name] = rowSpread;
  return {bytes, lit, warm, geometry, rowSpread, center: [...image.data.subarray(center, center + 3)],
    width: image.width, height: image.height};
}
async function waitForPixels(page, name, predicate) {
  const deadline = Date.now() + 30000;
  let captured;
  do {
    captured = await shot(page, name);
    if (predicate(captured)) return captured;
    await page.waitForTimeout(100);
  } while (Date.now() < deadline);
  assert.fail(`Expected ${name} GPU pixels; last geometry sample ${captured.geometry}`);
}
let activePage;
async function qualifyViewport() {
  const page = await browser.newPage({viewport: {width: 1440, height: 1000}});
  activePage = page;
  await page.addInitScript(() => {
    globalThis.qaGpuErrors = [];
    const create = GPUDevice.prototype.createRenderPipelineAsync;
    GPUDevice.prototype.createRenderPipelineAsync = function (...parameters) {
      if (globalThis.qaRejectNextPipeline) {
        globalThis.qaRejectNextPipeline = false;
        return Promise.reject(new GPUPipelineError('QA rejected candidate pipeline', {reason: 'validation'}));
      }
      const begin = () => create.apply(this, parameters).catch(error => {
        globalThis.qaGpuErrors.push(error.message); throw error;
      });
      if (globalThis.qaDelayNextPipeline) {
        globalThis.qaDelayNextPipeline = false;
        // Hold preparation until the retained pixels have been inspected, independent of host speed.
        return new Promise(done => { globalThis.qaReleasePipeline = done; }).then(begin);
      }
      return begin();
    };
    const pop = GPUDevice.prototype.popErrorScope;
    GPUDevice.prototype.popErrorScope = function () {
      return pop.call(this).then(error => { if (error) globalThis.qaGpuErrors.push(error.message); return error; });
    };
    const request = GPUAdapter.prototype.requestDevice;
    GPUAdapter.prototype.requestDevice = function (...parameters) {
      const info = this.info;
      globalThis.qaViewportAdapter = {vendor: info.vendor, architecture: info.architecture,
        device: info.device, description: info.description};
      return request.apply(this, parameters).then(device => { globalThis.qaViewportDevice = device; return device; });
    };
  });
  await open(page);
  await page.screenshot({path: resolve(output, 'world-opened.png')});
  await importScene(page);
  await rendered(page);
  report.adapter = await page.evaluate(() => globalThis.qaViewportAdapter);
  const first = await waitForPixels(page, 'solid', image => image.lit > 100 && isNeutral(image.geometry));
  assert.ok(first.lit > 100 && isNeutral(first.geometry), 'Imported geometry must have visible neutral Solid pixels');
  report.cases.push('PBRT import, immutable MEMFS publication and visible GPU Solid pixels');
  const beforeZoom = await frames(page);
  const box = await canvas(page).boundingBox();
  await page.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
  await page.mouse.wheel(0, -160);
  await rendered(page, beforeZoom);
  const zoomed = await shot(page, 'zoom');
  assert.notDeepEqual(zoomed.bytes, first.bytes, 'Navigation must change actual GPU pixels');
  const beforeOrbit = await frames(page);
  await page.keyboard.down('Alt');
  await page.mouse.down();
  await page.mouse.move(box.x + box.width / 2 + 45, box.y + box.height / 2 + 10, {steps: 5});
  await page.mouse.up();
  await page.keyboard.up('Alt');
  await rendered(page, beforeOrbit);
  assert.notDeepEqual((await shot(page, 'orbit')).bytes, zoomed.bytes);
  report.cases.push('Qt wheel and orbit input reaches the GPU camera');
  // An imported camera carries orientation, not a geometry-centered orbit pivot.
  // Reframe after testing navigation before sampling a fixed triangle-interior patch.
  const beforeFrameAll = await frames(page);
  await page.keyboard.press('Home', {delay: 50}); // Frame All in the focused viewport.
  await rendered(page, beforeFrameAll);
  assert.ok(isNeutral((await shot(page, 'framed-solid')).geometry));
  for (const mode of ['albedo', 'lit']) {
    const previous = await frames(page);
    await selectShading(page, mode);
    await page.screenshot({path: resolve(output, mode + '-selected.png')});
    await rendered(page, previous);
    const shaded = await waitForPixels(page, mode, image => image.warm > 50 && isWarm(image.geometry));
    assert.ok(shaded.warm > 50 && isWarm(shaded.geometry), 'Authored material color must reach the geometry pixels');
  }
  report.cases.push('Albedo and authored Lit material replacement with directional shadow preparation');
  const accepted = await shot(page, 'accepted-lit');
  const previous = await frames(page);
  await page.evaluate(() => { globalThis.qaDelayNextPipeline = true; });
  await selectShading(page, 'solid');
  await page.waitForFunction(() => typeof globalThis.qaReleasePipeline === 'function');
  assert.deepEqual((await shot(page, 'pending')).bytes, accepted.bytes,
    'Pending preparation must retain the last GPU image');
  await page.evaluate(() => { globalThis.qaReleasePipeline(); delete globalThis.qaReleasePipeline; });
  await rendered(page, previous);
  const solid = await waitForPixels(page, 'published-solid', image => image.lit > 100 && isNeutral(image.geometry));
  assert.ok(solid.lit > 100 && isNeutral(solid.geometry));
  await page.evaluate(() => { globalThis.qaRejectNextPipeline = true; });
  await selectShading(page, 'albedo');
  await page.waitForFunction(() => document.querySelector('#screen').dataset.viewportError, null, {timeout: 10000});
  const retained = await shot(page, 'rejected');
  assert.ok(retained.lit > 50);
  assert.ok(retained.geometry.every((value, index) => Math.abs(value - solid.geometry[index]) <= 2),
    'A rejected candidate must retain the previous GPU image');
  const beforeRecovery = await frames(page);
  await page.evaluate(() => { globalThis.qaGpuErrors = []; });
  await selectShading(page, 'lit');
  await rendered(page, beforeRecovery, true);
  const recovered = await waitForPixels(page, 'recovered-lit', image => image.warm > 50 && isWarm(image.geometry));
  assert.ok(recovered.warm > 50 && isWarm(recovered.geometry));
  assertEvenlyLit(recovered, recovered, 'WebGPU');
  report.cases.push('Synthetic delayed/rejected preparation retains prior pixels, then successfully publishes recovery');
  await click(page, PROJECT_SETTINGS_TAB.x, PROJECT_SETTINGS_TAB.y);
  await page.waitForTimeout(200);
  assert.equal(await canvas(page).evaluate(node => node.style.display), 'none');
  const hidden = await frames(page);
  await page.waitForTimeout(250);
  assert.equal(await frames(page), hidden, 'Hidden viewports must stop repeated GPU submissions');
  await click(page, WORLD_TAB.x, WORLD_TAB.y);
  await rendered(page, hidden);
  const beforeResize = await frames(page);
  await page.setViewportSize({width: 1200, height: 900});
  await rendered(page, beforeResize);
  const resized = await waitForPixels(page, 'resized', image => image.lit > 50 && isWarm(image.geometry));
  assert.notEqual(resized.width, first.width);
  assert.ok(resized.lit > 50 && isWarm(resized.geometry));
  report.cases.push('Tab visibility, resumed presentation and resized GPU pixels');
  await page.evaluate(() => globalThis.qaViewportDevice.destroy());
  await page.waitForFunction(() => document.querySelector('#screen').dataset.viewportError, null, {timeout: 10000});
  assert.equal(await page.locator('body').getAttribute('data-editor-state'), 'ready');
  report.cases.push('Actual GPU device destruction reports a viewport failure while editor stays available');
  await page.close();
  // Without WebGPU the viewport starts WebGL 2 on a fresh canvas: same shaders as GLSL ES, shadows included.
  const fallback = await browser.newPage({viewport: {width: 1440, height: 1000}});
  activePage = fallback;
  await fallback.addInitScript(() => Object.defineProperty(navigator, 'gpu', {value: undefined}));
  await open(fallback);
  await importScene(fallback);
  await rendered(fallback);
  assert.equal(await canvas(fallback).getAttribute('data-api'), 'webgl2');
  const fallbackSolid = await waitForPixels(fallback, 'webgl2-solid',
    image => image.lit > 100 && isNeutral(image.geometry));
  assert.ok(fallbackSolid.lit > 100 && isNeutral(fallbackSolid.geometry));
  const beforeFallbackLit = await frames(fallback);
  await selectShading(fallback, 'lit');
  await rendered(fallback, beforeFallbackLit);
  const fallbackLit = await waitForPixels(fallback, 'webgl2-lit', image => image.warm > 50 && isWarm(image.geometry));
  assert.ok(fallbackLit.warm > 50 && isWarm(fallbackLit.geometry), 'WebGL 2 Lit must shade the authored material');
  assertEvenlyLit(fallbackLit, recovered, 'WebGL 2');
  report.cases.push('Missing WebGPU falls back to WebGL 2 with Solid and shadowed Lit pixels');
  report.cases.push('A flat surface facing a directional light has no self-shadowing on WebGL 2 and matches WebGPU');
  await fallback.close();
  // WebGPU without an adapter fails asynchronously, after the device was admitted; the import must keep
  // waiting for the WebGL 2 retry rather than read the stopped WebGPU device as a stopped viewport.
  const adapterless = await browser.newPage({viewport: {width: 1440, height: 1000}});
  activePage = adapterless;
  await adapterless.addInitScript(() => {
    if (globalThis.GPU) GPU.prototype.requestAdapter = async () => null;
  });
  await open(adapterless);
  await importScene(adapterless);
  await rendered(adapterless);
  assert.equal(await canvas(adapterless).getAttribute('data-api'), 'webgl2');
  report.cases.push('An asynchronous WebGPU adapter failure falls back to WebGL 2 and the import publishes');
  await adapterless.close();
  // The page address can force WebGL 2 even where WebGPU works. Two device pixels per CSS pixel make the
  // viewport larger than the 1024-pixel output limit: the bounded image must still fill the whole canvas.
  const forced = await browser.newPage({viewport: {width: 1440, height: 1000}, deviceScaleFactor: 2});
  activePage = forced;
  await open(forced, '?viewport-backend=webgl2');
  await importScene(forced);
  await rendered(forced);
  assert.equal(await canvas(forced).getAttribute('data-api'), 'webgl2');
  assert.ok(isNeutral((await waitForPixels(forced, 'forced-webgl2-solid',
    image => image.lit > 100 && isNeutral(image.geometry))).geometry));
  report.forcedDrawable = await canvas(forced).evaluate(({width, height}) => ({width, height}));
  assert.equal(Math.max(report.forcedDrawable.width, report.forcedDrawable.height), 1024);
  report.cases.push('viewport-backend=webgl2 forces the WebGL 2 viewport, filled at two device pixels per CSS pixel');
  await forced.close();
  // With neither API the viewport names both and the editor stays usable; no CPU rendering fallback.
  const unavailable = await browser.newPage({viewport: {width: 1440, height: 1000}});
  activePage = unavailable;
  await unavailable.addInitScript(() => {
    Object.defineProperty(navigator, 'gpu', {value: undefined});
    const getContext = HTMLCanvasElement.prototype.getContext;
    HTMLCanvasElement.prototype.getContext = function (type, ...rest) {
      return this.id.startsWith('ludus-gpu-viewport') && /webgl/.test(type) ? null : getContext.call(this, type, ...rest);
    };
  });
  await open(unavailable);
  await importScene(unavailable);
  await unavailable.waitForFunction(() => document.querySelector('#screen').dataset.viewportError, null, {timeout: 10000});
  const unavailableError = await unavailable.locator('#screen').getAttribute('data-viewport-error');
  assert.match(unavailableError, /WebGPU/);
  assert.match(unavailableError, /WebGL 2/);
  // The import the user started fails in its own surface with that cause and next step, not only
  // "Previous scene and level retained."
  await unavailable.waitForFunction(() => /^Scene import failed: \S/.test(
    document.querySelector('#screen').dataset.viewportPrompt || ''), null, {timeout: 10000});
  const importFailure = await unavailable.locator('#screen').getAttribute('data-viewport-prompt');
  assert.ok(importFailure.startsWith('Scene import failed: ' + unavailableError), importFailure);
  assert.match(importFailure, /hardware acceleration/);
  assert.match(importFailure, /Previous scene and level retained\.$/);
  assert.equal(await unavailable.locator('body').getAttribute('data-editor-state'), 'ready');
  await unavailable.screenshot({path: resolve(output, 'unavailable.png')});
  report.cases.push('Missing WebGPU and WebGL 2 report both causes, also in the import failure, without a CPU rendering fallback');
  await qualifyImportFrames({browser, canvas, frames, importScene, open, output, previewScene, rendered,
    startPreviewedImport, report});
  await qualifyWorldEdits({browser, canvas, click, importScene, open, rendered, output, report});
}

try {
  if (shouldTestAuthoredGraph) {
    await qualifyAuthoredGraph({browser, click, open, output, report, sdk: resolve(sdkPath)});
  } else if (shouldTestOnlyImportFrames) {
    await qualifyImportFrames({browser, canvas, frames, importScene, open, output, previewScene, rendered,
      startPreviewedImport, report});
  } else if (shouldMeasureState) {
    await measureWebGlState({browser, base, canvas, click, importScene, open, rendered, root, output, report});
  } else {
    await qualifyViewport();
  }
  assert.deepEqual(report.errors, []);
  report.passed = true;
} catch (error) {
  report.failure = String(error);
  if (activePage && !activePage.isClosed())
    await activePage.screenshot({path: resolve(output, 'failure.png')});
  throw error;
} finally {
  await writeFile(resolve(output, 'report.json'), JSON.stringify(report, null, 2) + '\n');
  await browser.close();
  await new Promise(done => server.close(done));
}
console.log(JSON.stringify(report, null, 2));
