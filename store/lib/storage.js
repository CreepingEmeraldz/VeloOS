// Where the store keeps what is uploaded: a public Vercel Blob store. On a computer without one (npm run dev, npm test)
// a folder stands in for it.
import { BlobNotFoundError, BlobPreconditionFailedError, del, head, put } from '@vercel/blob';
import { mkdir, readFile, rm, stat, writeFile } from 'node:fs/promises';
import path from 'node:path';
import { sha256 } from './bytes.js';

const CATALOG = 'catalog.json';

/** The catalog as it is kept: spaces at its end make its size another one at every save, so an old copy shows. */
function written(data) {
  const rev = (data.rev ?? 0) + 1;
  const text = JSON.stringify({ ...data, rev });
  const size = new TextEncoder().encode(text).length;
  return text + ' '.repeat((((rev - size) % 64) + 64) % 64);
}

/** Somebody else saved the catalog since it was read. */
export class Changed extends Error {}

const blob = {
  direct: true, // the browser sends a firmware to Blob itself: a function takes 4.5 MB at most
  async load(exact) {
    try {
      const h = await head(CATALOG);
      for (let i = 0; ; i++) {
        const r = await fetch(`${h.url}?v=${encodeURIComponent(h.etag)}${i}`);
        if (!r.ok) throw new Error(`catalog: HTTP ${r.status}`);
        const bytes = new Uint8Array(await r.arrayBuffer());
        // its CDN may give the one before for a minute: good enough to show, never to change
        if (bytes.length === h.size || !exact) return { data: JSON.parse(new TextDecoder().decode(bytes)), etag: h.etag };
        if (i === 5) throw new Changed();
        await new Promise((next) => setTimeout(next, 1000));
      }
    } catch (e) {
      if (e instanceof BlobNotFoundError) return { data: null, etag: null };
      throw e;
    }
  },
  async save(data, etag) {
    try {
      await put(CATALOG, written(data), {
        access: 'public', contentType: 'application/json', allowOverwrite: etag !== null, cacheControlMaxAge: 60,
        ...(etag ? { ifMatch: etag } : {}),
      });
    } catch (e) {
      if (e instanceof BlobPreconditionFailedError || (!etag && /already exists/.test(e.message))) throw new Changed();
      throw e;
    }
  },
  async add(pathname, bytes, contentType) {
    return (await put(pathname, bytes, { access: 'public', addRandomSuffix: true, contentType })).url;
  },
  /** One of ours only: head() knows no other store's. */
  async read(url) {
    const h = await head(url);
    const r = await fetch(h.url);
    if (!r.ok) throw new Error(`HTTP ${r.status}`);
    return new Uint8Array(await r.arrayBuffer());
  },
  remove: (url) => del(url),
  /** A small file under a name of its own, the last one kept. */
  async keep(pathname, text) {
    await put(pathname, text, { access: 'public', contentType: 'application/json', allowOverwrite: true, cacheControlMaxAge: 60 });
  },
  async kept(pathname) {
    try {
      const h = await head(pathname);
      const r = await fetch(`${h.url}?v=${encodeURIComponent(h.etag)}`);
      if (!r.ok) throw new Error(`HTTP ${r.status}`);
      return await r.text();
    } catch (e) {
      if (e instanceof BlobNotFoundError) return null;
      throw e;
    }
  },
};

const folder = () => process.env.STORE_DIR ?? '.data';
const inFolder = (url) => {
  const p = path.join(folder(), path.normalize(url.replace(/^\/files\//, '')));
  if (!url.startsWith('/files/') || path.relative(folder(), p).startsWith('..')) throw new Error('not a file of the store');
  return p;
};
let last = Promise.resolve();
const disk = {
  direct: false,
  async load() {
    const text = await readFile(path.join(folder(), CATALOG), 'utf8').catch(() => null);
    return text === null ? { data: null, etag: null } : { data: JSON.parse(text), etag: await sha256(new TextEncoder().encode(text)) };
  },
  save(data, etag) { // one at a time
    const now = last.then(async () => {
      if ((await disk.load()).etag !== etag) throw new Changed();
      await mkdir(folder(), { recursive: true });
      await writeFile(path.join(folder(), CATALOG), written(data));
    });
    last = now.catch(() => {});
    return now;
  },
  async add(pathname, bytes) {
    const ext = path.extname(pathname);
    const url = `/files/${pathname.slice(0, -ext.length)}-${Math.random().toString(36).slice(2, 10)}${ext}`;
    await mkdir(path.dirname(inFolder(url)), { recursive: true });
    await writeFile(inFolder(url), bytes);
    return url;
  },
  async read(url) {
    await stat(inFolder(url));
    return new Uint8Array(await readFile(inFolder(url)));
  },
  remove: (url) => rm(inFolder(url), { force: true }),
  async keep(pathname, text) {
    await mkdir(path.dirname(path.join(folder(), pathname)), { recursive: true });
    await writeFile(path.join(folder(), pathname), text);
  },
  kept: (pathname) => readFile(path.join(folder(), pathname), 'utf8').catch(() => null),
};

/** null: the project has no Blob store yet. */
export function storage() {
  if (process.env.BLOB_READ_WRITE_TOKEN) return blob;
  return process.env.VERCEL ? null : disk;
}
