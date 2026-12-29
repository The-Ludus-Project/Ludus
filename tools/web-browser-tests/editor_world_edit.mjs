// Qualification of one shared World edit through Qt/Wasm, the viewport and
// folder persistence. The existing viewport runner owns browser launch, import,
// navigation and GPU diagnostics. This module supplies its authoring workload.
import assert from 'node:assert/strict';
import {resolve} from 'node:path';
import {setTimeout as wait} from 'node:timers/promises';
import {PNG} from 'pngjs';

export const worldFile = 'gpu.world.json';
const recoveryFile = worldFile + '.ludus-recovery';
const viewport = {width: 1440, height: 1000};
const timeLimit = 30000;
const firstEdit = 1.25;
const secondEdit = -1.25;
const resizedEdit = 1.5;
const finalEdit = 1.125;

// The imported mesh slot of a World entity, or undefined. Default Worlds save it
// as the built-in Renderable component, whose mesh is an imported resource
// (`mesh/<uuid>`); Worlds with a project schema, and earlier Editors, keep the
// entity-level `scene` member (docs/development/editor-workspace.md#imported-mesh-records).
// Page-side callbacks repeat this test because they cannot import it.
export function getImportedSlot(entity) {
  if (entity.scene) return entity.scene;
  const renderable = entity.components?.renderable;
  return renderable?.mesh?.startsWith('mesh/') ? renderable : undefined;
}

// Extend the World that SceneCook actually imported. PBRT import batches
// placements while World instances intentionally keep selection and placement
// separate. Every added instance references the same cooked mesh and material.
function repeatPlacements(world, placementCount) {
  const [marker] = world.entities.filter(entity => getImportedSlot(entity));
  assert.ok(marker, 'The imported World has a scene placement');
  marker.name = 'Qualification marker';
  for (let index = 1; index < placementCount; ++index) {
    const placed = structuredClone(marker);
    const suffix = String(index).padStart(12, '0');
    if (placed.uuid) {
      placed.uuid = '00000000-0000-4000-8000-' + suffix;
      placed.label = 'qualification-placement-' + index;
    } else {
      placed.id = '00000000-0000-4000-8000-' + suffix;
    }
    placed.name = 'Repeated placement ' + index;
    const column = (index - 1) % 8;
    const row = Math.floor((index - 1) / 8);
    const slot = getImportedSlot(placed);
    slot.position = [(column - 3.5) * 0.36, 0.62 + row * 0.15, 0];
    slot.scale = [0.055, 0.055, 0.055];
    world.entities.push(placed);
  }
  return marker.id || marker.uuid;
}

export async function exposeEditor(page) {
  // Expose Qt's running module for the fixtures' existing MEMFS files and recovery checkpoints.
  await page.route('**/editor.js', async route => {
    const response = await route.fetch();
    const loader = await response.text();
    assert.ok(loader.includes('await qtLoad({'), 'The editor loader entry point changed');
    await route.fulfill({response, body: loader.replace('await qtLoad({', 'globalThis.qaEditor = await qtLoad({')});
  });
}

// Ask the editor to publish its World authoring state on #screen.
export async function traceWorldActions(page) {
  await page.addInitScript(() => addEventListener('DOMContentLoaded', () => {
    // A new tab's about:blank document also runs this script; only the editor page has a screen.
    const screen = document.querySelector('#screen');
    if (screen !== null) screen.dataset.measureWorldEdits = 'true';
  }));
}

// Run one import and wait until the World holds its scene and Save and Import scene are enabled again.
// The viewport draws a candidate scene before the editor publishes it, and both actions stay disabled
// until then, so neither drawn frames nor the asset catalog show that a click on them will work.
// The page needs traceWorldActions before it opens the editor.
export async function publishImport(page, startImport) {
  const previous = await page.evaluate(() => Number(document.querySelector('#screen').dataset.worldImports ?? 0));
  await startImport();
  await page.waitForFunction(previous => {
    const {worldImports, worldSaveEnabled, worldImportEnabled} = document.querySelector('#screen').dataset;
    return Number(worldImports) > previous && worldSaveEnabled === 'true' && worldImportEnabled === 'true';
  }, previous, {timeout: timeLimit});
}

async function observeEditor(page) {
  await traceWorldActions(page);
  await exposeEditor(page);
  await page.addInitScript(({worldFile, recoveryFile}) => {
    const createWritable = FileSystemFileHandle.prototype.createWritable;
    window.qaWorld = {isWriteRefused: false, refusals: [], accepted: [], frames: [], revisions: [], drawable: [], worldCommits: 0};
    const trace = window.qaWorld;
    trace.gpu = {uploadBytes: 0, uploads: 0, draws: 0};
    function observe(prototype, method, record, isViewport = () => true) {
      const original = prototype?.[method];
      if (!original) return;
      prototype[method] = function (...parameters) {
        const result = original.apply(this, parameters);
        if (isViewport(this)) record(parameters);
        return result;
      };
    }
    function upload(data, offset = 0, length) {
      if (!data || typeof data.byteLength !== 'number') return;
      const elementBytes = data.BYTES_PER_ELEMENT || 1;
      trace.gpu.uploadBytes += length === undefined || length === 0
        ? data.byteLength - offset * elementBytes : length * elementBytes;
      ++trace.gpu.uploads;
    }
    observe(globalThis.GPUQueue?.prototype, 'writeBuffer', ([, , data, offset, length]) => upload(data, offset, length));
    observe(globalThis.GPUQueue?.prototype, 'writeTexture', ([, data]) => upload(data));
    const gl = globalThis.WebGL2RenderingContext?.prototype;
    const isViewport = context => context.canvas.classList?.contains('ludus-gpu-viewport');
    observe(gl, 'bufferData', ([, data, , offset, length]) => upload(data, offset, length), isViewport);
    observe(gl, 'bufferSubData', ([, , data, offset, length]) => upload(data, offset, length), isViewport);
    for (const method of ['drawArrays', 'drawElements', 'drawArraysInstanced', 'drawElementsInstanced']) {
      observe(gl, method, () => ++trace.gpu.draws, isViewport);
    }
    for (const method of ['draw', 'drawIndexed']) {
      observe(globalThis.GPURenderPassEncoder?.prototype, method, () => ++trace.gpu.draws);
    }
    // Hold GPU completion: the viewport keeps waiting for its submitted frame, so a resize stays
    // between two images until the test releases it, independent of host speed.
    trace.releaseCompletion = () => {
      trace.isCompletionHeld = false;
      for (const release of trace.heldCompletions.splice(0)) release();
    };
    trace.heldCompletions = [];
    const waitForSync = gl?.clientWaitSync;
    if (waitForSync) {
      gl.clientWaitSync = function (...parameters) {
        return trace.isCompletionHeld && isViewport(this) ? this.TIMEOUT_EXPIRED : waitForSync.apply(this, parameters);
      };
    }
    const queue = globalThis.GPUQueue?.prototype;
    const waitForSubmission = queue?.onSubmittedWorkDone;
    if (waitForSubmission) {
      queue.onSubmittedWorkDone = async function () {
        await waitForSubmission.call(this);
        if (trace.isCompletionHeld) await new Promise(done => trace.heldCompletions.push(done));
      };
    }
    FileSystemFileHandle.prototype.createWritable = function (...parameters) {
      // Hold one recovery checkpoint write open: the editor stays suspended in
      // its folder call until the test releases it.
      if (this.name === recoveryFile && trace.shouldHoldRecoveryWrite) {
        trace.shouldHoldRecoveryWrite = false;
        return new Promise(resolve => {
          trace.releaseRecoveryWrite = () => resolve(createWritable.apply(this, parameters));
          trace.heldRecoveryWrite = performance.now();
        });
      }
      if (this.name === worldFile && trace.isWriteRefused) {
        trace.refusals.push(performance.now());
        return Promise.reject(new DOMException('Qualification test refused this World write', 'NotAllowedError'));
      }
      const pending = createWritable.apply(this, parameters);
      if (this.name !== worldFile) return pending;
      return pending.then(stream => {
        const close = stream.close.bind(stream);
        stream.close = async () => {
          await close();
          ++trace.worldCommits;
        };
        return stream;
      });
    };
    addEventListener('ludusworldeditaccepted', event => { trace.coreAcceptedAt = event.detail; });
    addEventListener('ludusworldplacement', event => trace.revisions.push(event.detail));
    addEventListener('ludusdrawablescene', event => {
      trace.drawable.push({...event.detail, canvas: event.target.id, frame: Number(event.target.dataset.frames)});
    });
    addEventListener('DOMContentLoaded', () => {
      // A new tab's about:blank document also runs this script; only the editor page has a screen.
      const screen = document.querySelector('#screen');
      if (screen === null) return;
      const observer = new MutationObserver(records => {
        for (const record of records) {
          if (record.attributeName === 'data-editor-state' && document.body.dataset.editorState === 'ready') {
            trace.editorReady = performance.now();
          }
          if (record.attributeName === 'data-frames' && record.target.style.display === 'block' &&
              record.target.classList.contains('ludus-gpu-viewport')) {
            const frame = Number(record.target.dataset.frames);
            const previous = trace.frames.at(-1);
            const canvas = record.target.id;
            if (previous?.canvas !== canvas || previous?.frame !== frame) {
              trace.frames.push({canvas, frame, milliseconds: performance.now()});
            }
          }
        }
      });
      observer.observe(document.body, {subtree: true, attributes: true,
        attributeFilter: ['data-editor-state', 'data-frames']});
    });
    window.qaTrackRecovery = path => {
      const fs = window.qaEditor.FS;
      const rename = fs.rename;
      fs.rename = function (oldPath, newPath) {
        const result = rename.call(this, oldPath, newPath);
        if (newPath === path + '/' + recoveryFile) {
          const text = fs.readFile(newPath, {encoding: 'utf8'});
          const bytes = text.slice(text.indexOf('{'));
          trace.accepted.push({milliseconds: performance.now(), world: JSON.parse(bytes),
            coreAcceptedAt: trace.coreAcceptedAt, revision: trace.revisions.at(-1)});
        }
        return result;
      };
    };
  }, {worldFile, recoveryFile});
}

export async function openProject(page, folderName, shouldSeed) {
  await page.evaluate(async ({folderName, shouldSeed}) => {
    const root = await navigator.storage.getDirectory();
    const folder = await root.getDirectoryHandle(folderName, {create: shouldSeed});
    if (shouldSeed) {
      const handle = await folder.getFileHandle('ludus.project.json', {create: true});
      const writable = await handle.createWritable();
      await writable.write(JSON.stringify({version: 1, name: folderName, provider: 'cmake',
        source_dir: '.', preset: 'linux-clang-development', target: 'fixture', run: {cwd: '.', args: []}}));
      await writable.close();
    }
    (window.qaWorld ??= {}).folder = folder;
    window.showDirectoryPicker = async () => folder;
  }, {folderName, shouldSeed});
}

export async function readSavedWorld(page) {
  return page.evaluate(async name => {
    try {
      return await (await (await window.qaWorld.folder.getFileHandle(name)).getFile()).text();
    } catch (error) {
      if (error.name === 'NotFoundError') return null;
      throw error;
    }
  }, worldFile);
}

export async function waitForSavedWorld(page, matches) {
  // Playwright's page predicate treats an outstanding promise as truthy.
  // Read the host folder to completion on every attempt.
  const deadline = performance.now() + timeLimit;
  do {
    const saved = await readSavedWorld(page);
    if (saved !== null && matches(JSON.parse(saved))) return saved;
    await wait(100);
  } while (performance.now() < deadline);
  assert.fail('The mounted project folder did not receive the expected World save');
}

function getPlacement(world, id) {
  const object = world.entities.find(entity => entity.id === id || entity.uuid === id);
  const slot = object ? getImportedSlot(object) : undefined;
  assert.ok(slot, `World is missing imported placement ${id}`);
  return slot.position;
}

async function waitForCheckpoint(page, id, x, after) {
  await page.waitForFunction(({id, x, after}) => window.qaWorld.accepted.some(({world, milliseconds}) =>
    milliseconds >= after && world.entities.some(entity => (entity.id === id || entity.uuid === id) &&
      (entity.scene ?? entity.components?.renderable)?.position[0] === x)),
  {id, x, after}, {timeout: timeLimit});
  return page.evaluate(({id, x, after}) => window.qaWorld.accepted.find(({world, milliseconds}) =>
    milliseconds >= after && world.entities.some(entity => (entity.id === id || entity.uuid === id) &&
      (entity.scene ?? entity.components?.renderable)?.position[0] === x)),
  {id, x, after});
}

// The marker's horizontal offset from the center of the viewport at box, or null when it is not drawn.
function findMarker(pixels, box) {
  // At the fixture camera's horizon the origin marker is the only mesh.
  // Read neutral Solid pixels, excluding axes, backdrop and selection tint.
  const row = Math.floor(box.y + box.height / 2) + 25;
  const left = Math.ceil(box.x);
  const right = Math.floor(box.x + box.width);
  let count = 0;
  let sum = 0;
  for (let x = left; x < right; ++x) {
    const offset = (row * pixels.width + x) * 4;
    const [red, green, blue] = pixels.data.subarray(offset, offset + 3);
    if (red > 100 && Math.abs(red - green) <= 2 && Math.abs(red - blue) <= 2) {
      ++count;
      sum += x - left;
    }
  }
  return count > 25 ? sum / count - box.width / 2 : null;
}

async function readMarker(page, surface, predicate) {
  const box = await surface.boundingBox();
  assert.ok(box?.width > 0 && box.height > 0, 'the World viewport is visible');
  const deadline = Date.now() + timeLimit;
  do {
    const pixels = PNG.sync.read(await page.screenshot({clip: box}));
    const offsetPixels = findMarker(pixels, {x: 0, y: 0, width: pixels.width, height: pixels.height});
    if (offsetPixels !== null && predicate(offsetPixels)) {
      return page.evaluate(offsetPixels => {
        const frame = window.qaWorld.frames.at(-1);
        return {offsetPixels, observedAtMilliseconds: performance.now(), frame};
      }, offsetPixels);
    }
  } while (Date.now() < deadline);
  const diagnostic = await page.locator('#screen').getAttribute('data-viewport-error');
  assert.fail('The viewport did not draw the requested placement marker' + (diagnostic ? ': ' + diagnostic : ''));
}

// Where a failed step stopped: the latest published and drawn extractions, the
// viewport canvases, and whether Qt's event loop still runs. Qt 6.11's private
// suspend/resume control holds the browser events that Qt has not sent yet; a
// control with neither a waiting event loop nor sent events no longer runs.
async function describeStall(page) {
  return page.evaluate(() => {
    const control = window.qaEditor?.qtSuspendResumeControl;
    return {
      revisions: window.qaWorld.revisions.slice(-6),
      drawable: window.qaWorld.drawable.slice(-6),
      viewports: [...document.querySelectorAll('.ludus-gpu-viewport')].map(canvas => ({
        id: canvas.id, display: canvas.style.display, frames: canvas.dataset.frames, api: canvas.dataset.api,
      })),
      qtEvents: control ? {isWaiting: control.resume != null, unsent: control.pendingEvents?.length} : null,
      status: document.querySelector('#screen')?.dataset.viewportPrompt,
      controls: {
        positionX: document.querySelector('#screen')?.dataset.worldPositionXPoint,
        apply: document.querySelector('#screen')?.dataset.worldApplyPoint,
        applyEnabled: document.querySelector('#screen')?.dataset.worldApplyEnabled,
      },
    };
  });
}

export async function readControlPoint(page, name) {
  const point = await page.waitForFunction(name => {
    const {dataset} = document.querySelector('#screen');
    if (name === 'worldApplyPoint' && dataset.worldApplyEnabled !== 'true') return null;
    const point = JSON.parse(dataset[name] ?? 'null');
    return point?.width === innerWidth && point?.height === innerHeight ? point : null;
  }, name, {timeout: timeLimit}).catch(error => {
    throw new Error(`The World inspector did not paint an available ${name} control`, {cause: error});
  });
  try {
    return await point.jsonValue();
  } finally {
    await point.dispose();
  }
}

async function replaceField(page, x) {
  const point = await readControlPoint(page, 'worldPositionXPoint');
  await page.mouse.click(point.x, point.y);
  await page.keyboard.press('Home');
  await page.keyboard.press('Shift+End');
  await page.keyboard.type(String(x));
}

async function applyField(page) {
  const point = await readControlPoint(page, 'worldApplyPoint');
  // Capture the real browser input before Qt processes the action.
  await page.evaluate(() => {
    document.addEventListener('pointerdown', event => {
      if (event.isTrusted) window.qaWorld.input = performance.now();
    }, {capture: true, once: true});
  });
  await page.mouse.click(point.x, point.y);
  return page.evaluate(() => window.qaWorld.input);
}

function waitForSavedPlacement(page, id, x) {
  return waitForSavedWorld(page, world => id === null || world.entities.some(entity =>
    (entity.id === id || entity.uuid === id) &&
      (entity.scene ?? entity.components?.renderable)?.position[0] === x));
}

export async function qualifyWorldEdits({browser, canvas, click, importScene, open, rendered, output, report}) {
  report.worldEditQualification = {frontend: 'Qt/Wasm', samples: [],
    boundaries: {
      input: 'Capturing DOM pointerdown for the trusted Apply Changes click',
      accepted: 'World Apply published the validated draft, corroborated by the matching recovery checkpoint',
      drawable: 'First ready browser viewport lease carrying the published World extraction identity',
      pixels: 'First composited screenshot with the expected marker position (observation upper bound)',
      geometry: 'Authored positions and indices of the one shared triangle, before cooking',
      gpu: 'Bytes passed through WebGPU queue writes or WebGL buffer uploads, and direct draw API calls',
      unobserved: ['renderer snapshot or delta bytes', 'GPU memory traffic', 'CPU picking time'],
    }};
  const qualification = report.worldEditQualification;
  // Preserve the existing pixel-suite control on platforms that cannot open
  // disk folders. This qualification itself requires Chromium's OPFS API.
  for (const {placementCount, query, api, shouldSimulateMissingWebGpu} of [
    {placementCount: 9, query: '', api: 'webgpu'},
    {placementCount: 49, query: '', api: 'webgpu'},
    {placementCount: 9, query: '', api: 'webgl2', shouldSimulateMissingWebGpu: true},
    {placementCount: 49, query: '?viewport-backend=webgl2', api: 'webgl2'},
  ]) {
    const context = await browser.newContext({viewport});
    const folderName = 'World Qualification';
    const mount = '/browser-folders/1/' + folderName;
    const sample = {api, startupMode: shouldSimulateMissingWebGpu ? 'automatic fallback' : query ? 'forced' : 'default',
      placementCount, authoredUniqueMeshBytes: 3 * 3 * 4 + 3 * 4, edits: []};
    qualification.samples.push(sample);
    try {
      async function configurePage(page) {
        await observeEditor(page);
        if (shouldSimulateMissingWebGpu) {
          await page.addInitScript(() => Object.defineProperty(navigator, 'gpu', {value: undefined}));
        }
      }
      async function mountProject(page, shouldSeed) {
        await openProject(page, folderName, shouldSeed);
        await click(page, 54, 157);
        await page.waitForFunction(path => window.qaEditor?.FS?.analyzePath(path).exists, mount + '/ludus.project.json');
      }
      async function openSavedProject() {
        const page = await context.newPage();
        await configurePage(page);
        await open(page, query, {shouldCreateWorld: false});
        await mountProject(page, false);
        const opening = await page.evaluate(() => performance.now());
        // Project Explorer docks in the bottom panel (#3647), collapsed in a window under 1300 pixels
        // tall. View > Project Explorer opens it; the Worlds group follows the project and Project
        // Settings, 531 pixels lower than in the old left dock.
        await click(page, 119, 124); // View menu.
        await click(page, 185, 150); // Project Explorer, its first item.
        await click(page, 100, 832); // Select the Worlds group.
        await page.keyboard.press('ArrowRight'); // Expand it if the project restored it collapsed.
        await page.mouse.dblclick(101, 854, {delay: 50});
        // Collapse the bottom panel again, so the viewport keeps the full height the marker offsets assume (about
        // 99 pixels per world unit with the panel open, too few for the final edit's window).
        // Use the shortcut: each tool window added to View moves the Bottom Panel row down, and a click at its old
        // place opened the Toolbars submenu and left the menu over the viewport.
        await page.keyboard.press('ControlOrMeta+j', {delay: 50}); // View > Bottom Panel.
        await page.waitForTimeout(200);
        await rendered(page);
        assert.equal(await canvas(page).getAttribute('data-api'), api);
        return {page, opening};
      }

      const seed = await context.newPage();
      await configurePage(seed);
      await open(seed, query, {beforeNewWorld: () => mountProject(seed, true)});
      await publishImport(seed, () => importScene(seed));
      await rendered(seed);
      await click(seed, 142, 157); // Save the seed World.
      const world = JSON.parse(await waitForSavedPlacement(seed, null, 0));
      const id = repeatPlacements(world, placementCount);
      await seed.evaluate(async ({worldFile, world}) => {
        const handle = await window.qaWorld.folder.getFileHandle(worldFile);
        const stream = await handle.createWritable();
        await stream.write(JSON.stringify(world));
        await stream.close();
      }, {worldFile, world});
      const saved = await readSavedWorld(seed);
      await seed.close();
      const {page, opening} = await openSavedProject();
      const placements = world.entities.filter(entity => getImportedSlot(entity));
      assert.equal(placements.length, placementCount);
      assert.equal(new Set(placements.map(entity => getImportedSlot(entity).mesh)).size, 1);
      assert.equal(new Set(placements.map(entity => getImportedSlot(entity).material)).size, 1);
      const marker = placements.find(entity => getImportedSlot(entity).position.every(value => value === 0));
      assert.ok(marker, 'The World has an origin marker');
      sample.marker = {id, name: marker.name};
      const surface = canvas(page);
      const initial = await readMarker(page, surface, offset => Math.abs(offset) < 12);
      sample.coldWorldOpenToObservedFrameMilliseconds = initial.observedAtMilliseconds - opening;
      sample.initialGpu = await page.evaluate(() => window.qaWorld.gpu);
      await page.evaluate(path => window.qaTrackRecovery(path), mount);
      const box = await surface.boundingBox();
      const pick = await page.evaluate(() => performance.now());
      await page.mouse.click(box.x + box.width / 2 + 18, box.y + box.height / 2 - 16);
      // The production selection overlay is the viewport's picking feedback.
      await page.locator('.ludus-gpu-viewport-overlay:visible').last().waitFor({timeout: timeLimit});
      sample.pickObservedMilliseconds = await page.evaluate(start => performance.now() - start, pick);
      sample.viewport = await surface.evaluate(canvas => ({
        width: canvas.width, height: canvas.height, devicePixelRatio,
      }));
      const session = await context.newCDPSession(page);
      try {
        const {nodes} = await session.send('Accessibility.getFullAXTree');
        sample.accessibilityTree = nodes.filter(node => !node.ignored && ['tree', 'treeitem', 'table', 'textbox']
          .includes(node.role?.value)).map(node => ({role: node.role.value, name: node.name?.value}));
      } finally {
        await session.detach();
      }

      async function edit(x, predicate, {shouldResize = false, isTyped = false} = {}) {
        const gpuBefore = await page.evaluate(() => window.qaWorld.gpu);
        if (!isTyped) {
          await replaceField(page, x);
        }
        if (shouldResize) {
          const narrow = {width: 1200, height: viewport.height};
          // The viewport keeps its last image while the frame for the new size is pending.
          await page.evaluate(() => { window.qaWorld.isCompletionHeld = true; });
          for (const [name, size] of [['narrow', narrow], ['restored', viewport]]) {
            const previous = await surface.boundingBox();
            await page.setViewportSize(size);
            await readControlPoint(page, 'worldApplyPoint');
            await page.waitForFunction(({id, width}) =>
              document.getElementById(id).getBoundingClientRect().width !== width,
            {id: await surface.getAttribute('id'), width: previous.width}, {timeout: timeLimit});
            const file = `draft-${name}-${api}-${placementCount}.png`;
            const pixels = PNG.sync.read(await page.screenshot({path: resolve(output, file)}));
            assert.notEqual(findMarker(pixels, await surface.boundingBox()), null,
              `${file}: a resized viewport must keep its last image until the next one is drawn`);
          }
          await page.evaluate(() => window.qaWorld.releaseCompletion());
          sample.draftWidths = [viewport.width, narrow.width, viewport.width];
        }
        const input = await applyField(page);
        const checkpoint = await waitForCheckpoint(page, id, x, input);
        assert.ok(checkpoint.coreAcceptedAt >= input && checkpoint.milliseconds >= checkpoint.coreAcceptedAt,
          'Apply must precede core publication and its recovery checkpoint');
        assert.ok(checkpoint.revision?.identity && checkpoint.revision.milliseconds >= input,
          'The checkpoint must identify the extraction accepted after this input');
        await page.waitForFunction(revision => window.qaWorld.drawable.some(frame =>
          frame.identity === revision.identity && frame.milliseconds >= revision.milliseconds),
        checkpoint.revision, {timeout: timeLimit});
        const drawable = await page.evaluate(checkpoint => window.qaWorld.drawable.find(frame =>
          frame.identity === checkpoint.revision.identity && frame.milliseconds >= checkpoint.revision.milliseconds),
        checkpoint);
        const frame = await readMarker(page, surface, predicate);
        for (const original of placements) {
          const originalId = original.id || original.uuid;
          assert.deepEqual(getPlacement(checkpoint.world, originalId),
            originalId === id ? [x, 0, 0] : getImportedSlot(original).position);
        }
        const gpuAfter = await page.evaluate(() => window.qaWorld.gpu);
        const gpu = Object.fromEntries(Object.keys(gpuBefore).map(key => [key, gpuAfter[key] - gpuBefore[key]]));
        sample.edits.push({x, gpu, inputToCoreAcceptanceMilliseconds: checkpoint.coreAcceptedAt - input,
          coreAcceptanceToDrawableMilliseconds: drawable.milliseconds - checkpoint.coreAcceptedAt,
          publicationToDrawableMilliseconds: drawable.milliseconds - checkpoint.revision.milliseconds,
          checkpointToObservedFrameMilliseconds: frame.observedAtMilliseconds - checkpoint.milliseconds,
          revision: checkpoint.revision.identity, drawable, ...frame});
      }
      await edit(firstEdit, offset => offset > initial.offsetPixels + 70);
      await edit(secondEdit, offset => offset < initial.offsetPixels - 70);
      await edit(resizedEdit, offset => offset > initial.offsetPixels + 90, {shouldResize: true});
      // Two distinct accepted edits with no frame wait between them. After the
      // latest revision becomes drawable, no earlier revision may replace it.
      // The later edit is typed while the earlier edit's recovery checkpoint is
      // still being written to the folder, so the editor is suspended and Qt
      // queues the click and keys: none may be lost or applied out of order.
      await page.evaluate(() => { window.qaWorld.shouldHoldRecoveryWrite = true; });
      await replaceField(page, -0.75);
      const earlierInput = await applyField(page);
      const earlier = await waitForCheckpoint(page, id, -0.75, earlierInput);
      await page.waitForFunction(() => window.qaWorld.heldRecoveryWrite !== undefined, null, {timeout: timeLimit});
      await replaceField(page, finalEdit);
      sample.typedDuringFolderWrite = await page.evaluate(() => ({
        unsentQtEvents: window.qaEditor.qtSuspendResumeControl.pendingEvents.length,
        focus: document.activeElement === document.body ? 'body' : document.activeElement?.id || document.activeElement?.tagName,
      }));
      await page.evaluate(() => window.qaWorld.releaseRecoveryWrite());
      assert.ok(sample.typedDuringFolderWrite.unsentQtEvents > 0,
        'The final edit must be typed while the folder write keeps the editor suspended');
      assert.notEqual(sample.typedDuringFolderWrite.focus, 'body',
        "A click queued during a folder write must not move focus out of Qt's window");
      await edit(finalEdit, offset => offset > initial.offsetPixels + 120 && offset < initial.offsetPixels + 200,
        {isTyped: true});
      const latest = sample.edits.at(-1).drawable;
      const laterRevisions = await page.evaluate(time => window.qaWorld.drawable
        .filter(frame => frame.milliseconds >= time).map(frame => frame.identity), latest.milliseconds);
      assert.ok(earlier.revision?.identity);
      assert.notEqual(earlier.revision.identity, latest.identity);
      assert.ok(!laterRevisions.includes(earlier.revision.identity), 'A superseded placement drew after the latest one');
      sample.rapidEdits = {earlier: earlier.revision.identity, latest: latest.identity};

      await page.evaluate(() => { window.qaWorld.isWriteRefused = true; });
      await click(page, 142, 157); // Save World.
      await page.waitForFunction(() => window.qaWorld.refusals.length > 0, null, {timeout: timeLimit});
      assert.equal(await readSavedWorld(page), saved, 'The refused write must preserve the accepted project bytes');
      assert.equal(await page.evaluate(() => window.qaWorld.worldCommits), 0);
      const sessionCopy = await page.evaluate(path => window.qaEditor.FS.readFile(path, {encoding: 'utf8'}),
        mount + '/' + worldFile);
      assert.deepEqual(getPlacement(JSON.parse(sessionCopy), id), [finalEdit, 0, 0],
        'The refused write must retain the pending placement in the tab');
      const warnings = page.getByText('Browser folders', {exact: true});
      await warnings.last().waitFor({timeout: timeLimit});
      const refusalCount = await page.evaluate(() => window.qaWorld.refusals.length);
      sample.recovery = {refusedWrites: refusalCount, dismissedWarnings: 0, reopened: false};
      await page.screenshot({path: resolve(output, `save-refused-${api}-${placementCount}.png`)});
      while (await warnings.count() > 0 && sample.recovery.dismissedWarnings < refusalCount) {
        await click(page, 930, 586); // OK in the centered Browser folders warning.
        ++sample.recovery.dismissedWarnings;
      }
      await warnings.last().waitFor({state: 'hidden', timeout: timeLimit});
      await readMarker(page, surface, offset => offset > initial.offsetPixels + 120 && offset < initial.offsetPixels + 200);
      await page.evaluate(() => { window.qaWorld.isWriteRefused = false; });
      await click(page, 142, 157); // Save World.
      const recovered = JSON.parse(await waitForSavedPlacement(page, id, finalEdit));
      for (const original of placements) {
        const originalId = original.id || original.uuid;
        assert.deepEqual(getPlacement(recovered, originalId), originalId === id ? [finalEdit, 0, 0] : getImportedSlot(original).position);
      }

      await page.waitForFunction(() => window.ludusHostPendingWrites?.() === 0, null, {timeout: timeLimit});
      assert.equal(await page.evaluate(path => window.qaEditor.FS.analyzePath(path).exists,
        mount + '/' + recoveryFile), false, 'A successful retry must acknowledge the World and clear recovery');
      sample.recovery.worldCommits = await page.evaluate(() => window.qaWorld.worldCommits);
      assert.equal(sample.recovery.worldCommits, 1, 'Recovery must publish the intended World once');
      await page.close();

      const {page: reopened, opening: reopening} = await openSavedProject();
      const reopenedFrame = await readMarker(reopened, canvas(reopened),
        offset => offset > initial.offsetPixels + 120 && offset < initial.offsetPixels + 200);
      sample.reopenToObservedFrameMilliseconds = reopenedFrame.observedAtMilliseconds - reopening;
      sample.startup = await reopened.evaluate(() => ({
        editorReadyMilliseconds: window.qaWorld.editorReady,
        encodedAssets: performance.getEntriesByType('resource').filter(entry => /\.(js|wasm|css)$/.test(entry.name))
          .map(entry => ({file: new URL(entry.name).pathname.split('/').at(-1), encodedBytes: entry.encodedBodySize})),
        devicePixelRatio,
        wasmHeapBytes: window.qaEditor.HEAPU8?.byteLength ?? null,
        userAgent: navigator.userAgent,
      }));
      const orbitBox = await canvas(reopened).boundingBox();
      const orbitStart = await reopened.evaluate(() => window.qaWorld.frames.length);
      await reopened.keyboard.down('Alt');
      try {
        await reopened.mouse.move(orbitBox.x + orbitBox.width / 2, orbitBox.y + orbitBox.height / 2);
        await reopened.mouse.down();
        await reopened.mouse.move(orbitBox.x + orbitBox.width / 2 + 80, orbitBox.y + orbitBox.height / 2 + 30,
          {steps: 16});
        await reopened.mouse.up();
      } finally {
        await reopened.keyboard.up('Alt');
      }
      sample.orbitFrameIntervalsMilliseconds = await reopened.evaluate(start => {
        const frames = window.qaWorld.frames.slice(start);
        return frames.slice(1).map((frame, index) => frame.milliseconds - frames[index].milliseconds);
      }, orbitStart);
      sample.recovery.reopened = true;
    } catch (error) {
      const active = context.pages().at(-1);
      if (active && !active.isClosed()) {
        await active.screenshot({path: resolve(output, `qualification-failure-${api}-${placementCount}.png`)});
        sample.failureState = await describeStall(active).catch(reason => ({unavailable: String(reason)}));
      }
      throw error;
    } finally {
      await context.close();
    }
  }
  report.cases.push('Shared repeated-placement World edits and refused-save recovery on WebGPU and WebGL 2');
}
