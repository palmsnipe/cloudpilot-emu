import assert from 'node:assert/strict';
import test from 'node:test';

import binaryen from 'binaryen';

import { buildDispatcher } from './dispatcher.js';

async function instantiate(handles: Array<[string, number]>) {
    const module = new binaryen.Module();
    module.setFeatures(binaryen.Features.MVP | binaryen.Features.MutableGlobals);
    const twoArgs = binaryen.createType([binaryen.i32, binaryen.i32]);
    module.addGlobal('result', binaryen.i32, true, module.i32.const(0));
    module.addGlobalExport('result', 'result');
    module.addFunction('abort', binaryen.none, binaryen.none, [], module.unreachable());
    for (const [name, handle] of handles) {
        module.addFunction(name, twoArgs, binaryen.none, [], module.global.set('result', module.i32.const(handle + 1)));
    }
    module.addFunction(
        'dispatch',
        binaryen.createType([binaryen.i32, binaryen.i32, binaryen.i32]),
        binaryen.none,
        [],
        buildDispatcher(module, handles),
    );
    module.addFunctionExport('dispatch', 'dispatch');
    assert.equal(module.validate(), 1);
    const { instance } = await WebAssembly.instantiate(module.emitBinary());
    return instance.exports as { dispatch: (handle: number, first: number, second: number) => void; result: WebAssembly.Global };
}

test('dispatches sparse opcode handles and traps gaps', async () => {
    const wasm = await instantiate([['last', 11], ['first', 2], ['middle', 5]]);
    for (const handle of [2, 5, 11]) {
        wasm.dispatch(handle, 0, 0);
        assert.equal(wasm.result.value, handle + 1);
    }
    for (const handle of [0, 3, 10, 12, -1]) {
        assert.throws(() => wasm.dispatch(handle, 0, 0), WebAssembly.RuntimeError);
    }
});

test('dispatches contiguous handles and traps an empty table', async () => {
    const wasm = await instantiate([['first', 0], ['second', 1]]);
    wasm.dispatch(0, 0, 0);
    assert.equal(wasm.result.value, 1);
    wasm.dispatch(1, 0, 0);
    assert.equal(wasm.result.value, 2);
    assert.throws(() => wasm.dispatch(2, 0, 0), WebAssembly.RuntimeError);
    const empty = await instantiate([]);
    assert.throws(() => empty.dispatch(0, 0, 0), WebAssembly.RuntimeError);
});

test('rejects invalid or duplicate handles', () => {
    const module = new binaryen.Module();
    for (const handles of [[['first', -1]], [['first', 1.5]], [['first', 0x4000]], [['first', 2], ['second', 2]]] as Array<Array<[string, number]>>) {
        assert.throws(() => buildDispatcher(module, handles), /invalid|duplicate/);
    }
});
