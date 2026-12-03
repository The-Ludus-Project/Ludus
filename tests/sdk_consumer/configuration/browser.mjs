import {createServer} from 'node:http';
import {readFileSync} from 'node:fs';
import {createRequire} from 'node:module';
import {parse} from 'node:path';

const require = createRequire(import.meta.url);
const {chromium} = require('playwright');
const consumer = parse(process.argv[2]);
const cases = JSON.parse(readFileSync(0, 'utf8'));
const files = new Map([
    ['/', ['text/html', '<!DOCTYPE html><script src="/startup.js"></script>']],
    ['/startup.js', ['text/javascript', readFileSync(process.argv[2])]],
    ['/startup.wasm', ['application/wasm', readFileSync(`${consumer.dir}/${consumer.name}.wasm`)]],
]);
const server = createServer((request, response) => {
    const asset = files.get(request.url);
    if (asset === undefined) {
        response.writeHead(404).end();
        return;
    }
    const [mime, bytes] = asset;
    response.writeHead(200, {
        'Content-Type': mime,
        'Cross-Origin-Opener-Policy': 'same-origin',
        'Cross-Origin-Embedder-Policy': 'require-corp',
    }).end(bytes);
});

let browser;
try {
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    browser = await chromium.launch({executablePath: process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE});
    const page = await browser.newPage();
    await page.goto(`http://127.0.0.1:${server.address().port}/`);
    const results = await page.evaluate(async documents => {
        const results = {};
        for (const [name, document] of documents) {
            const output = [];
            const module = await globalThis.Module({
                noInitialRun: true,
                locateFile: () => '/startup.wasm',
                print: line => output.push(line),
            });
            const exitCode = module.callMain([document]);
            if (exitCode !== 0) {
                throw new Error(`${name}: startup probe exited with ${exitCode}`);
            }
            results[name] = JSON.parse(output.join('\n'));
        }
        return results;
    }, cases);
    process.stdout.write(JSON.stringify(results));
} finally {
    if (browser !== undefined) {
        await browser.close();
    }
    server.close();
}
