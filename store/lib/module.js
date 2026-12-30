// An app for the watch: a WebAssembly module with what it is in two custom sections (tools/wasm/figos_app.h, FIG_APP and
// FIG_ICON). Read here as components/figos/sys/wasm_apps.c reads it.
import { UserError } from './bytes.js';

export const MODULE_MAX = 256 * 1024;

function sections(b) {
  const out = [];
  let i = 8;
  const leb = () => {
    let v = 0;
    for (let shift = 0; shift < 35; shift += 7) {
      if (i >= b.length) throw new UserError('The file ends in the middle: it was cut short.');
      const x = b[i++];
      v += (x & 127) * 2 ** shift;
      if (x < 128) return v;
    }
    throw new UserError('This is not a whole WebAssembly file.');
  };
  while (i < b.length) {
    const id = b[i++];
    const len = leb();
    const end = i + len;
    if (end > b.length) throw new UserError('The file ends in the middle: it was cut short.');
    const s = { id, name: '', from: i, end };
    if (id === 0) {
      const n = leb();
      s.name = new TextDecoder().decode(b.subarray(i, i + n));
      s.from = i + n;
    } else if (id === 7) {
      s.names = [];
      for (let left = leb(); left > 0; left--) {
        const n = leb();
        s.names.push(new TextDecoder().decode(b.subarray(i, i + n)));
        i += n + 1;
        leb();
      }
    }
    out.push(s);
    i = end;
  }
  return out;
}

/** { id, name, seed, kind, art }: kind 'face' for one that is only a watch face; art: its icon, or null. */
export function readModule(b) {
  if (b.length > MODULE_MAX) throw new UserError('It is bigger than the watch takes: 256 KB at most.');
  if (b.length < 8 || b[0] !== 0 || b[1] !== 0x61 || b[2] !== 0x73 || b[3] !== 0x6d) {
    throw new UserError('This is not a .wasm file.');
  }
  const all = sections(b);
  const manifest = all.find((s) => s.name === 'figos_app');
  if (!manifest) throw new UserError('This .wasm is not a watch app: it has no FIG_APP line.');
  const said = Object.fromEntries(
    new TextDecoder().decode(b.subarray(manifest.from, manifest.end)).split('\n').filter((l) => l.includes('='))
      .map((l) => [l.slice(0, l.indexOf('=')), l.slice(l.indexOf('=') + 1).trim()]),
  );
  if (!/^[a-z][a-z0-9_-]{0,14}$/.test(said.id ?? '')) throw new UserError('Its id has to be 1 to 15 of a-z 0-9 _ -.');
  const exports = all.find((s) => s.id === 7)?.names ?? [];
  const icon = all.find((s) => s.name === 'figos_icon');
  return {
    id: said.id,
    name: said.name || said.id,
    seed: /^[0-9a-f]{6}$/i.test(said.seed ?? '') ? said.seed.toUpperCase() : 'D97757',
    kind: exports.includes('face_draw') && !exports.includes('draw') ? 'face' : 'app',
    art: icon ? readArt(b.subarray(icon.from, icon.end)) : null,
  };
}

/** The biggest of the icon's sizes, on its disc: { d, rgba }. */
function readArt(p) {
  const colours = p[2] | (p[3] << 8);
  let i = 4 + colours * 4;
  if (p[0] !== 1 || p[1] < 1 || colours < 1 || colours > 256 || p.length < i + 5) return null;
  const pal = (n) => [p[4 + n * 4 + 2], p[4 + n * 4 + 1], p[4 + n * 4]];
  const [d, x0, y0, w, h] = p.subarray(i, i + 5);
  i += 5;
  if (x0 + w > d || y0 + h > d || p.length < i + w * h) return null;
  const rgba = new Uint8ClampedArray(d * d * 4);
  for (let y = 0; y < d; y++) {
    for (let x = 0; x < d; x++) {
      const inside = x >= x0 && x < x0 + w && y >= y0 && y < y0 + h;
      const n = inside ? p[i + (y - y0) * w + x - x0] : 0;
      const [r, g, b] = pal(n < colours ? n : 0);
      const edge = d / 2 - Math.hypot(x + 0.5 - d / 2, y + 0.5 - d / 2) + 0.5;
      rgba.set([r, g, b, 255 * Math.min(1, Math.max(0, edge))], (y * d + x) * 4);
    }
  }
  return { d, rgba };
}
