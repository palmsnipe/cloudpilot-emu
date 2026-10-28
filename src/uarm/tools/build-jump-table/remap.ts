import binaryen from 'binaryen';

const EXEC_FN_PREFIX = 0x53ae0000;

export function remapExecFunctions(
    module: binaryen.Module,
    fn: binaryen.FunctionRef,
    execFnTableEntryToNameMap: Map<number, string>,
    execFnNameToHandleMap: Map<string, number>,
    usedFunctions: Set<string>,
): void {
    const fnInfo = binaryen.getFunctionInfo(fn);

    const readableName = fnInfo.name.replace(/(\\[0-9a-f]{2})/gi, (code) =>
        String.fromCharCode(parseInt(code.substring(1), 16)),
    );
    console.log(`remapping opcodes in ${readableName}`);

    const mapTableEntry = (entry: number): binaryen.ExpressionRef => {
        const name = execFnTableEntryToNameMap.get(entry);
        if (name === undefined) throw new Error(`no execFn for table entry ${entry}`);

        const handle = execFnNameToHandleMap.get(name);
        if (handle === undefined) throw new Error(`no execFn handle for ${name}`);
        usedFunctions.add(name);
        return module.i32.const(handle);
    };

    // Newer LLVM versions may factor the prefix out of a select of function
    // table indices: select(a, b, condition) + EXEC_FN_PREFIX. Remap only
    // the values, leaving the selector's conditions and side effects intact.
    const mapUnprefixedValue = (e: binaryen.ExpressionRef): binaryen.ExpressionRef => {
        const info = binaryen.getExpressionInfo(e);
        if (info.id === binaryen.ExpressionIds.Const && typeof (info as binaryen.ConstInfo).value === 'number') {
            return mapTableEntry((info as binaryen.ConstInfo).value as number);
        }
        if (info.id === binaryen.ExpressionIds.Select) {
            const select = info as binaryen.SelectInfo;
            return module.select(
                select.condition,
                mapUnprefixedValue(select.ifTrue),
                mapUnprefixedValue(select.ifFalse),
                select.type,
            );
        }
        throw new Error(`unsupported expression for an unprefixed execFn in ${fnInfo.name}`);
    };

    const isPrefix = (e: binaryen.ExpressionRef): boolean => {
        const info = binaryen.getExpressionInfo(e);
        return info.id === binaryen.ExpressionIds.Const && (info as binaryen.ConstInfo).value === EXEC_FN_PREFIX;
    };

    const mapExpression = (e: binaryen.ExpressionRef): binaryen.ExpressionRef => {
        if (e === 0) return e;

        const info = binaryen.getExpressionInfo(e);

        switch (info.id) {
            case binaryen.ExpressionIds.Block: {
                const blockInfo = info as binaryen.BlockInfo;

                return module.block(blockInfo.name, blockInfo.children.map(mapExpression), blockInfo.type);
            }

            case binaryen.ExpressionIds.Return: {
                const returnInfo = info as binaryen.ReturnInfo;

                return module.return(mapExpression(returnInfo.value));
            }

            case binaryen.ExpressionIds.Const: {
                const constInfo = info as binaryen.ConstInfo;

                if (typeof constInfo.value === 'number' && constInfo.value >>> 16 === EXEC_FN_PREFIX >>> 16) {
                    return mapTableEntry(constInfo.value & 0xffff);
                }

                return e;
            }

            case binaryen.ExpressionIds.Binary: {
                const binary = info as binaryen.BinaryInfo;
                if (binary.op === binaryen.AddInt32 && isPrefix(binary.right))
                    return mapUnprefixedValue(binary.left);
                if (binary.op === binaryen.AddInt32 && isPrefix(binary.left))
                    return mapUnprefixedValue(binary.right);
                return e;
            }

            case binaryen.ExpressionIds.Select: {
                const selectInfo = info as binaryen.SelectInfo;

                return module.select(
                    selectInfo.condition,
                    mapExpression(selectInfo.ifTrue),
                    mapExpression(selectInfo.ifFalse),
                    selectInfo.type,
                );
            }

            case binaryen.ExpressionIds.If: {
                const ifInfo = info as binaryen.IfInfo;

                return module.if(ifInfo.condition, mapExpression(ifInfo.ifTrue), mapExpression(ifInfo.ifFalse));
            }

            case binaryen.ExpressionIds.LocalSet: {
                const localSetInfo = info as binaryen.LocalSetInfo;

                return localSetInfo.isTee
                    ? module.local.tee(localSetInfo.index, mapExpression(localSetInfo.value), localSetInfo.type)
                    : module.local.set(localSetInfo.index, mapExpression(localSetInfo.value));
            }

            case binaryen.ExpressionIds.Loop: {
                const loopInfo = info as binaryen.LoopInfo;

                return module.loop(loopInfo.name, mapExpression(loopInfo.body));
            }

            default:
                return e;
        }
    };

    module.removeFunction(fnInfo.name);
    module.addFunction(fnInfo.name, fnInfo.params, fnInfo.results, fnInfo.vars, mapExpression(fnInfo.body));
}
