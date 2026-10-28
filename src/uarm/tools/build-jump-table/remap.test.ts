import assert from 'node:assert/strict';
import test from 'node:test';

import binaryen from 'binaryen';

import { remapExecFunctions } from './remap.js';

const prefix = 0x53ae0000;

async function decoder(body: (module: binaryen.Module) => binaryen.ExpressionRef) {
    const module = new binaryen.Module();
    const fn = module.addFunction('decoder', binaryen.i32, binaryen.i32, [], body(module));
    const used = new Set<string>();
    remapExecFunctions(module, fn, new Map([[12, 'first'], [34, 'second']]),
        new Map([['first', 3], ['second', 8]]), used);
    module.addFunctionExport('decoder', 'decoder');
    assert.equal(module.validate(), 1);
    const { instance } = await WebAssembly.instantiate(module.emitBinary());
    return { decode: instance.exports.decoder as (value: number) => number, used };
}

test('remaps prefixed constants from older compilers', async () => {
    const { decode, used } = await decoder((module) => module.select(
        module.local.get(0, binaryen.i32), module.i32.const(prefix + 12), module.i32.const(prefix + 34),
    ));
    assert.equal(decode(1), 3);
    assert.equal(decode(0), 8);
    assert.deepEqual(used, new Set(['first', 'second']));
});

test('remaps a prefix added outside nested selects', async () => {
    const { decode, used } = await decoder((module) => module.i32.add(
        module.select(module.local.get(0, binaryen.i32), module.i32.const(12),
            module.select(module.i32.const(1), module.i32.const(34), module.i32.const(12))),
        module.i32.const(prefix),
    ));
    assert.equal(decode(1), 3);
    assert.equal(decode(0), 8);
    assert.deepEqual(used, new Set(['first', 'second']));
});

test('rejects an unrecognized table entry instead of producing broken code', async () => {
    await assert.rejects(() => decoder((module) => module.i32.add(
        module.i32.const(prefix), module.i32.const(99),
    )), /no execFn for table entry 99/);
});
