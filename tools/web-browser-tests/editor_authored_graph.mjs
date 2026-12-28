// Exercise a cooked authored graph using the real Qt/Wasm World inspector and folder saves.
import assert from 'node:assert/strict';
import {execFile} from 'node:child_process';
import {mkdir, readFile, writeFile} from 'node:fs/promises';
import {resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {promisify} from 'node:util';
import {exposeEditor, openProject, readControlPoint, waitForSavedWorld, worldFile} from './editor_world_edit.mjs';

const repo = fileURLToPath(new URL('../../', import.meta.url));
const fixture = resolve(repo, 'tests/sdk_consumer/rg2/browser_fallback');
const names = ['Compute', 'Hdr16', 'Linear8'];
const packagePath = name => 'graphs/' + name + '.lurgrt';
const asset = (name, encoding = null) => readFile(resolve(repo, 'apps/editor/resources/world', name), encoding);

async function cook(sdk, output) {
  const tools = resolve(repo, 'out/shader-tools');
  const helper = resolve(sdk, 'lib/cmake/Ludus');
  await mkdir(resolve(output, 'graphs'), {recursive: true});
  const args = [resolve(helper, 'render_graph/build.py'), '--root', fixture,
    '--manifest', resolve(fixture, 'main.lushader.json'), '--output', resolve(output, 'build'),
    '--header', resolve(output, 'portable_graph.h'), '--name', 'portable_graph',
    '--configuration', names[0], '--runtime-package', resolve(output, packagePath(names[0])),
    '--helper', resolve(helper, 'shaders'), '--compiler', resolve(tools, 'slang/bin/slangc'),
    '--validator', resolve(tools, 'spirv-tools/usr/bin/spirv-val'),
    '--spirv-cross', resolve(tools, 'spirv-cross/bin/spirv-cross'),
    '--luslc', resolve(sdk, 'bin/luslc'), '--lusl-style', 'strict'];
  for (const name of names.slice(1)) args.push('--runtime-fallback', name, resolve(output, packagePath(name)));
  await promisify(execFile)('python3', args, {maxBuffer: 8 * 1024 * 1024});
  return Object.fromEntries(await Promise.all(names.map(async name => [
    packagePath(name), (await readFile(resolve(output, packagePath(name)))).toString('base64'),
  ])));
}

async function seedFolder(page, world, packages, choices) {
  const binding = JSON.parse(await asset('render.preview.json', 'utf8'));
  binding.meshes = [{id: 'mesh.panel', path: 'authoring/panel.mesh.json'}];
  binding.browserGraph = choices.map(name => ({name, package: packagePath(name)}));
  const schema = JSON.parse(await asset('world.schema.json', 'utf8'));
  schema.assets = [{id: 'mesh.panel', label: 'Panel mesh', kind: 'mesh'}];
  // The Editor adds components such as analyticSurface to its bundled schema in memory, so this project's edited
  // copy does not declare them. Keep only the roles it can bind, as RenderScene::Load does for a copied schema.
  const declared = new Set(schema.components.map(component => component.id));
  for (const [role, value] of Object.entries(binding)) {
    if (value?.component && !declared.has(value.component)) delete binding[role];
  }
  const files = {
    ...packages,
    [worldFile]: Buffer.from(world).toString('base64'),
    'authoring/panel.mesh.json': (await asset('cube.mesh.json')).toString('base64'),
    'authoring/render.preview.json': Buffer.from(JSON.stringify(binding)).toString('base64'),
    'authoring/world.schema.json': Buffer.from(JSON.stringify(schema)).toString('base64'),
  };
  await page.evaluate(async files => {
    for (const [name, base64] of Object.entries(files)) {
      const parts = name.split('/');
      const filename = parts.pop();
      let folder = window.qaWorld.folder;
      for (const part of parts) folder = await folder.getDirectoryHandle(part, {create: true});
      const file = await folder.getFileHandle(filename, {create: true});
      const writable = await file.createWritable();
      await writable.write(Uint8Array.from(atob(base64), value => value.charCodeAt(0)));
      await writable.close();
    }
  }, files);
}

async function sample(page, scenario, output, statusPattern, shouldShowImage = true) {
  const status = page.locator('.ludus-render-graph-status:visible').last();
  await status.waitFor({timeout: 60000});
  await page.waitForFunction(({source, flags}) => [...document.querySelectorAll('.ludus-render-graph-status')]
    .some(node => node.getBoundingClientRect().width > 0 && new RegExp(source, flags).test(node.textContent)),
  {source: statusPattern.source, flags: statusPattern.flags}, {timeout: 60000});
  let pixel = null;
  if (shouldShowImage) {
    const image = page.locator('.ludus-render-graph-image:visible').last();
    await image.waitFor({timeout: 60000});
    pixel = await image.evaluate(canvas => Array.from(canvas.getContext('2d')
      .getImageData(Math.floor(canvas.width / 2), Math.floor(canvas.height / 2), 1, 1).data));
  }
  const message = await status.textContent();
  const backend = await page.locator('.ludus-gpu-viewport').last().getAttribute('data-api');
  const adapter = await page.evaluate(() => window.qaGraphAdapter ?? null);
  await page.screenshot({path: resolve(output, scenario + '.png')});
  return {scenario, backend, adapter, message, pixel};
}

export async function qualifyAuthoredGraph({browser, click, open, output, report, sdk}) {
  const world = await readFile(resolve(fixture, 'panel.world.json'), 'utf8');
  const graph = await readFile(resolve(fixture, 'main.lurender.json'));
  const baselinePackages = await cook(sdk, resolve(output, 'original'));
  const samples = [];
  report.authoredGraph = samples;

  async function launch(label, worldBytes, packages, {backend = 'auto', choices = names, shouldEdit = false} = {}) {
    const context = await browser.newContext({viewport: {width: 1440, height: 1000}});
    const page = await context.newPage();
    try {
      await exposeEditor(page);
      await page.addInitScript(({backend}) => {
        if (backend === 'auto') Object.defineProperty(navigator, 'gpu', {value: undefined});
        const requestAdapter = globalThis.GPU?.prototype.requestAdapter;
        if (requestAdapter) GPU.prototype.requestAdapter = async function (...parameters) {
          const adapter = await requestAdapter.apply(this, parameters);
          if (adapter) {
            const {vendor, architecture, isFallbackAdapter} = adapter.info;
            window.qaGraphAdapter = {vendor, architecture, isFallbackAdapter};
          }
          return adapter;
        };
        if (backend !== 'webgpu') {
          const getExtension = WebGL2RenderingContext.prototype.getExtension;
          WebGL2RenderingContext.prototype.getExtension = function (name) {
            if (name === 'EXT_color_buffer_float' && this.canvas.classList.contains('ludus-gpu-viewport')) {
              const debug = getExtension.call(this, 'WEBGL_debug_renderer_info');
              if (debug) window.qaGraphAdapter = this.getParameter(debug.UNMASKED_RENDERER_WEBGL);
            }
            return name === 'EXT_color_buffer_float' ? null : getExtension.call(this, name);
          };
        }
        addEventListener('DOMContentLoaded', () => {
          const screen = document.querySelector('#screen');
          if (screen) screen.dataset.measureWorldEdits = 'true';
        });
      }, {backend});
      await open(page, '?viewport-backend=' + backend, {shouldCreateWorld: false});
      const folderName = 'Authored graph ' + label;
      await openProject(page, folderName, true);
      await seedFolder(page, worldBytes, packages, choices);
      await click(page, 54, 157); // Open Project through the browser folder picker.
      await page.waitForFunction(path => window.qaEditor?.FS?.analyzePath(path).exists,
        '/browser-folders/1/' + folderName + '/' + worldFile);
      // Project Explorer docks in the bottom panel (#3647), collapsed in a window under 1300 pixels
      // tall. View > Project Explorer opens it; the Worlds group follows the project and Project
      // Settings, 531 pixels lower than in the old left dock.
      await click(page, 119, 124); // View menu.
      await click(page, 185, 150); // Project Explorer, its first item.
      await click(page, 100, 832); // Select the Worlds group.
      await page.keyboard.press('ArrowRight'); // Expand it if the project restored it collapsed.
      await page.mouse.dblclick(101, 854, {delay: 50});
      const isCompute = backend === 'webgpu';
      const isUnsupported = choices.length === 1 && !isCompute;
      const expected = isUnsupported ? /Effective none.*No compatible authored configuration.*Cook a compatible raster fallback/
        : isCompute ? /Requested Compute · Effective Compute$/
          : /Requested Compute · Effective Linear8.*writable shader storage.*RGBA16F color attachments/;
      const captured = await sample(page, label, output, expected, !isUnsupported);
      assert.equal(captured.backend, isCompute ? 'webgpu' : 'webgl2');
      if (process.env.LUDUS_QA_GPU === 'hardware') {
        if (isCompute) assert.equal(captured.adapter?.isFallbackAdapter, false);
        else assert.match(captured.adapter, /^(?!.*(?:SwiftShader|llvmpipe|software)).+$/i);
      }
      samples.push(captured);
      if (!shouldEdit) return {...captured, saved: worldBytes};

      // The World hierarchy is the World document's left column (about x 25-270) now that nothing docks left of
      // the documents; its first row sits under the viewport toolbar.
      await click(page, 140, 368); // Select the fixture's renderable in the World hierarchy.
      // The schema's transform fields precede the renderable's tint in the scrollable inspector.
      await page.mouse.move(1320, 620);
      for (let attempt = 0; attempt < 8; ++attempt) {
        if (await page.locator('#screen').getAttribute('data-world-tint-red-point')) break;
        await page.mouse.wheel(0, 220);
        await page.waitForTimeout(100);
      }
      const red = await readControlPoint(page, 'worldTintRedPoint');
      await click(page, red.x, red.y);
      await page.keyboard.press('Home');
      await page.keyboard.press('Shift+End');
      await page.keyboard.type('0.5');
      const apply = await readControlPoint(page, 'worldApplyPoint');
      await click(page, apply.x, apply.y);
      await click(page, 142, 157); // Save the edited World through the normal toolbar action.
      const saved = await waitForSavedWorld(page,
        world => world.entities.some(entity => entity.components?.renderable?.r === 0.5));
      return {...captured, saved};
    } catch (error) {
      await page.screenshot({path: resolve(output, label + '-failure.png')});
      report.failedGraph = await page.evaluate(scenario => ({
        scenario,
        graphStatus: [...document.querySelectorAll('.ludus-render-graph-status')].map(node => node.textContent),
        viewportStatus: document.querySelector('#screen')?.dataset.viewportError,
        adapter: window.qaGraphAdapter,
      }), label);
      throw error;
    } finally {
      await context.close();
    }
  }

  const beforeCompute = await launch('before-webgpu', world, baselinePackages, {backend: 'webgpu'});
  const beforeRaster = await launch('before-auto-webgl', world, baselinePackages, {shouldEdit: true});
  await launch('unsupported-explicit-webgl', world, baselinePackages, {backend: 'webgl2', choices: ['Compute']});
  const edited = JSON.parse(beforeRaster.saved);
  const material = edited.entities.find(entity => entity.components?.renderable).components.renderable;
  assert.deepEqual([material.r, material.g, material.b], [0.5, 0.5, 0.75]);
  await writeFile(resolve(output, 'editor-saved-panel.world.json'), beforeRaster.saved);
  const recooked = await cook(sdk, resolve(output, 'recooked'));
  const afterCompute = await launch('recooked-webgpu', beforeRaster.saved, recooked, {backend: 'webgpu'});
  const afterRaster = await launch('recooked-explicit-webgl', beforeRaster.saved, recooked, {backend: 'webgl2'});
  for (const [capture, expected] of [[beforeCompute, [124, 156, 143, 255]],
    [afterCompute, [156, 156, 143, 255]], [beforeRaster, [137, 188, 225, 255]],
    [afterRaster, [188, 188, 225, 255]]]) {
    assert.ok(capture.pixel.every((value, index) => Math.abs(value - expected[index]) <= 2), JSON.stringify(capture));
  }
  assert.ok(beforeRaster.pixel[2] > beforeCompute.pixel[2], 'the two routes have different authored blue responses');
  assert.deepEqual(await readFile(resolve(fixture, 'main.lurender.json')), graph);
  report.cases.push('Qt/Wasm saved a shared World tint edit, then replayed one recooked package on WebGPU and WebGL 2.');
}
