// The site on this computer, without Vercel: npm run dev, then http://localhost:3000. What is uploaded goes to .data/.
// The admin password here is ADMIN_PASSWORD, or the one this prints.
import { randomBytes } from 'node:crypto';
import { createServer } from 'node:http';
import { readFile } from 'node:fs/promises';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

const TYPES = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.css': 'text/css', '.svg': 'image/svg+xml', '.png': 'image/png', '.webp': 'image/webp', '.jpg': 'image/jpeg', '.ttf': 'font/ttf', '.wasm': 'application/wasm', '.bin': 'application/octet-stream', '.txt': 'text/plain' };
const root = path.resolve(import.meta.dirname, '..');
const headers = JSON.parse(await readFile(path.join(root, 'vercel.json'), 'utf8')).headers[0].headers.map((h) => [h.key, h.value]);

async function file(folder, name) {
  const p = path.join(folder, path.normalize(name));
  if (path.relative(folder, p).startsWith('..')) return null;
  const body = await readFile(p).catch(() => null);
  return body && new Response(body, { headers: { 'Content-Type': TYPES[path.extname(p)] ?? 'application/octet-stream' } });
}

/** What Vercel does with a request: its functions, then its files. */
export async function answer(request) {
  const { pathname } = new URL(request.url);
  const api = pathname.match(/^\/api\/([a-z]+)$/);
  if (api) {
    const m = await import(pathToFileURL(path.join(root, 'api', `${api[1]}.js`))).catch(() => null);
    return m ? m.default.fetch(request) : new Response('no such function', { status: 404 });
  }
  if (pathname === '/dev/upload' && request.method === 'POST') { // Blob's part (api/upload.js)
    const { mustBeIn } = await import('../lib/session.js');
    const { storage } = await import('../lib/storage.js');
    mustBeIn(request);
    return Response.json({ url: await storage().add('firmware/fw-wp2.bin', new Uint8Array(await request.arrayBuffer())) });
  }
  if (pathname.startsWith('/files/')) {
    const r = await file(path.resolve(process.env.STORE_DIR ?? path.join(root, '.data')), pathname.slice(7));
    if (r) return r;
  }
  const at = pathname === '/' ? '/index.html' : path.extname(pathname) ? pathname : `${pathname}.html`;
  return (await file(path.join(root, 'public'), at)) ?? new Response('Not found', { status: 404 });
}

export const serve = (port) => new Promise((ready) => {
  const server = createServer(async (req, res) => {
    const body = [];
    for await (const c of req) body.push(c);
    const has = req.method !== 'GET' && req.method !== 'HEAD';
    const r = await answer(new Request(`http://${req.headers.host}${req.url}`, { method: req.method, headers: req.headers, body: has ? Buffer.concat(body) : undefined }))
      .catch((e) => { console.error(e); return Response.json({ error: e.message }, { status: e.status ?? 500 }); });
    for (const [k, v] of headers) res.setHeader(k, v);
    r.headers.forEach((v, k) => res.setHeader(k, v));
    res.writeHead(r.status);
    res.end(Buffer.from(await r.arrayBuffer()));
  });
  server.listen(port, '127.0.0.1', () => ready(server));
});

if (import.meta.main) {
  process.chdir(root);
  if (!process.env.ADMIN_PASSWORD) {
    process.env.ADMIN_PASSWORD = randomBytes(9).toString('base64url');
    console.log(`admin password for this run: ${process.env.ADMIN_PASSWORD}`);
  }
  const port = Number(process.env.PORT ?? 3000);
  await serve(port);
  console.log(`http://localhost:${port}   (manage it: http://localhost:${port}/admin)`);
}
