import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {readFile, writeFile} from 'node:fs/promises';
import {resolve} from 'node:path';
import {PNG} from 'pngjs';
import {installWebGlStateProbe} from './webgl_state_probe.mjs';
import {exposeEditor, getImportedSlot, openProject, readSavedWorld, worldFile} from './editor_world_edit.mjs';

const viewport = {width: 1440, height: 1000};
const query = '?viewport-backend=webgl2';
const directory = 'WebGL Draw State';
const projectPath = '/browser-folders/1/' + directory;
const seedScene = Buffer.from(`LookAt 0 0 5 0 0 0 0 1 0
Camera "perspective" "float fov" [45]
WorldBegin
Material "diffuse" "rgb reflectance" [0.8 0.15 0.05]
Shape "trianglemesh" "point3 P" [-1 -1 0 1 -1 0 0 1 0] "integer indices" [0 1 2]
Material "diffuse" "rgb reflectance" [0.05 0.65 0.25]
Shape "trianglemesh" "point3 P" [-1 -1 0 1 -1 0 1 1 0 -1 1 0] "integer indices" [0 1 2 0 2 3]
WorldEnd
`);

const layoutDirectory = '/home/web_user/.config/Ludus/Editor/projects';
const layoutFile = layoutDirectory + '/' + createHash('sha256').update(projectPath).digest('hex') + '.json';
const columns = 8;
const rows = 6;
const placementCount = columns * rows;
const timeLimit = 30000;

async function mount(page, click, shouldSeed, beforeOpen) {
  await openProject(page, directory, shouldSeed);
  await beforeOpen?.();
  await click(page, 54, 157);
  await page.waitForFunction(path => window.qaEditor?.FS?.analyzePath(path).exists, projectPath + '/ludus.project.json');
}

async function seedWorld({context, click, importScene, open, rendered, output}) {
  const page = await context.newPage();
  try {
    await exposeEditor(page);
    await open(page, query, {beforeNewWorld: () => mount(page, click, true)});
    await importScene(page, seedScene);
    await rendered(page);
    await click(page, 142, 157);
    await page.waitForFunction(async name => {
      try {
        const file = await (await window.qaWorld.folder.getFileHandle(name)).getFile();
        return JSON.parse(await file.text()).entities.filter(entity => entity.scene ||
          entity.components?.renderable?.mesh?.startsWith('mesh/')).length === 2;
      } catch (error) {
        if (error.name === 'NotFoundError') return false;
        throw error;
      }
    }, worldFile, {timeout: timeLimit});
    const world = JSON.parse(await readSavedWorld(page));
    const layouts = await page.evaluate(path => {
      const fs = window.qaEditor.FS;
      return fs.readdir(path).filter(name => name.endsWith('.json'))
        .map(name => JSON.parse(fs.readFile(path + '/' + name, {encoding: 'utf8'})));
    }, layoutDirectory);
    assert.ok(layouts.length > 0, 'The editor must have written a workspace session when switching projects');
    const {version, qtVersion} = layouts[0];
    return {world, version, qtVersion};
  } catch (error) {
    await page.screenshot({path: resolve(output, 'seed-failure.png')});
    throw error;
  } finally {
    await page.close();
  }
}

// Thanks to Rama C. Hoetzlein, "Graphics Performance in Rich Internet Applications",
// IEEE CG&A 32(5), pp. 98–104, https://doi.org/10.1109/MCG.2012.102.
// Adapt the controlled-workload comparison to an opaque World raster submission.
function makeFixture(world) {
  const prototypes = world.entities.filter(entity => getImportedSlot(entity));
  assert.equal(new Set(prototypes.map(entity => getImportedSlot(entity).mesh)).size, 2);
  assert.equal(new Set(prototypes.map(entity => getImportedSlot(entity).material)).size, 2);
  const drawables = Array.from({length: placementCount}, (_, index) => {
    const entity = structuredClone(prototypes[index % 2]);
    const suffix = String(index + 1).padStart(12, '0');
    const identity = '00000000-0000-4000-8000-' + suffix;
    if (entity.uuid) {
      entity.uuid = identity;
      entity.label = 'draw-state-' + suffix;
    } else {
      entity.id = identity;
    }
    entity.name = 'Draw ' + suffix;
    const slot = getImportedSlot(entity);
    slot.position = [(index % columns - (columns - 1) / 2) * 0.3,
      (Math.floor(index / columns) - (rows - 1) / 2) * 0.3, 0];
    slot.scale = [0.11, 0.11, 0.11];
    return entity;
  });
  return {...world, entities: [...world.entities.filter(entity => !getImportedSlot(entity)), ...drawables]};
}

function orderFixture(world, order) {
  if (order === 'alternating') return world;
  const alternating = world.entities.filter(entity => getImportedSlot(entity));
  return {...world, entities: [...world.entities.filter(entity => !getImportedSlot(entity)),
    ...alternating.filter((_, index) => index % 2 === 0), ...alternating.filter((_, index) => index % 2 === 1)]};
}

async function installFixture(page, world, {version, qtVersion}) {
  // Use the Editor's own saved workspace state and raster reference switch.
  // That switch preserves authored submission order and disables instancing so
  // the grouped case exercises the same number of actual draws.
  const camera = {reference: true, shading: 'albedo', yaw: 0, pitch: 0, zoom: 5, radius: 1, x: 0, y: 0, z: 0};
  const session = {version, qtVersion, root: projectPath,
    world: {world: worldFile, sceneCamera: camera, boundCamera: camera}};
  await page.evaluate(async ({world, name, layoutDirectory, layoutFile, session}) => {
    const fs = window.qaEditor.FS;
    fs.mkdirTree(layoutDirectory);
    fs.writeFile(layoutFile, JSON.stringify(session));
    const handle = await window.qaWorld.folder.getFileHandle(name, {create: true});
    const stream = await handle.createWritable();
    await stream.write(JSON.stringify(world));
    await stream.close();
  }, {world, name: worldFile, layoutDirectory, layoutFile, session});
}

function distribution(samples) {
  if (samples.length === 0) return {count: 0};
  const sorted = [...samples].sort((left, right) => left - right);
  return {count: sorted.length, p50: sorted[Math.ceil(0.50 * sorted.length) - 1],
    p95: sorted[Math.ceil(0.95 * sorted.length) - 1]};
}

async function capture(page, mode, count, timeout = timeLimit) {
  await page.evaluate(mode => window.qaWebGl.start(mode), mode);
  let result;
  try {
    await page.waitForFunction(count => window.qaWebGl.isComplete(count), count, {timeout});
  } catch (error) {
    if (mode !== 'gpu' || error.name !== 'TimeoutError') throw error;
  } finally {
    result = await page.evaluate(() => window.qaWebGl.stop());
  }
  return result;
}

function compareDrawOrder(draws, order) {
  const scene = draws.slice(0, placementCount);
  const counts = scene.map(draw => draw.parameters[1]);
  const pair = [counts[0], counts.find(value => value !== counts[0])];
  assert.deepEqual([...pair].sort((a, b) => a - b), [3, 6], 'Both authored meshes must reach the raster pass');
  assert.ok(scene.every(draw => draw.method === 'drawElementsInstanced' && !draw.onSurface && draw.parameters[4] === 1), 'Fixture draws must remain separate');
  assert.deepEqual(counts, Array.from({length: placementCount}, (_, index) =>
    pair[order === 'alternating' ? index % 2 : Number(index >= placementCount / 2)]), 'Actual GL draw order');
}

async function measurePage(page, caseName, surface, output, sample, order) {
  sample.adapter = await page.evaluate(() => window.qaWebGl.getAdapter());
  assert.ok(sample.adapter?.version.includes('WebGL 2.0'), 'The measured canvas must be WebGL 2');
  sample.drawable = await surface.evaluate(canvas => ({width: canvas.width, height: canvas.height,
    pixels: canvas.width * canvas.height, devicePixelRatio}));
  await capture(page, 'cpu', 12); // Warm the same camera, render passes and surface.
  const {encode, presented} = await capture(page, 'cpu', 80);
  const intervals = presented.slice(1).map((value, index) => value - presented[index]);
  sample.encodeMilliseconds = distribution(encode);
  sample.presentedFrameIntervalsMilliseconds = distribution(intervals);
  sample.cpuSamples = {encodeMilliseconds: encode, presentedFrameIntervalsMilliseconds: intervals};

  const {frames} = await capture(page, 'state', 5);
  const stable = frames.slice(1);
  const first = stable[0];
  for (const frame of stable) {
    assert.deepEqual(frame.draws, first.draws, 'The warm submission stream changed');
    if (order) assert.equal(frame.uploads, 0, 'The warm World draw batch must have no texture or buffer uploads');
  }
  sample.drawCount = first.draws.length;
  sample.draws = first.draws;
  sample.uploadsPerFrame = stable.map(({uploads, uploadsAfterDraw}) => ({uploads, uploadsAfterDraw}));
  if (order) compareDrawOrder(first.draws, order);
  sample.stateCallsPerFrame = first.calls;
  sample.stateFrames = stable.map(({calls}) => calls);

  const {gpu} = await capture(page, 'gpu', 24, 6000);
  sample.gpu = {...gpu, milliseconds: distribution(gpu.samples)};
  const pixels = await surface.screenshot({path: resolve(output, caseName + '.png')});
  const image = PNG.sync.read(pixels);
  if (order) {
    const albedoPixels = {orange: 0, green: 0};
    for (let i = 0; i < image.data.length; i += 4) {
      const red = image.data[i];
      const green = image.data[i + 1];
      const blue = image.data[i + 2];
      if (red > green + 60 && green > blue + 20 && red > 120) ++albedoPixels.orange;
      if (green > red + 60 && green > blue + 40 && green > 120) ++albedoPixels.green;
    }
    assert.ok(albedoPixels.orange > 500 && albedoPixels.green > 500, 'Both authored albedos must appear');
    sample.albedoPixels = albedoPixels;
  } else {
    const colors = new Set();
    for (let index = 0; index < image.data.length; index += 256) {
      colors.add(image.data.subarray(index, index + 3).toString('hex'));
    }
    assert.ok(colors.size > 20, 'Packaged Cornell Box must show its lit scene');
  }
  sample.rgbaSha256 = createHash('sha256').update(image.data).digest('hex');
}

async function measureWorld({context, canvas, click, open, rendered, output, world, layout, order, size, sample}) {
  const page = await context.newPage();
  const name = size + '-' + order;
  try {
    await exposeEditor(page);
    await page.addInitScript(installWebGlStateProbe,
      {selector: '.ludus-gpu-viewport', frameSelector: '.ludus-gpu-viewport'});
    await open(page, query, {shouldCreateWorld: false});
    await mount(page, click, false, () => installFixture(page, orderFixture(world, order), layout));
    if (size === 'small') await page.setViewportSize({width: 1230, height: 840});
    await rendered(page);
    const surface = canvas(page);
    assert.equal(await surface.getAttribute('data-api'), 'webgl2');
    await measurePage(page, name, surface, output, sample, order);
  } catch (error) {
    await page.screenshot({path: resolve(output, name + '-failure.png')});
    throw error;
  } finally {
    await page.close();
  }
}

async function measurePackagedSample({context, base, output, sample}) {
  const page = await context.newPage();
  try {
    // Match the existing playable sample qualification's bounded Cornell Box drawable.
    await page.setViewportSize({width: 400, height: 400});
    // Exercise the playable package's normal WebGL fallback on the same browser.
    await page.addInitScript(() => Object.defineProperty(navigator, 'gpu', {value: undefined}));
    await page.addInitScript(installWebGlStateProbe,
      {selector: '#canvas', frameSelector: '#status', endMethod: 'getError'});
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    await page.goto(base + '/players/cornell-box/');
    await page.waitForFunction(() => document.querySelector('#status')?.dataset.state === 'playing',
      null, {timeout: timeLimit});
    await measurePage(page, 'packaged-cornell-box', page.locator('#canvas'), output, sample);
    assert.deepEqual(errors, []);
  } catch (error) {
    await page.screenshot({path: resolve(output, 'packaged-cornell-box-failure.png')});
    throw error;
  } finally {
    await page.close();
  }
}

export async function measureWebGlState({browser, base, canvas, click, importScene, open, rendered, root, output, report}) {
  const build = JSON.parse(await readFile(resolve(root, 'build-info.json'), 'utf8'));
  const payload = {commit: build.commit, wasm: {}};
  for (const wasm of ['ludus_editor.wasm', 'players/cornell-box/game.wasm']) {
    const hash = createHash('sha256').update(await readFile(resolve(root, wasm))).digest('hex');
    assert.equal(hash, build.sha256[wasm], 'Payload hash mismatch for ' + wasm);
    payload.wasm[wasm] = hash;
  }
  const results = report.webGlState = {payload, cases: [], packaged: {}, fixture: {columns, rows, placementCount}};
  const context = await browser.newContext({viewport});
  try {
    const {world: seed, ...layout} = await seedWorld({context, click, importScene, open, rendered, output});
    const world = makeFixture(seed);
    await writeFile(resolve(output, 'fixture.world.json'), JSON.stringify(world, null, 2) + '\n');
    for (const [size, orders] of [['large', ['grouped', 'alternating']], ['small', ['alternating', 'grouped']]]) {
      const [first, second] = orders.map(order => ({size, order}));
      results.cases.push(first, second);
      for (const sample of [first, second]) {
        await measureWorld({context, canvas, click, open, rendered, output, world, layout,
          order: sample.order, size, sample});
      }
      assert.deepEqual(first.drawable, second.drawable, 'Reordering must keep drawable dimensions fixed');
      const drawMultiset = sample => sample.draws.map(draw => JSON.stringify(draw)).sort();
      assert.deepEqual(drawMultiset(first), drawMultiset(second), 'Both orders must issue equivalent draws');
      assert.equal(first.rgbaSha256, second.rgbaSha256, size + ' grouped and alternating RGBA must match');
    }
    for (const order of ['grouped', 'alternating']) {
      const [large, small] = results.cases.filter(sample => sample.order === order);
      assert.ok(large.drawable.pixels > small.drawable.pixels, 'Resize must change drawable pixels');
      assert.deepEqual(large.draws, small.draws, 'Resize must preserve the draw stream');
    }
    await measurePackagedSample({context, base, output, sample: results.packaged});
  } finally {
    await context.close();
  }
}
