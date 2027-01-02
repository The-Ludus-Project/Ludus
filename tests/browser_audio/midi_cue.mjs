// Stream one packaged Music source through the existing browser audio page and
// compare the live AudioWorklet output with the packaged PCM.
//
// Usage: midi_cue.mjs BROWSER_PACKAGE CONTENT_PACKAGE
// The content package must hold music/theme with a loop of at most 32,768 frames.
// Set LUDUS_AUDIO_HOLD_MS to keep playing for an external recording.
import assert from 'node:assert/strict';
import {createServer} from 'node:http';
import {readFile} from 'node:fs/promises';
import {extname, join, normalize, resolve, sep} from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';

const root = fileURLToPath(new URL('../../', import.meta.url));
const [page, content] = process.argv.slice(2).map(path => resolve(path));
const playwrightPath = process.env.PLAYWRIGHT_MODULE ||
  join(root, 'out/host-tools/browser-audio-tests/node_modules/playwright/index.mjs');
const {chromium} = await import(pathToFileURL(resolve(playwrightPath)));
const captureFrames = 32768;
const types = {'.html': 'text/html', '.js': 'text/javascript', '.wasm': 'application/wasm',
  '.json': 'application/json', '.wav': 'audio/wav'};

const catalog = JSON.parse(await readFile(join(content, 'catalog.json'), 'utf8'));
const find = id => catalog.resources.find(row => row.id === id).path;
const theme = JSON.parse(await readFile(join(content, find('music/theme')), 'utf8'));
const audio = await readFile(join(content, find(theme.source)));
const headerBytes = 44;
const pcm = new Int16Array(audio.buffer.slice(audio.byteOffset + headerBytes, audio.byteOffset + audio.length));
const {begin_frame: begin, end_frame: end} = theme.loop;
assert.ok(theme.loop.enabled && end - begin <= captureFrames, 'Use a cue with a short loop');

// The content package supplies documents and audio. The page supplies everything else.
const server = createServer(async (request, response) => {
  const path = normalize(decodeURIComponent(new URL(request.url, 'http://localhost').pathname)).slice(1) || 'index.html';
  const owner = ['.json', '.wav'].includes(extname(path)) ? content : page;
  const file = resolve(owner, path);
  try {
    assert.ok(file.startsWith(owner + sep));
    const body = await readFile(file);
    response.writeHead(200, {'Content-Type': types[extname(path)] ?? 'application/octet-stream',
      'Content-Length': body.length, 'Cross-Origin-Opener-Policy': 'same-origin',
      'Cross-Origin-Embedder-Policy': 'require-corp', 'Cross-Origin-Resource-Policy': 'same-origin'});
    response.end(body);
  } catch {
    response.writeHead(404).end();
  }
});
await new Promise(done => server.listen(0, '127.0.0.1', done));

// Headless Chromium mutes its device output by default.
const browser = await chromium.launch({ignoreDefaultArgs: ['--mute-audio']});
try {
  const tab = await browser.newPage();
  const failures = [];
  tab.on('pageerror', error => failures.push(error.message));
  await tab.goto(`http://127.0.0.1:${server.address().port}/?verify`);
  await tab.locator('#rate').selectOption('48000');
  await tab.locator('#start').click();
  await tab.waitForFunction(() => audioEvidence.state() === 1);
  assert.equal(await tab.evaluate(async () => {
    await audioEvidence.prepareStream();
    return audioEvidence.playStream();
  }), 'Ok');
  const started = await tab.evaluate(() => audioEvidence.getFrame());
  // Wait until every captured frame lies inside the repeated loop.
  await tab.waitForFunction(target => audioEvidence.getFrame() > target, started + end + captureFrames + 48000);
  const capture = await tab.evaluate(frames => audioEvidence.capture(audioEvidence.generation(), frames), captureFrames);
  await tab.waitForTimeout(Number(process.env.LUDUS_AUDIO_HOLD_MS ?? 0));
  const length = end - begin;
  let best = {error: Infinity};
  for (let phase = 0; phase < length; ++phase) {
    let error = 0;
    for (let frame = 0; frame < captureFrames && error < best.error; ++frame) {
      const source = 2 * (begin + (phase + frame) % length);
      error = Math.max(error, Math.abs(capture.left[frame] - pcm[source] / 32768),
        Math.abs(capture.right[frame] - pcm[source + 1] / 32768));
    }
    if (error < best.error) best = {error, phase};
  }
  const peak = Math.max(...capture.left.map(Math.abs));
  const starvations = await tab.evaluate(() => audioEvidence.starvations());
  console.log(JSON.stringify({browser: browser.version(), frames: captureFrames, loop: length, ...best, peak,
    gaps: capture.gaps, starvations}));
  assert.deepEqual(failures, []);
  assert.ok(peak > 0.05, 'The browser output is silent');
  assert.equal(capture.gaps + starvations, 0, 'The browser output dropped frames');
  assert.ok(best.error < 1e-4, 'The browser output differs from the packaged PCM');
} finally {
  await browser.close();
  server.close();
}
