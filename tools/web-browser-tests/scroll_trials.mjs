// Run against the local U4 fixture. Synthetic input checks the path, never device provenance.
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {chromium} from 'playwright';

const browser = await chromium.launch();
try {
    const page = await browser.newPage();
    await page.goto(process.argv[2] ?? 'http://127.0.0.1:8416/');
    for (const condition of ['Trace', 'Baseline', 'Slowdown', 'Overview']) {
        await page.selectOption('#condition', condition);
        await page.click('#start');
        await page.waitForSelector('#finish:enabled');
        await page.evaluate(condition => {
            const wheel = (deltaY, deltaMode = 0) => document.querySelector('canvas')
                .dispatchEvent(new WheelEvent('wheel', {deltaY, deltaMode, cancelable: true}));
            if (condition === 'Trace') {
                for (const [value, unit] of [[360, 0], [22.5, 1], [1, 2]]) {
                    wheel(value, unit);
                    wheel(-value, unit);
                }
                wheel(-1e5);
                for (const [value, unit] of [[-360, 0], [-22.5, 1], [-1, 2]]) {
                    wheel(120);
                    wheel(value, unit);
                }
            } else {
                wheel(condition === 'Overview' ? 800 : 150);
            }
        }, condition);
        // Wait for the actual list to settle, independent of frame rate.
        await page.waitForFunction(() => {
            const last = samples.at(-1).split(',');
            return last[0] === '1' && Number(last[10]) === 0;
        });
        const pending = page.waitForEvent('download');
        await page.click('#finish');
        const file = await pending;
        assert.match(file.suggestedFilename(), /-synthetic-/);
        const csv = await readFile(await file.path(), 'utf8');
        const rows = csv.trim().split('\n').slice(1).map(line => line.split(',').map(Number));
        const inputs = rows.filter(row => row[0] === 0);
        const frames = rows.filter(row => row[0] === 1);
        assert.ok(inputs.length && frames.length);
        for (const input of inputs) assert.ok(frames.some(frame => frame[1] === input[1]));
        if (condition === 'Trace') {
            assert.deepEqual(inputs.slice(0, 6).map(row => row[8] - row[7]), [360, -360, 360, -360, 360, -360]);
            for (const index of [8, 10, 12]) {
                assert.deepEqual(inputs[index].slice(6, 10), [-360, 120, 0, 1]);
            }
            assert.equal(frames.find(row => row[1] === inputs.at(-1)[1])[8], 0);
        }
        assert.equal(frames.some(row => row[11] > 0), condition === 'Slowdown');
        assert.equal(frames.some(row => row[12] === 1), condition === 'Overview');
        assert.equal(frames.at(-1)[12], 0);
        console.log(condition, 'passed');
    }
} finally {
    await browser.close();
}
