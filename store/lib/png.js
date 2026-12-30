import { deflateSync } from 'node:zlib';
import { crc32 } from './bytes.js';

/** A square RGBA picture as a PNG. */
export function png({ d, rgba }) {
  const rows = Buffer.alloc(d * (d * 4 + 1));
  for (let y = 0; y < d; y++) rows.set(rgba.subarray(y * d * 4, (y + 1) * d * 4), y * (d * 4 + 1) + 1);
  const chunk = (type, data) => {
    const c = Buffer.concat([Buffer.alloc(4), Buffer.from(type, 'latin1'), data, Buffer.alloc(4)]);
    c.writeUInt32BE(data.length, 0);
    c.writeUInt32BE(crc32(c.subarray(4, -4)), c.length - 4);
    return c;
  };
  const head = Buffer.from([0, 0, 0, 0, 0, 0, 0, 0, 8, 6, 0, 0, 0]);
  head.writeUInt32BE(d, 0);
  head.writeUInt32BE(d, 4);
  return Buffer.concat([
    Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]),
    chunk('IHDR', head), chunk('IDAT', deflateSync(rows, { level: 9 })), chunk('IEND', Buffer.alloc(0)),
  ]);
}

/** What kind of picture a file really is: its extension, or null. */
export function pictureKind(b) {
  const starts = (...x) => x.every((v, i) => b[i] === v);
  if (starts(0x89, 0x50, 0x4e, 0x47)) return 'png';
  if (starts(0xff, 0xd8, 0xff)) return 'jpg';
  if (starts(0x52, 0x49, 0x46, 0x46) && b[8] === 0x57 && b[9] === 0x45 && b[10] === 0x42 && b[11] === 0x50) return 'webp';
  return null;
}
