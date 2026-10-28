// Run the optimized browser module in a browser-like JavaScript environment.
// The session and output directory contain private Palm OS and ROM data.
import assert from 'node:assert/strict';
import { createHash, webcrypto } from 'node:crypto';
import { readFileSync, writeFileSync } from 'node:fs';
import { performance } from 'node:perf_hooks';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';

const root = fileURLToPath(new URL('../', import.meta.url));
const args = process.argv.slice(2);
const skipPowerCycle = args.includes('--skip-power-cycle');
const [sessionPath, outputDirectory, device, tapX, tapY] =
    args.filter((arg) => arg !== '--skip-power-cycle');
if (!sessionPath || !outputDirectory || !['zire72', 'tx'].includes(device) ||
    (tapX === undefined) !== (tapY === undefined)) {
    throw new Error('usage: node uarm-wasm-regression.mjs SESSION OUTPUT_DIR <zire72|tx> [TAP_X TAP_Y]');
}

const wasmRoot = `${root}/src/uarm`;
const js = readFileSync(`${wasmRoot}/uarm_web.js`, 'utf8');
const wasm = new WebAssembly.Module(readFileSync(`${wasmRoot}/uarm_web_optimized.wasm`));
const sandbox = {
    console, performance, TextDecoder, TextEncoder, URL, WebAssembly, setTimeout, clearTimeout,
    crypto: webcrypto,
    window: {},
    document: { currentScript: { src: 'http://localhost/uarm_web.js' } },
};
vm.runInNewContext(`${js}\nglobalThis.createModuleForTest = createModule;`, sandbox);
const module = await sandbox.createModuleForTest({
    instantiateWasm(imports, callback) {
        const instance = new WebAssembly.Instance(wasm, imports);
        callback(instance, wasm);
        return instance.exports;
    },
    print: console.log,
    printErr: console.error,
});

const bridge = new module.Bridge();
function copyIn(bytes) {
    const ptr = bridge.Malloc(bytes.length);
    module.HEAPU8.set(bytes, module.getPointer(ptr));
    return ptr;
}

const input = readFileSync(sessionPath);
const session = new module.SessionFile5();
const sessionData = copyIn(input);
assert(session.Deserialize(input.length, sessionData), 'invalid session');
assert.equal(session.GetDeviceType(), device === 'zire72' ? 2 : 3, 'session is for a different device');

function copySessionField(name) {
    const size = session[`Get${name}Size`]();
    if (!size) return [0, 0];
    const ptr = module.getPointer(session[`Get${name}`]());
    return [size, copyIn(module.HEAPU8.slice(ptr, ptr + size))];
}
const nor = copySessionField('Nor');
const nand = copySessionField('Nand');
const memory = copySessionField('Memory');
const state = copySessionField('Savestate');
const uarm = new module.Uarm();
uarm.SetDeviceType(session.GetDeviceType());
uarm.SetRamSize(session.GetRamSize());
uarm.SetDisplayMode(session.GetDisplayMode());
if (nand[0]) uarm.SetNand(...nand);
if (memory[0]) uarm.SetMemory(...memory);
if (state[0]) uarm.SetSavestate(...state);
assert(uarm.Launch(...nor), 'could not launch the session');
uarm.SetPcmOutputEnabled(true);
uarm.SetMaxLoad(97);
uarm.SetCyclesPerSecondLimit(50000000);

let capture = false;
let lastFrame;
let lastFrameData;
const audio = [];
async function runFor(seconds) {
    const deadline = performance.now() + seconds * 1000;
    while (performance.now() < deadline) {
        uarm.Cycle(uarm.GetTimestampUsec());
        const count = uarm.PendingSamples();
        if (count) {
            const ptr = module.getPointer(uarm.PopQueuedSamples());
            if (capture) audio.push(Buffer.from(module.HEAPU8.slice(ptr, ptr + count * 4)));
        }
        const framePtr = module.getPointer(uarm.GetFrame());
        if (framePtr) {
            lastFrameData = Buffer.from(module.HEAPU8.subarray(framePtr, framePtr + uarm.GetFrameSize()));
            lastFrame = createHash('sha256').update(lastFrameData).digest('hex');
            uarm.ResetFrame();
        }
        await new Promise((resolve) => setTimeout(resolve, 20));
    }
}

async function waitForDisplay(enabled, timeoutSeconds) {
    const deadline = performance.now() + timeoutSeconds * 1000;
    while (performance.now() < deadline) {
        if (uarm.IsLcdEnabled() === enabled) return;
        await runFor(0.25);
    }
    assert.equal(uarm.IsLcdEnabled(), enabled,
        `display did not turn ${enabled ? 'on' : 'off'} after the power key`);
}

await runFor(3);
if (tapX !== undefined) {
    const before = lastFrame;
    uarm.PenDown(Number(tapX), Number(tapY));
    await runFor(0.2);
    uarm.PenUp();
    await runFor(4);
    assert(before && lastFrame && before !== lastFrame, 'initial tap did not change the screen');
}

// Exercise the physical power key before installing the probe. Continuing to
// launch and run the probe after wake also checks that Palm OS resumed.
if (!skipPowerCycle) {
    const powerKey = 10; // KeyId::keyIdPower
    assert(uarm.IsLcdEnabled(), 'display was not on before the power test');
    uarm.KeyDown(powerKey);
    await runFor(0.5);
    uarm.KeyUp(powerKey);
    await waitForDisplay(false, 20);
    await runFor(3);
    uarm.KeyDown(powerKey);
    await runFor(0.5);
    uarm.KeyUp(powerKey);
    await waitForDisplay(true, 30);
    await runFor(4);
}

const probe = readFileSync(`${wasmRoot}/test/device_probe/build/DeviceProbe.prc`);
const probePtr = copyIn(probe);
assert.equal(uarm.InstallDatabase(probe.length, probePtr), 0, 'probe installation failed');
bridge.Free(probePtr);
assert(uarm.LaunchAppByName('uARM Device Probe'), 'probe launch failed');
capture = true;
await runFor(40);
if (lastFrameData) writeFileSync(`${outputDirectory}/probe-frame.raw`, lastFrameData, { mode: 0o600 });
assert(uarm.IsLcdEnabled(), 'display turned off before the probe completed');
// The probe checks that it receives this contact while playing a ROM sound.
uarm.PenDown(50, 100);
await runFor(0.2);
uarm.PenUp();
await runFor(2);
if (device === 'tx') {
    uarm.PenDown(266, 464);
    await runFor(0.2);
    uarm.PenUp();
    await runFor(3);
    assert([2, 4].includes(uarm.GetSystemOrientation()), 'TX did not switch to landscape');
    uarm.PenDown(70, 120);
    await runFor(0.2);
    uarm.PenUp();
    await runFor(2);
}
writeFileSync(`${outputDirectory}/audio.raw`, Buffer.concat(audio), { mode: 0o600 });

const backup = uarm.NewDbBackup(0);
assert(backup.Init(), 'could not initialize database export');
while (backup.GetState() === 1) assert(backup.Continue(), 'database export failed');
assert.equal(backup.GetState(), 2, 'database export did not complete');
const archive = module.getPointer(backup.GetArchiveData());
writeFileSync(`${outputDirectory}/results.zip`,
    module.HEAPU8.slice(archive, archive + backup.GetArchiveSize()), { mode: 0o600 });
console.log('Optimized WebAssembly session and probe completed');
