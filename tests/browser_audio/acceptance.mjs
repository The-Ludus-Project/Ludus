import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {mkdir, readFile, writeFile} from 'node:fs/promises';
import {platform, release, arch} from 'node:os';
import {join, resolve} from 'node:path';
import {createInterface} from 'node:readline';
import {fileURLToPath, pathToFileURL} from 'node:url';

const root = fileURLToPath(new URL('../../', import.meta.url));
const defaultPackage = join(root, 'out/build/web-emscripten-audio-development/apps/browser_audio/package');
const [browserName = 'all', directory = defaultPackage,
  results = join(root, 'out/browser-audio-evidence')] = process.argv.slice(2);
const names = browserName === 'all' ? ['chromium', 'firefox'] : [browserName];
const packageManifest = JSON.parse(await readFile(join(directory, 'manifest.json'), 'utf8'));
const playwrightPath = process.env.PLAYWRIGHT_MODULE ||
  join(root, 'out/host-tools/browser-audio-tests/node_modules/playwright/index.mjs');
const playwright = await import(pathToFileURL(resolve(playwrightPath)));
const normalTimeout = 15000;

async function serve(isolated) {
  const command = join(root, 'scripts/serve-browser-audio');
  const args = ['--directory', resolve(directory), '--port', '0'];
  if (!isolated) args.push('--without-isolation');
  const process = spawn(command, args, {stdio: ['ignore', 'pipe', 'pipe']});
  const lines = createInterface({input: process.stdout});
  const endpoint = await new Promise((resolve, reject) => {
    lines.once('line', resolve);
    process.once('error', reject);
    process.once('exit', code => reject(new Error(`Fixture server exited with ${code}`)));
    process.stderr.on('data', data => {
      if (!data.toString().includes(' HTTP/')) console.error(data.toString());
    });
  });
  return {endpoint, close: () => process.kill()};
}

function rms(samples) {
  return Math.sqrt(samples.reduce((total, sample) => total + sample ** 2, 0) / samples.length);
}

// Fit independent phase and level at the generated tone's exact frequency.
// Residual RMS detects discontinuities, gaps, and injected content at other
// frequencies. A separate correlation compares phase across captures.
function signal(samples, frequency, rate) {
  let sine = 0;
  let cosine = 0;
  for (let index = 0; index < samples.length; ++index) {
    const angle = 2 * Math.PI * frequency * index / rate;
    sine += samples[index] * Math.sin(angle);
    cosine += samples[index] * Math.cos(angle);
  }
  const amplitude = Math.hypot(sine, cosine) * 2 / samples.length;
  const phase = Math.atan2(cosine, sine);
  const residual = rms(samples.map((sample, index) =>
    sample - amplitude * Math.sin(2 * Math.PI * frequency * index / rate + phase)));
  return {amplitude, phase, residual};
}

function checkTone(capture, {rate, frequency = 440, amplitude = 0.25, channel = 'left', tolerance = 0.013}) {
  const result = signal(capture[channel].slice(-rate / 20), frequency, rate);
  assert.ok(Math.abs(result.amplitude - amplitude) < tolerance,
    `Expected ${amplitude} at ${frequency} Hz in ${channel}, got ${JSON.stringify(result)}`);
  assert.ok(result.residual < 0.012, `Signal discontinuity ${JSON.stringify(result)}`);
  return result;
}

function checkPhase(before, after, first, second, rate) {
  const elapsed = after.end - before.end;
  const delta = second.phase - first.phase - elapsed * 2 * Math.PI * 440 / rate;
  assert.ok(Math.abs(Math.atan2(Math.sin(delta), Math.cos(delta))) < 0.12, 'Resident loop lost phase continuity');
}

function verifyRetirement(events, generation) {
  const lifecycle = events.filter(event => event.generation === generation).map(event => event.event);
  for (const [acquire, retire] of [['context-acquired','context-closed'], ['node-acquired','node-retired'],
     ['worker-acquired','worker-retired']]) {
    const opened = lifecycle.filter(name => name === acquire).length;
    assert.ok(opened <= 1);
    assert.equal(lifecycle.filter(name => name === retire).length, opened, `${retire} count`);
    if (opened) assert.ok(lifecycle.indexOf(retire) > lifecycle.indexOf(acquire));
  }
  assert.equal(lifecycle.filter(name => name === 'storage-retired').length, 1);
  assert.equal(lifecycle.at(-1), 'storage-retired');
  return lifecycle;
}

async function testBrowser(name, isolated, unisolated, report) {
  const browser = await playwright[name].launch();
  report.version = browser.version();
  const page = await browser.newPage();
  const failures = [];
  page.on('pageerror', error => failures.push(error.message));
  page.on('console', message => {
    if (message.type() === 'error') failures.push(message.text());
  });
  const run = (fn, value) => page.evaluate(fn, value);
  const until = (fn, value) => page.waitForFunction(fn, value, {timeout: normalTimeout});
  const currentEvents = () => run(() => audioEvidence.events);
  const current = () => run(() => audioEvidence.generation());
  const capture = (generation, frames = 4800) => run(
    ({generation, frames}) => audioEvidence.capture(generation, frames), {generation, frames});
  const waitFrames = async (generation, frames) => {
    const {end} = await capture(generation, 1);
    await until(({generation, end, frames}) => audioEvidence.capture(generation, 1).end >= end + frames,
      {generation, end, frames});
  };
  async function start(rate) {
    await page.locator('#rate').selectOption(String(rate));
    await page.locator('#start').click();
    await until(() => audioEvidence.state() === 1);
    assert.equal(await run(() => audioEvidence.getRate()), rate);
    return current();
  }
  async function close() {
    await page.locator('#close').click();
    await until(() => audioEvidence.closeStatus() === 'Ok');
  }
  async function loop(generation, rate) {
    const sourceGeneration = await run(() => audioEvidence.prepare(0));
    assert.equal(await run(() => audioEvidence.play(0)), 'Ok');
    await waitFrames(generation, rate / 8);
    const baseline = await capture(generation, rate / 10);
    const tone = checkTone(baseline, {rate});
    assert.ok(rms(baseline.right) < 0.001, 'Hard-left music leaked into right output');
    return {sourceGeneration, tone, firstValidatedCapture: {begin: baseline.begin, end: baseline.end}};
  }
  try {
    await page.goto(unisolated);
    await page.getByText(/needs AudioWorklet and HTTPS or localhost/).waitFor();
    report.missingIsolation = true;
    await page.goto(isolated);
    await page.locator('#start').click();
    await page.locator('#status').getByText(/Ready/).waitFor();
    await page.locator('#music').click();
    await page.locator('#action').getByText('Ok').waitFor();
    await page.locator('#close').click();
    await page.locator('#status').getByText(/Closed/).waitFor();
    report.ordinaryDemo = true;
    await page.goto(`${isolated}/?verify`);
    await until(() => globalThis.audioEvidence);
    await run(() => document.querySelector('#start').click());
    assert.equal(await run(() => audioEvidence.state()), 3, 'Synthetic event started the audio device');
    assert.equal(await run(() => audioEvidence.events.length), 0, 'Synthetic event acquired a browser context');
    const rate = 48000;
    const generation = await start(rate);
    report.normal = {generation, failures, ...(await loop(generation, rate))};
    // Faults supplement the real package requests. Redirect a catalog entry to
    // a genuinely missing file, then to real non-audio bytes on the same server.
    async function rejectReplacement(path, handler, reason) {
      await page.route(`**/${path}`, handler, {times: 1});
      await assert.rejects(run(() => audioEvidence.prepare(0)), reason);
      assert.equal(await run(() => audioEvidence.sourceGenerations[0]), report.normal.sourceGeneration);
    }
    const catalog = JSON.parse(await readFile(join(directory, 'catalog.json'), 'utf8'));
    const theme = JSON.parse(await readFile(join(directory, 'theme.json'), 'utf8'));
    for (const [path, reason] of [['missing.wav', /HTTP 404/], ['index.html', /DecodeError/]]) {
      const resources = catalog.resources.map(entry => entry.id === theme.source ? {...entry, path} : entry);
      await rejectReplacement('catalog.json', route => route.fulfill({json: {...catalog, resources}}), reason);
    }
    await rejectReplacement('music.wav', route => route.abort(), /download failed/);
    for (const change of [{id: 'music/other'}, {version: 2}, {source: 'sound/impact'}, {bus: 'unknown'}]) {
      await rejectReplacement('theme.json', route => route.fulfill({json: {...theme, ...change}}), /Invalid theme.json/);
    }
    const documentLimit = await run(() => audioEvidence.engine._GetDocumentLimit());
    await rejectReplacement('catalog.json', route => route.fulfill({body: ' '.repeat(documentLimit + 1)}), /exceeds/);
    report.rollback = {sourceGeneration: report.normal.sourceGeneration, documentLimit};

    const stalled = await run(generation => {
      const before = audioEvidence.capture(generation, 4800);
      const finish = performance.now() + 220;
      while (performance.now() < finish) {
        // Hold this page thread without stopping the independent audio timeline.
      }
      return {before, after: audioEvidence.capture(generation, 4800)};
    }, generation);
    const first = checkTone(stalled.before, {rate});
    const second = checkTone(stalled.after, {rate});
    checkPhase(stalled.before, stalled.after, first, second, rate);
    assert.ok(stalled.after.end - stalled.before.end > rate / 10, 'Worklet halted during page stall');
    report.mainStall = {frames: stalled.after.end - stalled.before.end, quanta: stalled.after.quanta - stalled.before.quanta,
      gaps: stalled.after.gaps - stalled.before.gaps, tone: second};

    await run(() => {
      audioEvidence.holdWorker();
      globalThis.secondSource = audioEvidence.prepare(1);
    });
    await until(() => audioEvidence.isWorkerHeld());
    assert.equal(await run(() => audioEvidence.sourceGenerations[1]), 0);
    assert.notEqual(await run(() => audioEvidence.play(1, 1)), 'Ok');
    const beforeWorker = await capture(generation);
    await waitFrames(generation, rate / 8);
    const afterWorker = await capture(generation);
    const firstWorker = checkTone(beforeWorker, {rate});
    const secondWorker = checkTone(afterWorker, {rate});
    checkPhase(beforeWorker, afterWorker, firstWorker, secondWorker, rate);
    assert.ok(rms(afterWorker.right) < 0.001, 'Pending effect produced output');
    await run(() => audioEvidence.releaseWorker());
    const sourceGeneration = await run(() => globalThis.secondSource);
    assert.equal(await run(() => audioEvidence.play(1, 1)), 'Ok');
    await waitFrames(generation, rate / 8);
    report.workerStall = {frames: afterWorker.end - beforeWorker.end, sourceGeneration,
      gaps: afterWorker.gaps - beforeWorker.gaps, tone: secondWorker,
      recovered: checkTone(await capture(generation), {rate, channel: 'right', frequency: 880, amplitude: 0.0625})};

    await run(() => audioEvidence.suspend());
    await until(() => audioEvidence.state() === 2);
    const frozen = await run(() => audioEvidence.getFrame());
    await new Promise(resolve => setTimeout(resolve, 130));
    assert.equal(await run(() => audioEvidence.getFrame()), frozen);
    assert.equal(await run(() => audioEvidence.play(0)), 'Suspended');
    await page.locator('#start').click();
    await until(() => audioEvidence.state() === 1);
    await waitFrames(generation, rate / 10);
    checkTone(await capture(generation), {rate});
    report.suspension = {frozen, resumed: await run(() => audioEvidence.getFrame()),
      effect: checkTone(await capture(generation), {rate, channel: 'right', frequency: 880, amplitude: 0.0625})};

    const ringStart = await run(() => {
      const capacity = audioEvidence.commandCapacity();
      const count = capacity - 1 - (audioEvidence.appliedCommands() % capacity);
      return {capacity, count, start: audioEvidence.appliedCommands(), result: audioEvidence.publishGains(count, 1, false)};
    });
    assert.equal(ringStart.result, 'Ok');
    await until(target => audioEvidence.appliedCommands() === target, ringStart.start + ringStart.count);
    const wrap = await run(generation => {
      const before = audioEvidence.capture(generation, 4800);
      audioEvidence.holdNextPublication();
      const result = audioEvidence.publishGains(2, 0.5);
      return {before, result, held: audioEvidence.capture(generation, 4800)};
    }, generation);
    assert.equal(wrap.result, 'Ok');
    assert.ok(wrap.held.end - wrap.before.end > rate / 12);
    // The last quantum can legally cross after the owner returns from the gate.
    const unpublished = {...wrap.held, left: wrap.held.left.slice(0, -512)};
    checkTone(unpublished, {rate});
    await waitFrames(generation, rate / 10);
    checkTone(await capture(generation), {rate, amplitude: 0.125});

    const held = await run(() => {
      audioEvidence.setConsumerHold(true);
      const before = audioEvidence.appliedCommands();
      const second = audioEvidence.publishGains(2, 0.25);
      const fill = audioEvidence.publishGains(audioEvidence.commandCapacity() - 2, 1, false);
      const extra = audioEvidence.publishGains(1, 1);
      return {before, second, fill, extra};
    });
    assert.deepEqual([held.second, held.fill, held.extra], ['Ok', 'Ok', 'QueueFull']);
    await waitFrames(generation, rate / 10);
    assert.equal(await run(() => audioEvidence.appliedCommands()), held.before);
    assert.equal(await run(() => audioEvidence.commandRoom()), 0);
    checkTone(await capture(generation), {rate, amplitude: 0.125});
    await run(() => audioEvidence.setConsumerHold(false));
    await until(target => audioEvidence.appliedCommands() === target, held.before + ringStart.capacity);
    assert.equal(await run(() => audioEvidence.commandRoom()), ringStart.capacity);
    await waitFrames(generation, rate / 10);
    report.ring = {start: ringStart, wrapFrames: wrap.held.end - wrap.before.end, held,
      applied: await run(() => audioEvidence.appliedCommands()),
      tone: checkTone(await capture(generation), {rate, amplitude: 0.0625})};

    assert.equal(await run(() => audioEvidence.publishGains(1, 1)), 'Ok');
    await waitFrames(generation, rate / 10);
    checkTone(await capture(generation), {rate});

    report.playRates = [];
    for (const speed of [0.5, 2, 1]) {
      await run(() => audioEvidence.engine._StopPlayback());
      await waitFrames(generation, rate / 10);
      assert.equal(await run(speed => audioEvidence.play(0, -1, speed), speed), 'Ok');
      await waitFrames(generation, rate / 8);
      report.playRates.push({speed, ...checkTone(await capture(generation), {rate, frequency: 440 * speed})});
    }

    // Basiri et al., Chaos Engineering (IEEE Software, 2016), informed the
    // steady PCM control and single live processor failure.
    // https://arxiv.org/abs/1702.05843
    const renderBeforeError = await run(() => audioEvidence.getFrame());
    await run(() => audioEvidence.triggerProcessorError());
    await until(() => audioEvidence.state() === 5);
    assert.equal(await run(() => audioEvidence.status()), 'DeviceError');
    const renderAfterError = await run(() => audioEvidence.getFrame());
    await waitFrames(generation, rate / 10);
    const quiet = await capture(generation);
    assert.ok(rms(quiet.left) < 0.001 && rms(quiet.right) < 0.001);
    assert.equal(await run(() => audioEvidence.getFrame()), renderAfterError);
    assert.notEqual(await run(() => audioEvidence.play(0)), 'Ok');
    report.processorError = {generation, renderBeforeError, renderAfterError, tapFrame: quiet.end};
    await close();
    report.normal.retirement = verifyRetirement(await currentEvents(), generation);
    assert.equal(await run(() => audioEvidence.status()), 'DeviceError');

    const recovery = await start(44100);
    assert.ok(recovery > generation);
    report.recovery = {generation: recovery, ...(await loop(recovery, 44100))};
    await run(() => audioEvidence.engine._StopPlayback());
    await waitFrames(recovery, 44100 / 10);
    const streamSourceGeneration = await run(() => audioEvidence.prepareStream());
    assert.equal(await run(() => audioEvidence.playStream()), 'Ok');
    await waitFrames(recovery, 44100);
    const streamed = await capture(recovery, 4410);
    report.stream = {sourceGeneration: streamSourceGeneration, starvations: await run(() => audioEvidence.starvations()),
      left: checkTone(streamed, {rate: 44100}), right: checkTone(streamed, {rate: 44100, channel: 'right'})};
    assert.equal(report.stream.starvations, 0);
    await run(() => audioEvidence.suspend());
    await until(() => audioEvidence.state() === 2);
    await close();
    report.recovery.retirement = verifyRetirement(await currentEvents(), recovery);

    await run(() => audioEvidence.failAfterBoot());
    await page.locator('#start').click();
    await until(() => audioEvidence.state() === 5);
    const failedGeneration = await current();
    assert.equal(await run(() => audioEvidence.status()), 'DeviceError');
    await page.locator('#close').click();
    await until(generation => audioEvidence.events.some(
      item => item.generation === generation && item.event === 'context-closed'), failedGeneration);
    assert.equal(await run(() => audioEvidence.closeStatus()), 'Pending');
    await run(() => audioEvidence.releaseLateBoot());
    await until(() => audioEvidence.closeStatus() === 'Ok');
    const partialEvents = await currentEvents();
    const partial = verifyRetirement(partialEvents, failedGeneration);
    assert.equal(partial.filter(event => event === 'failure').length, 1);
    assert.ok(partial.indexOf('late-worklet-completion') > partial.indexOf('closing'));
    assert.ok(!partial.includes('worklet-ready'));
    assert.equal(await run(() => audioEvidence.getFrame()), 0);
    assert.equal(await run(() => audioEvidence.status()), 'DeviceError');
    report.partialSetup = {generation: failedGeneration, events: partialEvents.filter(item => item.generation === failedGeneration)};

    const fetching = await start(rate);
    let releaseDownload;
    const holdDownload = new Promise(resolve => { releaseDownload = resolve; });
    const requested = page.waitForRequest('**/effect.flac', {timeout: normalTimeout});
    await page.route('**/effect.flac', async route => {
      await holdDownload;
      await route.continue();
    }, {times: 1});
    await run(() => {
      globalThis.cancelledDownload = audioEvidence.prepare(1).catch(error => error.message);
    });
    await requested;
    await assert.rejects(run(() => audioEvidence.prepare(0)), /already being prepared/);
    await close();
    assert.match(await run(() => globalThis.cancelledDownload), /cancelled/);
    releaseDownload();
    assert.deepEqual(await run(() => audioEvidence.sourceGenerations), [0, 0]);
    report.pendingFetchClose = {generation: fetching, retirement: verifyRetirement(await currentEvents(), fetching)};

    const retiringWorker = await start(rate);
    const retry = await run(() => audioEvidence.prepare(1));
    assert.equal(await run(() => audioEvidence.play(1, 1)), 'Ok');
    await waitFrames(retiringWorker, rate / 8);
    report.fetchRecovery = {generation: retiringWorker, sourceGeneration: retry,
      tone: checkTone(await capture(retiringWorker), {rate, channel: 'right', frequency: 880, amplitude: 0.0625})};
    await run(() => {
      audioEvidence.holdWorker();
      globalThis.cancelledSource = audioEvidence.prepare(0).catch(error => error.message);
    });
    await until(() => audioEvidence.isWorkerHeld());
    await page.locator('#close').click();
    await until(generation => audioEvidence.events.some(
      item => item.generation === generation && item.event === 'context-closed'), retiringWorker);
    assert.equal(await run(() => audioEvidence.closeStatus()), 'Pending');
    await run(() => audioEvidence.releaseWorker());
    await until(() => audioEvidence.closeStatus() === 'Ok');
    assert.match(await run(() => globalThis.cancelledSource), /cancelled/);
    report.pendingWorkerClose = {generation: retiringWorker,
      retirement: verifyRetirement(await currentEvents(), retiringWorker)};

    const loadResults = [];
    for (const probe of [false, true]) {
      if (probe) await run(() => audioEvidence.enableStackProbe());
      const loadGeneration = await start(rate);
      assert.ok(loadGeneration > failedGeneration);
      const baseline = await loop(loadGeneration, rate);
      await run(() => audioEvidence.engine._StopPlayback());
      await waitFrames(loadGeneration, rate / 12);
      assert.ok(rms((await capture(loadGeneration, rate / 20)).left) < 0.001);
      assert.equal(await run(() => audioEvidence.loadMaximumVoices()), 'Ok');
      await until(() => audioEvidence.mixedVoices() === 56);
      await waitFrames(loadGeneration, rate / 5);
      const timing = await run(async generation => {
        const before = audioEvidence.capture(generation, 1);
        const start = performance.now();
        await new Promise(resolve => setTimeout(resolve, 250));
        return {before, after: audioEvidence.capture(generation, 2400), milliseconds: performance.now() - start};
      }, loadGeneration);
      assert.ok(rms(timing.after.left) > 0.018, 'The maximum admitted group produced no signal');
      assert.ok(timing.after.end - timing.before.end > rate / 9, 'Maximum admitted load missed sustained playback');
      await close();
      const events = await currentEvents();
      const measured = events.find(item => item.generation === loadGeneration && item.event === 'stack-observed')?.value;
      if (probe) {
        assert.ok(measured.observedBytes > 0);
        assert.ok(measured.observedBytes + measured.threadLocalBytes < measured.reservation / 2);
      }
      loadResults.push({generation: loadGeneration, baseline, quanta: timing.after.quanta - timing.before.quanta,
        frames: timing.after.end - timing.before.end, milliseconds: timing.milliseconds,
        gaps: timing.after.gaps - timing.before.gaps, rms: rms(timing.after.left), measured,
        retirement: verifyRetirement(events, loadGeneration)});
    }
    report.maximumLoad = loadResults;
    report.acquisitions = await run(() => audioEvidence.acquisitions);
    const bytes = path => packageManifest.files.find(file => file.path === path).bytes;
    for (const item of report.acquisitions) {
      assert.equal(item.encodedBytes, bytes(item.source));
      assert.equal(item.downloadBytes, bytes('catalog.json') + bytes(item.definition) + item.encodedBytes);
      assert.ok(item.readyMs > 0 && item.sampledPeakBreakBytes > 0 && item.sampledPeakBreakBytes <= item.wasmBytes);
      assert.ok(item.residentBytes > 0);
      if (item.isStream) assert.ok(item.ringBytes > 0);
    }
    assert.ok(report.acquisitions.some(item => item.isStream && item.definition === 'theme.json'));
    assert.ok(report.acquisitions.some(item => item.definition === 'impact.json' && item.sourceGeneration === retry));
    report.events = await currentEvents();
    assert.ok(!failures.some(message => /ReferenceError|WebAssembly|RuntimeError|assertion/i.test(message)), failures.join('\n'));
  } catch (error) {
    report.failure = String(error);
    report.events = await currentEvents().catch(() => []);
    report.console = failures;
    report.visible = await page.locator('main').innerText().catch(() => '');
    throw error;
  } finally {
    await browser.close();
  }
}

const isolated = await serve(true);
const unisolated = await serve(false);
await mkdir(results, {recursive: true});
let didFail = false;
try {
  for (const name of names) {
    assert.ok(['chromium','firefox'].includes(name), `Unknown browser ${name}`);
    const report = {browser: name, host: {platform: platform(), os: release(), arch: arch()}, package: packageManifest};
    try {
      await testBrowser(name, isolated.endpoint, unisolated.endpoint, report);
      console.log(`PASS ${name} ${report.version}`);
    } catch (error) {
      didFail = true;
      console.error(`FAIL ${name} ${report.version || ''}\n${error.stack}`);
      if (report.console?.length) console.error(report.console);
      if (report.events?.length) console.error(report.events.slice(-14));
    } finally {
      await writeFile(join(results, `${name}.json`), JSON.stringify(report, null, 2) + '\n');
    }
  }
} finally {
  isolated.close();
  unisolated.close();
}
if (didFail) process.exitCode = 1;
