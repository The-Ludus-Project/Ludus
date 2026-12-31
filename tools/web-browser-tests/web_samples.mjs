// Qualify the actual packaged sample players in a real browser, including pixels.
import assert from 'node:assert/strict';
import {createServer} from 'node:http';
import {readFile, mkdir, writeFile} from 'node:fs/promises';
import {extname, resolve, sep} from 'node:path';
import {chromium} from 'playwright';
import {PNG} from 'pngjs';

const root = resolve(process.argv[2] || '../../out/editor-pages');
const output = resolve(process.argv[3] || '../../out/web-sample-qa');
const samples = process.argv.slice(4);
if (!samples.length) samples.push('cornell-box', 'live-edit-game', 'scripted-game');
await mkdir(output, {recursive: true});
const contentTypes = {'.wasm': 'application/wasm', '.js': 'text/javascript', '.css': 'text/css'};
const server = createServer(async (request, response) => {
  const pathname = new URL(request.url, 'http://localhost').pathname;
  const file = resolve(root, '.' + (pathname.endsWith('/') ? pathname + 'index.html' : pathname));
  if (!file.startsWith(root + sep)) { response.writeHead(403).end(); return; }
  try {
    const bytes = await readFile(file);
    const type = contentTypes[extname(file)] || 'text/html';
    response.writeHead(200, {'Content-Type': type}).end(bytes);
  } catch { response.writeHead(404).end(); }
});
await new Promise(done => server.listen(0, '127.0.0.1', done));
const browser = await chromium.launch({
  executablePath: process.env.LUDUS_QA_BROWSER || undefined,
  args: ['--enable-unsafe-webgpu', '--enable-features=Vulkan',
    '--use-webgpu-adapter=swiftshader', '--use-angle=swiftshader',
    '--use-vulkan=swiftshader', '--disable-vulkan-surface', '--enable-unsafe-swiftshader'],
});
async function shot(page, name) {
  const box = await page.locator('canvas').boundingBox();
  const bytes = await page.screenshot({clip: box});
  await writeFile(resolve(output, name + '.png'), bytes);
  const png = PNG.sync.read(bytes);
  const offset = (Math.floor(png.height / 2) * png.width + Math.floor(png.width / 2)) * 4;
  return {png, pixel: [...png.data.slice(offset, offset + 3)]};
}
const layoutSizes = [[320, 568], [375, 667], [640, 720], [1000, 760]];

// The shipped-build notice can wrap independently of the controls inside the player.
async function checkEditorDialog(sample) {
  const page = await browser.newPage();
  // Exercise the packaged shell and its real Play handler without starting Qt or the game.
  for (const asset of ['ludus_editor.js', 'qtloader.js', 'game.js']) {
    await page.route('**/' + asset, route => route.abort());
  }
  await page.goto(`http://127.0.0.1:${server.address().port}/index.html`);
  const dialog = page.locator('#web-player');
  assert.equal(await dialog.isVisible(), false, 'The player should be hidden until Play');
  await page.evaluate(id => globalThis.ludusPlaySample(id), sample);
  const player = page.frameLocator('#web-player-frame');
  const canvas = player.locator('#canvas');
  await canvas.waitFor();
  await dialog.getByRole('button', {name: 'Stop and close'}).waitFor();
  await dialog.locator('#web-player-title').waitFor();
  await dialog.locator('p').waitFor();
  if (sample !== 'cornell-box') await player.locator('#pause').evaluate(button => { button.hidden = false; });
  for (const [width, height] of layoutSizes) {
    await page.setViewportSize({width, height});
    for (const fontSize of ['', '20px']) {
      await page.evaluate(size => document.body.style.fontSize = size, fontSize);
      const label = `${sample} dialog at ${width}x${height}, ${fontSize || 'default'} text`;
      const layout = await dialog.evaluate(element => {
        const bounds = element.getBoundingClientRect();
        const frame = element.querySelector('iframe').getBoundingClientRect();
        const notice = element.querySelector('p').getBoundingClientRect();
        const style = getComputedStyle(element);
        return {
          fits: bounds.left >= 0 && bounds.top >= 0 && bounds.right <= innerWidth && bounds.bottom <= innerHeight,
          overflow: Math.max(element.scrollWidth - element.clientWidth, element.scrollHeight - element.clientHeight),
          belowNotice: frame.top >= notice.bottom,
          spare: bounds.bottom - parseFloat(style.borderBottomWidth) - parseFloat(style.paddingBottom) - frame.bottom,
          frameHeight: frame.height,
        };
      });
      assert.ok(layout.fits, label + ' leaves the viewport');
      assert.equal(layout.overflow, 0, label + ' needs scrolling');
      assert.ok(layout.belowNotice && Math.abs(layout.spare) <= 1, label + ' must fill the space below the notice');
      const box = await canvas.boundingBox();
      assert.ok(box && box.height >= layout.frameHeight / 2 && box.y + box.height <= height, label + ' hides the canvas');
    }
  }
  await canvas.focus();
  await page.keyboard.press('Escape');
  await dialog.waitFor({state: 'hidden'});
  await page.waitForFunction(() => document.getElementById('web-player-frame').src === 'about:blank');
  await page.close();
  console.log('PASS', sample, 'editor dialog');
}

// The whole canvas stays on the page when the controls and instructions wrap in a narrow window.
async function checkLayout(sample) {
  const page = await browser.newPage();
  // Layout does not need the game; without it the check takes no GPU time.
  await page.route('**/game.js', route => route.abort());
  await page.goto(`http://127.0.0.1:${server.address().port}/players/${sample}/index.html`, {waitUntil: 'load', timeout: 60000});
  await page.evaluate(() => { document.getElementById('pause').hidden = false; });
  for (const [width, height] of layoutSizes) {
    await page.setViewportSize({width, height});
    const layout = await page.evaluate(() => ({
      hidden: document.documentElement.scrollHeight - innerHeight,
      canvas: document.getElementById('canvas').getBoundingClientRect().height,
    }));
    assert.ok(layout.hidden <= 0, `${sample} hides ${layout.hidden} px at ${width}x${height}`);
    assert.ok(layout.canvas >= height / 2, `${sample} canvas is only ${layout.canvas} px tall at ${width}x${height}`);
  }
  await page.close();
  console.log('PASS', sample, 'layout');
}
try {
  for (const sample of samples) await checkLayout(sample);
  for (const sample of samples) await checkEditorDialog(sample);
  for (const sample of samples) for (const backend of ['auto', 'webgl']) {
    // Cornell's direct-light shader is deliberately expensive. Keep software
    // GPU qualification bounded while still checking the actual lit scene.
    const viewport = sample === 'cornell-box' ? {width: 400, height: 400} : {width: 1000, height: 760};
    const page = await browser.newPage({viewport});
    if (backend === 'webgl') await page.addInitScript(() => Object.defineProperty(navigator, 'gpu', {value: undefined}));
    const name = sample + '-' + backend;
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    page.on('console', message => console.log(name, message.type(), message.text()));
    await page.goto(`http://127.0.0.1:${server.address().port}/players/${sample}/index.html`, {waitUntil: 'domcontentloaded', timeout: 60000});
    await page.waitForFunction(() => document.getElementById('status').dataset.state === 'playing' &&
      Number(document.getElementById('status').dataset.frames) >= 3, undefined, {timeout: 60000});
    // Submission precedes browser composition. Let the compositor present the
    // completed frames before inspecting the canvas region.
    await page.evaluate(() => new Promise(done => requestAnimationFrame(() => requestAnimationFrame(done))));
    const first = await shot(page, name + '-playing');
    if (sample === 'scripted-game') {
      assert.ok(first.pixel[2] > first.pixel[0], 'World load must resolve the named door and material and add the finish blue');
    }
    if (sample === 'cornell-box') {
      const colors = new Set();
      for (let index = 0; index < first.png.data.length; index += 256) colors.add(first.png.data.subarray(index, index + 3).toString('hex'));
      console.log(name, {width: first.png.width, height: first.png.height, colors: colors.size, center: first.pixel});
      assert.ok(colors.size > 20, 'Cornell must render a lit scene, not an empty/clear canvas');
    } else {
      await page.locator('#pause').click();
      await page.waitForFunction(() => document.getElementById('status').dataset.state === 'paused');
      const frames = () => page.locator('#status').evaluate(status => Number(status.dataset.frames));
      const pausedFrames = await frames();
      const frozen = await shot(page, name + '-paused');
      await page.waitForTimeout(350);
      assert.deepEqual((await shot(page, name + '-still-paused')).pixel, frozen.pixel);
      assert.equal(await frames(), pausedFrames, name + ' kept presenting while paused');

      // A new backing size needs a fresh copy of the paused image, then presentation should stop again.
      await page.setViewportSize({width: 800, height: 600});
      await page.waitForFunction(before => {
        const status = document.getElementById('status');
        return status.dataset.state === 'paused' && Number(status.dataset.frames) > before;
      }, pausedFrames);
      const resizedFrames = await frames();
      await page.waitForTimeout(350);
      assert.deepEqual((await shot(page, name + '-resized-paused')).pixel, frozen.pixel);
      assert.equal(await frames(), resizedFrames, name + ' kept presenting after resize');
      await page.locator('#pause').click();
      await page.waitForFunction(() => document.getElementById('status').dataset.state === 'playing');
      if (sample === 'scripted-game') {
        await page.locator('canvas').click();
        // The authored contract requires two interactions before opening.
        for (let interaction = 0; interaction < 2; ++interaction) {
          await page.keyboard.down('Space');
          await page.waitForTimeout(100);
          await page.keyboard.up('Space');
          await page.waitForTimeout(150);
        }
        const changed = await shot(page, name + '-interaction');
        assert.ok(changed.pixel[1] > changed.pixel[0] + 50, 'Two Space presses must invoke the real Luau interaction and turn the scene green');
      } else {
        await page.waitForTimeout(350);
        assert.notDeepEqual((await shot(page, name + '-resumed')).pixel, frozen.pixel);
      }
    }
    assert.deepEqual(errors, []);
    await page.locator('#restart').click();
    await page.waitForFunction(() => document.getElementById('status').dataset.state === 'playing');
    await page.close();
    console.log('PASS', name, 'rendering, controls and restart');
  }
} finally {
  await browser.close();
  await new Promise(done => server.close(done));
}
