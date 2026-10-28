// Browser regression using user-supplied ROM/session files. Artifacts are private.
import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import { readFile, writeFile } from 'node:fs/promises';
import { extname, resolve, sep } from 'node:path';
import { fileURLToPath } from 'node:url';

import puppeteer from 'puppeteer-core';

const args = Object.fromEntries(Array.from({ length: process.argv.length - 2 }, (_, i) => process.argv[i + 2])
    .reduce((pairs, value, index, all) => {
        if (index % 2 === 0) pairs.push([value.replace(/^--/, ''), all[index + 1]]);
        return pairs;
    }, []));
const { device, session, rom, probe, output, chrome, 'tap-x': tapX, 'tap-y': tapY } = args;
if (!['zire72', 'tx'].includes(device) || !session || !rom || !probe || !output || !chrome) {
    throw new Error('usage: node uarm-devices.mjs --device <zire72|tx> --session FILE --rom FILE --probe FILE --output DIR --chrome FILE');
}
if ((tapX === undefined) !== (tapY === undefined)) throw new Error('both initial-tap coordinates are required');
const initial = tapX === undefined ? undefined : [Number(tapX), Number(tapY)];
const deviceId = device === 'tx' ? 'Palm-TX' : 'Zire-72';
const build = resolve(fileURLToPath(new URL('../build-pwa', import.meta.url)));
const contentType = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css',
    '.wasm': 'application/wasm', '.svg': 'image/svg+xml', '.json': 'application/json', '.md': 'text/plain' };
const server = createServer(async (request, response) => {
    try {
        const path = resolve(build, '.' + decodeURIComponent(new URL(request.url, 'http://localhost').pathname));
        if (!path.startsWith(build + sep) && path !== build) throw new Error('invalid path');
        const file = path === build ? resolve(build, 'index.html') : path;
        const content = await readFile(file);
        response.writeHead(200, { 'Content-Type': contentType[extname(file)] ?? 'application/octet-stream' });
        response.end(content);
    } catch {
        response.writeHead(404);
        response.end();
    }
});
await new Promise((resolveServer) => server.listen(0, '127.0.0.1', resolveServer));
const address = server.address();
if (!address || typeof address === 'string') throw new Error('server failed to start');
let browser;
let page;
const sleep = (ms) => new Promise((done) => setTimeout(done, ms));
try {
    browser = await puppeteer.launch({
        executablePath: chrome,
        headless: true,
    });
    page = await browser.newPage();
    const errors = [];
    page.on('pageerror', (error) => errors.push(error.message));
    await page.setViewport({ width: 1000, height: 900, hasTouch: true });
    // Tap the actual Web Audio output before it reaches the destination.
    await page.evaluateOnNewDocument(() => {
        const original = AudioNode.prototype.connect;
        AudioNode.prototype.connect = function (destination, ...rest) {
            if (destination === this.context.destination && this instanceof GainNode) {
                const analyser = this.context.createAnalyser();
                analyser.fftSize = 2048;
                original.call(this, analyser);
                original.call(analyser, destination);
                window.__uarmAudioTest = { analyser, gain: this, peak: 0 };
                const samples = new Float32Array(analyser.fftSize);
                setInterval(() => {
                    analyser.getFloatTimeDomainData(samples);
                    for (const sample of samples) {
                        window.__uarmAudioTest.peak = Math.max(window.__uarmAudioTest.peak, Math.abs(sample));
                    }
                }, 10);
                return destination;
            }
            return original.call(this, destination, ...rest);
        };
    });
    await page.goto(`http://127.0.0.1:${address.port}/`, { waitUntil: 'domcontentloaded' });
    await page.waitForSelector('ion-button ion-icon[name="add-outline"]', { timeout: 30000 });

    async function importFile(path) {
        const [chooser] = await Promise.all([
            page.waitForFileChooser({ timeout: 30000 }),
            page.click('ion-button:has(ion-icon[name="add-outline"])'),
        ]);
        await chooser.accept([path]);
        await page.waitForSelector('app-session-settings', { visible: true, timeout: 60000 });
        const selected = await page.$eval('app-session-settings ion-select[formcontrolname="device"]', (element) => element.value);
        assert.equal(selected, deviceId, 'the imported image selected the wrong device');
    }
    async function settingsButton(label) {
        const found = await page.evaluate((text) => {
            const button = [...document.querySelectorAll('app-session-settings ion-button')]
                .find((item) => item.innerText.trim().toLowerCase() === text);
            if (!button) return false;
            button.click();
            return true;
        }, label);
        assert(found, `missing ${label} button`);
        await page.waitForSelector('app-session-settings', { hidden: true, timeout: 30000 });
    }

    // A raw ROM should offer the same device profile as a saved session.
    await importFile(rom);
    if (device === 'tx') assert(await page.$('app-session-settings ion-input[formcontrolname="nand"]'), 'TX NAND selector missing');
    await settingsButton('cancel');
    await sleep(500);
    await importFile(session);
    await settingsButton('save');
    await page.waitForSelector('app-session-item ion-item', { visible: true, timeout: 60000 });
    const sessionLabel = await page.$eval('app-session-item', (element) => element.innerText);
    assert(sessionLabel.includes(device === 'tx' ? 'Palm TX' : 'Zire 72'), 'session list shows the wrong device');
    console.log(`${device}: ROM and session imported`);
    await sleep(500);
    await page.click('app-session-item ion-item');
    await page.waitForSelector('app-emulation canvas', { visible: true, timeout: 60000 });
    await page.waitForFunction(() => {
        const component = window.ng?.getComponent(document.querySelector('app-emulation'));
        const engine = component?.emulationContext.engine();
        return engine?.isRunning() && engine?.isUIInitialized();
    }, { timeout: 60000 });
    await sleep(3000);

    async function menuItem(label) {
        await page.click('app-emulation ion-button:has(ion-icon[name="ellipsis-vertical-outline"])');
        await page.waitForSelector('app-emulation-context-menu', { visible: true, timeout: 10000 });
        const found = await page.evaluate((text) => {
            const item = [...document.querySelectorAll('app-emulation-context-menu ion-item')]
                .find((element) => element.innerText.includes(text));
            if (!item) return false;
            item.click();
            return true;
        }, label);
        assert(found, `menu item ${label} missing`);
        await sleep(300);
        await page.evaluate(() => document.querySelector('ion-popover')?.dismiss());
        await page.waitForSelector('app-emulation-context-menu', { hidden: true, timeout: 10000 });
    }

    async function coordinates(x, y) {
        return page.$eval('app-emulation canvas', (canvas, input) => {
            const { x, y, device } = input;
            const component = window.ng.getComponent(document.querySelector('app-emulation'));
            const orientation = component.emulationContext.engine().getSystemOrientation();
            const width = 322;
            const height = device === 'tx' ? 542 : 503;
            let px = x + 1;
            let py = y + 1;
            let logicalWidth = width;
            let logicalHeight = height;
            if (orientation === 'landscape270') {
                [px, py] = [py, width - px];
                [logicalWidth, logicalHeight] = [height, width];
            } else if (orientation === 'landscape90') {
                [px, py] = [height - py, px];
                [logicalWidth, logicalHeight] = [height, width];
            } else if (orientation === 'portrait180') {
                [px, py] = [width - px, height - py];
            }
            const rect = canvas.getBoundingClientRect();
            const aspect = canvas.width / canvas.height;
            const contentHeight = rect.width / rect.height > aspect ? rect.height : rect.width / aspect;
            const contentWidth = contentHeight * aspect;
            return {
                x: rect.left + (rect.width - contentWidth) / 2 + (px / logicalWidth) * contentWidth,
                y: rect.top + (rect.height - contentHeight) / 2 + (py / logicalHeight) * contentHeight,
            };
        }, { x, y, device });
    }
    async function tap(x, y) {
        const point = await coordinates(x, y);
        await page.mouse.move(point.x, point.y);
        await page.mouse.down();
        await sleep(150);
        await page.mouse.up();
    }
    async function drag(points) {
        const start = await coordinates(...points[0]);
        await page.mouse.move(start.x, start.y);
        await page.mouse.down();
        await sleep(150);
        for (const point of points.slice(1)) {
            const next = await coordinates(...point);
            await page.mouse.move(next.x, next.y, { steps: 2 });
            await sleep(150);
        }
        await page.mouse.up();
    }
    async function touchGesture(points) {
        const start = await coordinates(...points[0]);
        const touch = await page.touchscreen.touchStart(start.x, start.y);
        await sleep(150);
        for (const point of points.slice(1)) {
            const next = await coordinates(...point);
            await touch.move(next.x, next.y);
            await sleep(150);
        }
        await touch.end();
    }
    async function resetPeak() {
        await page.evaluate(() => { window.__uarmAudioTest.peak = 0; });
    }
    async function peak() {
        return page.evaluate(() => window.__uarmAudioTest?.peak ?? 0);
    }

    await menuItem('Enable audio');
    await page.waitForFunction(() => window.__cpeAudioDriver?.isInitialized() &&
        window.__uarmAudioTest?.analyser.context.state === 'running', { timeout: 20000 });
    await sleep(1200);
    if (initial) {
        await resetPeak();
        await tap(...initial);
        await sleep(1800);
        assert((await peak()) > 0.001, 'initial touch did not produce browser audio');
        console.log(`${device}: touch produced audio through the worklet`);
    }

    const installButton = 'app-emulation ion-button:has(ion-icon[name="download-outline"])';
    await page.waitForFunction(() => !document.querySelector('app-emulation ion-icon[name="download-outline"]')?.parentElement?.disabled,
        { timeout: 30000 });
    const [installer] = await Promise.all([page.waitForFileChooser(), page.click(installButton)]);
    await installer.accept([probe]);
    await page.waitForFunction(() => document.body.innerText.includes('Installation successful'), { timeout: 60000 });
    await page.evaluate(() => [...document.querySelectorAll('ion-alert button')]
        .find((button) => button.innerText.trim().toLowerCase() === 'close')?.click());
    await page.waitForSelector('ion-alert', { hidden: true, timeout: 10000 });
    await sleep(1200);
    const launched = await page.evaluate(() =>
        window.ng.getComponent(document.querySelector('app-emulation')).emulationContext.engine().launchAppByName('uARM Device Probe'));
    assert(launched, 'probe could not be launched');
    console.log(`${device}: running Palm OS probe`);
    await resetPeak();
    await sleep(5500);
    assert((await peak()) > 0.001, 'probe produced no audio through the worklet');

    await menuItem('Mute audio');
    await page.waitForFunction(() => window.__cpeAudioDriver.isMuted() && window.__uarmAudioTest.gain.gain.value === 0,
        { timeout: 10000 });
    await sleep(400);
    await resetPeak();
    await sleep(1200);
    assert((await peak()) < 0.00001, 'host mute did not silence browser output');
    await menuItem('Unmute audio');
    await page.waitForFunction(() => !window.__cpeAudioDriver.isMuted() && window.__uarmAudioTest.gain.gain.value > 0,
        { timeout: 10000 });
    await resetPeak();
    await sleep(20000);
    assert((await peak()) > 0.001, 'audio did not resume after unmuting');
    console.log(`${device}: audio resumed after host mute`);

    // Allow the periodic snapshot to complete, then exercise the actual
    // browser reload/recovery path before sending the remaining gestures.
    await sleep(3000);
    await page.reload({ waitUntil: 'domcontentloaded' });
    await page.waitForSelector('app-emulation canvas', { visible: true, timeout: 60000 });
    await page.waitForFunction((expected) => {
        const component = window.ng?.getComponent(document.querySelector('app-emulation'));
        const engine = component?.emulationContext.engine();
        return engine?.getDeviceId() === expected && engine.isRunning() && engine.isUIInitialized();
    }, { timeout: 60000 }, deviceId);
    await page.waitForFunction(() => ![...document.querySelectorAll('ion-loading')]
        .some((loading) => loading.classList.contains('show-loading')), { timeout: 30000 });
    await sleep(2000);
    await menuItem('Enable audio');
    await page.waitForFunction(() => window.__cpeAudioDriver?.isInitialized() &&
        window.__uarmAudioTest?.analyser.context.state === 'running', { timeout: 20000 });
    await sleep(1200);
    console.log(`${device}: session recovered after browser reload`);

    await resetPeak();
    await tap(50, 100);
    await sleep(500);
    await touchGesture([[20, 80]]);
    await sleep(800);
    await tap(300, 250);
    await sleep(1000);
    assert((await peak()) > 0.001, 'probe touch did not play a ROM sound');
    for (let i = 0; i < 3; ++i) {
        const points = [[70, 240], [100, 220], [150, 200], [220, 160]];
        if (i === 1) await touchGesture(points);
        else await drag(points);
        await sleep(1000);
    }
    if (device === 'tx') {
        await tap(266, 464);
        await page.waitForFunction(() => {
            const engine = window.ng.getComponent(document.querySelector('app-emulation')).emulationContext.engine();
            const canvas = document.querySelector('app-emulation canvas');
            return ['landscape90', 'landscape270'].includes(engine.getSystemOrientation()) && canvas.width > canvas.height;
        }, { timeout: 15000 });
        await sleep(1000);
        await tap(70, 120);
        await sleep(1500);
        console.log('tx: guest display rotated and received a landscape tap');
    }

    const archive = await page.evaluate(async () => {
        const engine = window.ng.getComponent(document.querySelector('app-emulation')).emulationContext.engine();
        await engine.stop();
        const result = await engine.backup(false);
        if (!result || result.failedDatabases.length) throw new Error('database backup failed');
        let binary = '';
        for (let i = 0; i < result.archive.length; i += 0x8000) {
            binary += String.fromCharCode(...result.archive.subarray(i, i + 0x8000));
        }
        return btoa(binary);
    });
    await writeFile(resolve(output, 'results.zip'), Buffer.from(archive, 'base64'), { mode: 0o600 });
    assert.deepEqual(errors, [], `browser errors: ${errors.join('; ')}`);
    console.log(`${device}: browser import, selection, audio, mute, touch and session backup passed`);
} catch (error) {
    console.error(error);
    if (page && !page.isClosed()) {
        await page.screenshot({ path: resolve(output, 'failure.png') }).catch(() => undefined);
        console.error('Page at failure:', await page.evaluate(() => document.body.innerText.slice(0, 1000)).catch(() => 'unavailable'));
    }
    process.exitCode = 1;
} finally {
    await browser?.close();
    server.closeAllConnections();
    await new Promise((done) => server.close(done));
}
// Some browser/Node combinations retain Puppeteer handles after Chrome exits.
process.stdout.write('', () => process.exit(process.exitCode ?? 0));
