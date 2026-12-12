// Run the installed SDK's CPU terrain readback corpus in Chromium's Wasm runtime.
import assert from 'node:assert/strict';
import {mkdir, readFile, writeFile} from 'node:fs/promises';
import {createServer} from 'node:http';
import {resolve} from 'node:path';
import {createRequire} from 'node:module';

const require = createRequire(new URL('../../tools/web-browser-tests/package.json', import.meta.url));
const {chromium} = require('playwright');
const root = resolve(process.argv[2]);
const output = resolve(process.argv[3]);
const files = new Map([
  ['/terrain_readback.html', 'text/html'],
  ['/terrain_readback.js', 'text/javascript'],
  ['/terrain_readback.wasm', 'application/wasm'],
]);
const server = createServer(async (request, response) => {
  const mime = files.get(request.url);
  if (!mime) {
    response.writeHead(404).end();
    return;
  }
  try {
    const bytes = await readFile(resolve(root, request.url.slice(1)));
    response.writeHead(200, {'Content-Type': mime}).end(bytes);
  } catch {
    response.writeHead(404).end();
  }
});
await mkdir(output, {recursive: true});
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const report = {outcome: 'failed', errors: []};
let browser;
try {
  browser = await chromium.launch({headless: true});
  report.chromium = browser.version();
  const page = await browser.newPage();
  page.on('pageerror', error => report.errors.push(String(error)));
  await page.goto(`http://127.0.0.1:${server.address().port}/terrain_readback.html`);
  const status = page.locator('#status[data-exit-code]');
  await status.waitFor({timeout: 30000});
  report.exitCode = await status.getAttribute('data-exit-code');
  assert.equal(report.exitCode, '0', 'Installed SDK terrain readback failed');
  assert.deepEqual(report.errors, []);
  report.outcome = 'passed';
} finally {
  await browser?.close();
  await new Promise(resolve => server.close(resolve));
  await writeFile(resolve(output, 'report.json'), JSON.stringify(report, null, 2) + '\n');
}
