import { readFileSync, writeFileSync } from 'node:fs';

const [baseFile, outputFile] = process.argv.slice(2);
if (!baseFile || !outputFile)
  throw new Error('usage: generate-pad.mjs BASE_RO OUTPUT');

const base = readFileSync(baseFile);
if (base.length < 78) throw new Error('base resource database is truncated');

const baseResourceCount = base.readUInt16BE(76);
const finalResourceCount = baseResourceCount + 2;
const firstResourceOffset = 80 + finalResourceCount * 10;

const resources = [];
for (let index = 0; index < baseResourceCount; index += 1) {
  const entry = 78 + index * 10;
  resources.push({
    type: base.subarray(entry, entry + 4).toString('latin1'),
    offset: base.readUInt32BE(entry + 6),
  });
}
resources.sort((left, right) => left.offset - right.offset);
for (let index = 0; index < resources.length; index += 1) {
  resources[index].end = index + 1 < resources.length
    ? resources[index + 1].offset
    : base.length;
}

/* build-prc sorts resource types lexically. PadR is first, followed by any
 * base resources whose type sorts before armc, and then the ARMlet itself. */
const bytesBeforeArmlet = resources
  .filter(({ type }) => type < 'armc')
  .reduce((sum, { offset, end }) => sum + end - offset, 0);
let padding = (4 - ((firstResourceOffset + bytesBeforeArmlet) % 4)) % 4;
if (padding === 0) padding = 4;

writeFileSync(outputFile, Buffer.alloc(padding, 0x50));
console.log(`Generated ${padding}-byte ARMlet alignment resource`);
