import { readFileSync } from 'node:fs';

const [file] = process.argv.slice(2);
if (!file) throw new Error('usage: validate-test-prc.mjs FILE');

const data = readFileSync(file);
if (data.length < 78) throw new Error('PRC is shorter than its database header');

const text = (offset, length) => data.subarray(offset, offset + length)
  .toString('latin1').split('\0', 1)[0];
const name = text(0, 32);
const type = text(60, 4);
const creator = text(64, 4);
if (name !== 'BLX LR Test' || type !== 'appl' || creator !== 'BLxT')
  throw new Error(`unexpected identity ${name}, ${type}/${creator}`);

const resourceCount = data.readUInt16BE(76);
const resources = [];
for (let index = 0; index < resourceCount; index += 1) {
  const entry = 78 + index * 10;
  resources.push({
    type: data.subarray(entry, entry + 4).toString('latin1'),
    id: data.readUInt16BE(entry + 4),
    offset: data.readUInt32BE(entry + 6),
  });
}

resources.sort((left, right) => left.offset - right.offset);
for (let index = 0; index < resources.length; index += 1) {
  resources[index].end = index + 1 < resources.length
    ? resources[index + 1].offset
    : data.length;
}

const armlet = resources.find(({ type, id }) => type === 'armc' && id === 1);
if (!armlet) throw new Error('missing armc:1 resource');
if (armlet.offset % 4 !== 0)
  throw new Error(`ARMlet offset ${armlet.offset} is not word-aligned`);

const armletCode = data.subarray(armlet.offset, armlet.end);
const blxLr = Buffer.from([0x3e, 0xff, 0x2f, 0xe1]);
if (armletCode.indexOf(blxLr) < 0)
  throw new Error('ARMlet does not contain the ARM BLX LR instruction');

console.log(
  `Validated armc:1 at aligned offset ${armlet.offset}; ` +
  `found BLX LR in ${armletCode.length} bytes`,
);
