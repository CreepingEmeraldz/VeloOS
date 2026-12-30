// The apps that come with the site: apps.json's, from ../wasm-apps, into public/apps and lib/bundled.js. An app whose
// file changed gets the next version code, so the phones see an update. Run it after building an app: npm run bundle
import { access, readFile, readdir, unlink, writeFile } from 'node:fs/promises';
import { sha256 } from '../lib/bytes.js';
import { readModule } from '../lib/module.js';
import { png } from '../lib/png.js';

const here = (p) => new URL(p, import.meta.url);
const was = await import('../lib/bundled.js').then((m) => m.bundled, () => []);
const out = [];
for (const a of JSON.parse(await readFile(here('../apps.json'), 'utf8'))) {
  const bytes = new Uint8Array(await readFile(here(`../../wasm-apps/${a.file ?? `${a.id}/${a.id}.wasm`}`)));
  const is = readModule(bytes);
  if (is.id !== a.id) throw new Error(`${a.id}: the file says it is ${is.id}`);
  const sha = await sha256(bytes);
  const before = was.find((w) => w.id === a.id);
  const versionCode = before ? before.versionCode + (before.sha256 === sha ? 0 : 1) : 1;
  const base = `/apps/${a.id}-${versionCode}`;
  await writeFile(here(`../public${base}.wasm`), bytes);
  if (is.art) await writeFile(here(`../public${base}.png`), png(is.art));
  const shot = `/shots/${a.id}.webp`;
  await access(here(`../public${shot}`));
  const shots = [shot];
  for (let i = 2; await access(here(`../public/shots/${a.id}-${i}.webp`)).then(() => true, () => false); i++) shots.push(`/shots/${a.id}-${i}.webp`);
  out.push({
    id: a.id, name: is.name, description: a.description, about: a.about ?? '', author: a.author, version: `1.${versionCode - 1}`, versionCode,
    sizeBytes: bytes.length, kind: a.kind, seed: is.seed, url: `${base}.wasm`, sha256: sha, icon: is.art ? `${base}.png` : null, shot, shots,
  });
  if (before?.sha256 !== sha) console.log(`${is.name}: version ${versionCode}, ${bytes.length} bytes`);
}
await writeFile(here('../lib/bundled.js'), `// Made by tools/bundle.js from apps.json.\nexport const bundled = ${JSON.stringify(out, null, 2)};\n`);
// what no app here names any more; the version before stays, for a phone that read the list a minute ago
const named = new Set(out.flatMap((a) => [a.versionCode, a.versionCode - 1].flatMap((v) => [`${a.id}-${v}.wasm`, `${a.id}-${v}.png`])));
for (const f of await readdir(here('../public/apps'))) if (!named.has(f)) await unlink(here(`../public/apps/${f}`));
