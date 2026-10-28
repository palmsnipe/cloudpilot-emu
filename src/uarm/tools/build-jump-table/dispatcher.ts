import binaryen from 'binaryen';

export function buildDispatcher(
    module: binaryen.Module,
    execFnHandles: Array<[string, number]>,
): binaryen.ExpressionRef {
    const sortedHandles = execFnHandles.slice().sort(([, h1], [, h2]) => h1 - h2);
    if (sortedHandles.length === 0) {
        return module.block(null, [module.call('abort', [], binaryen.none), module.return()], undefined);
    }

    for (const [, handle] of sortedHandles) {
        // The instruction cache reserves the top two bits of its 16-bit entry.
        if (!Number.isSafeInteger(handle) || handle < 0 || handle >= 0x4000) {
            throw new Error(`invalid opcode handle ${handle}`);
        }
    }
    const maxHandle = sortedHandles[sortedHandles.length - 1][1];
    const targets = Array<string>(maxHandle + 1).fill('invalid');
    for (const [, handle] of sortedHandles) {
        if (targets[handle] !== 'invalid') {
            throw new Error(`duplicate opcode handle ${handle}`);
        }
        targets[handle] = `op${handle}`;
    }

    let block = module.block(
        'invalid',
        [module.switch(targets, 'invalid', module.local.get(0, binaryen.i32), undefined)],
        undefined,
    );

    block = module.block(
        `op${sortedHandles[0][1]}`,
        [block, module.call('abort', [], binaryen.none), module.return()],
        undefined,
    );

    for (let i = 0; i < sortedHandles.length; i++) {
        block = module.block(
            i < sortedHandles.length - 1 ? `op${sortedHandles[i + 1][1]}` : null,
            [
                block,
                module.call(
                    sortedHandles[i][0],
                    [module.local.get(1, binaryen.i32), module.local.get(2, binaryen.i32)],
                    binaryen.none,
                ),
                module.return(),
            ],
            undefined,
        );
    }

    return block;
}
