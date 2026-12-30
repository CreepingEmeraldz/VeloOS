// A firmware image as boards/wp2/firmware/build makes it (target/fw-wp2.bin): the watch's own update file. It says
// itself which watch it is for and which build it is, and two checksums prove it whole.
import { UserError, crc32 } from './bytes.js';

export const FIRMWARE_MAX = 64 * 1024 * 1024;
const BOARD = 'jx402_01_3089c'; // the CMF Watch Pro 2
const HEAD = 0x400;

/** { build }: its version code. */
export function readFirmware(b) {
  const text = (from, to) => new TextDecoder('latin1').decode(b.subarray(from, to));
  if (b.length < 2 * HEAD || text(0, 4) !== 'AOTA') {
    throw new UserError('This is not a firmware image. Pick target/fw-wp2.bin.');
  }
  const v = new DataView(b.buffer, b.byteOffset, b.byteLength);
  const from = v.getUint16(0x12, true);
  const to = v.getUint32(0x14, true);
  if (from < HEAD || to < from || to > b.length) throw new UserError('The image was cut short: build it, or copy it, again.');
  if (crc32(b.subarray(8, HEAD)) !== v.getUint32(4, true) || crc32(b.subarray(from, to)) !== v.getUint32(0x18, true)) {
    throw new UserError('The image is damaged: its checksum is wrong.');
  }
  const about = text(HEAD, HEAD + 2048);
  const tag = (name) => about.match(new RegExp(`<${name}>([^<]*)</${name}>`))?.[1] ?? '';
  if (tag('board_name') !== BOARD) throw new UserError('This image is for another watch, not the CMF Watch Pro 2.');
  const build = Number(tag('version_code'));
  if (!Number.isInteger(build) || build <= 0) throw new UserError('The image does not say its build number.');
  return { build };
}
