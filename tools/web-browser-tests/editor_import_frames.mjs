// A frame of the previous scene that completes after an import was requested must not publish that import
// (docs/architecture/editor-gui-systems.md#which-completion-may-accept-an-import). The editor learns that
// a WebGPU frame finished from onSubmittedWorkDone, so holding that promise holds the frame in flight.
import assert from 'node:assert/strict';
import {resolve} from 'node:path';
import {exposeEditor, publishImport, traceWorldActions} from './editor_world_edit.mjs';

const TIME_LIMIT = 30000;
// The second scene moves the triangle up, so its image differs from the first.
const SECOND_SCENE = Buffer.from(`LookAt 0 0 4 0 0 0 0 1 0
Camera "perspective" "float fov" [45]
WorldBegin
LightSource "distant" "point3 from" [0 2 2] "point3 to" [0 0 0] "rgb L" [2 2 2]
Material "diffuse" "rgb reflectance" [0.05 0.15 0.8]
Shape "trianglemesh" "point3 P" [-0.5 0.5 1 0.5 0.5 1 0 1.5 1] "integer indices" [0 1 2]
WorldEnd
`);

// Size and text of the published catalog, and the number of project files, which grows once an import has
// written its private artifacts.
function readProject(page) {
  return page.evaluate(() => {
    const fs = globalThis.qaEditor.FS;
    let catalog = '';
    let files = 0;
    const visit = path => {
      for (const name of fs.readdir(path)) {
        const child = path === '/' ? '/' + name : path + '/' + name;
        if (name === '.' || name === '..' || ['/dev', '/proc'].includes(child)) continue;
        if (fs.isDir(fs.lstat(child).mode)) visit(child);
        else {
          ++files;
          if (child.endsWith('/assets/catalog.json')) catalog += child + '\n' + fs.readFile(child, {encoding: 'utf8'});
        }
      }
    };
    visit('/');
    return {catalog, files};
  });
}

async function waitForProject(page, message, predicate) {
  const deadline = Date.now() + TIME_LIMIT;
  while (Date.now() < deadline) {
    const project = await readProject(page);
    if (predicate(project)) return project;
    await page.waitForTimeout(100);
  }
  assert.fail(message);
}

export async function qualifyImportFrames({browser, canvas, frames, importScene, open, output, previewScene, rendered,
  startPreviewedImport, report}) {
  const page = await browser.newPage({viewport: {width: 1440, height: 1000}});
  await exposeEditor(page);
  await traceWorldActions(page);
  await page.addInitScript(() => {
    globalThis.qaHeldCompletions = [];
    const wait = GPUQueue.prototype.onSubmittedWorkDone;
    GPUQueue.prototype.onSubmittedWorkDone = function () {
      const done = wait.call(this);
      if (!globalThis.qaShouldHoldCompletions) return done;
      return new Promise(release => globalThis.qaHeldCompletions.push(release)).then(() => done);
    };
  });
  await open(page);
  await publishImport(page, () => importScene(page));
  await rendered(page);
  const first = await waitForProject(page, 'The first import publishes a catalog', project => project.catalog !== '');
  await previewScene(page, SECOND_SCENE, {hasImportReport: true});
  const previewed = await readProject(page);
  assert.equal(previewed.catalog, first.catalog, 'An import plan must not publish');

  // Leave one frame of the first scene in flight.
  const box = await canvas(page).boundingBox();
  await page.evaluate(() => { globalThis.qaShouldHoldCompletions = true; });
  await page.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
  await page.mouse.wheel(0, -160);
  await page.waitForFunction(() => globalThis.qaHeldCompletions.length > 0, null, {timeout: TIME_LIMIT});
  await startPreviewedImport(page);
  await waitForProject(page, 'The second import writes its artifacts', project => project.files > previewed.files);
  // The candidate is decoded and handed to the viewport on later event-loop turns, without a page signal.
  await page.waitForTimeout(3000);

  // Finish only that frame; whatever the second scene submits next is held in its turn.
  const released = await page.evaluate(() => {
    const held = globalThis.qaHeldCompletions.splice(0);
    held.forEach(release => release());
    return held.length;
  });
  await page.waitForFunction(() => globalThis.qaHeldCompletions.length > 0, null, {timeout: TIME_LIMIT});
  await page.waitForTimeout(1000);
  assert.equal((await readProject(page)).catalog, first.catalog,
    'A completed frame of the first scene must not publish the second import');
  await page.screenshot({path: resolve(output, 'import-frame-held.png')});

  const before = await frames(page);
  await page.evaluate(() => {
    globalThis.qaShouldHoldCompletions = false;
    globalThis.qaHeldCompletions.splice(0).forEach(release => release());
  });
  await waitForProject(page, 'The second import publishes on its own frame',
    project => project.catalog !== first.catalog);
  await rendered(page, before);
  await page.screenshot({path: resolve(output, 'import-frame-committed.png')});
  report.importFrames = {releasedCompletions: released};
  report.cases.push('A late frame of the previous scene does not publish an import; its own frame does');
  await page.close();
}
