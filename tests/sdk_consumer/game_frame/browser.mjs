import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {createServer} from 'node:http';
import {createRequire} from 'node:module';
import {resolve} from 'node:path';

const require = createRequire(new URL('../../../tools/web-browser-tests/package.json', import.meta.url));
const {chromium} = require('playwright');
const {PNG} = require('pngjs');
const build = resolve(process.argv[2]);
const files = new Map([
    ['/index.html', 'text/html'], ['/player.js', 'text/javascript'],
    ['/game.js', 'text/javascript'], ['/game.wasm', 'application/wasm'],
]);
const server = createServer(async (request, response) => {
    try {
        if (!files.has(request.url)) {
            response.writeHead(404).end();
            return;
        }
        const content = await readFile(resolve(build, '.' + request.url));
        response.writeHead(200, {'Content-Type': files.get(request.url)}).end(content);
    } catch {
        response.writeHead(500).end();
    }
});
await new Promise(done => server.listen(0, '127.0.0.1', done));
let browser;
try {
    browser = await chromium.launch({
        executablePath: process.env.LUDUS_CHROMIUM,
        args: ['--enable-unsafe-webgpu', '--enable-features=Vulkan', '--use-webgpu-adapter=swiftshader',
            '--use-angle=swiftshader', '--use-vulkan=swiftshader', '--disable-vulkan-surface',
            '--enable-unsafe-swiftshader'],
    });
    for (const isFatal of [false, true]) {
        const page = await browser.newPage({viewport: {width: 1000, height: 800}, deviceScaleFactor: 1});
        const trace = [];
        const errors = [];
        page.on('console', message => trace.push(message.text()));
        page.on('pageerror', error => errors.push(error.message));
        if (isFatal) {
            await page.addInitScript(() => {
                new MutationObserver(() => {
                    if (document.querySelector('#status')?.dataset.frames === '3') {
                        Module.heldActions = 4;
                    }
                }).observe(document, {attributes: true, subtree: true});
            });
        }
        await page.goto(`http://127.0.0.1:${server.address().port}/index.html`);
        const status = page.locator('#status');
        const state = isFatal ? 'failed' : 'script-paused';
        await page.waitForFunction(expected => document.querySelector('#status').dataset.state === expected, state);
        if (!isFatal) {
            const frames = Number(await status.getAttribute('data-frames'));
            await page.waitForFunction(previous => Number(document.querySelector('#status').dataset.frames) >= previous + 3,
                                       frames);
            const image = PNG.sync.read(await page.locator('#canvas').screenshot());
            const offset = ((image.height >> 1) * image.width + (image.width >> 1)) * 4;
            const pixel = [...image.data.subarray(offset, offset + 4)];
            const expected = [32, 128, 191, 255];
            assert.ok(pixel.every((channel, index) => Math.abs(channel - expected[index]) <= 1), `Clear pixel ${pixel}`);
            console.log(`Browser retained clear pixel ${pixel}`);
        }
        const expected = ['frame-contract ok', 'frame-contract ok', 'frame-contract ok',
            isFatal ? 'frame-contract fatal' : 'frame-contract script paused'];
        if (isFatal) expected.push('frame-contract destroy');
        assert.deepEqual(trace.filter(line => line.startsWith('frame-contract ')), expected);
        assert.deepEqual(errors, []);
        console.log(trace.filter(line => line.startsWith('layout ')).join('\n'));
        await page.close();
    }
} finally {
    await browser?.close();
    server.close();
}
