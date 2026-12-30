import assert from 'node:assert/strict';
import { mkdtemp, readFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { after, before, test } from 'node:test';
import { crc32, sha256 } from '../lib/bytes.js';
import { bundled } from '../lib/bundled.js';
import { readFirmware } from '../lib/firmware.js';
import { readModule } from '../lib/module.js';
import { serve } from '../tools/dev.js';

process.env.STORE_DIR = await mkdtemp(path.join(tmpdir(), 'store-'));
process.env.ADMIN_PASSWORD = 'a test password';
delete process.env.BLOB_READ_WRITE_TOKEN;
let server;
let base;
before(async () => { server = await serve(0); base = `http://127.0.0.1:${server.address().port}`; });
after(async () => { server.close(); await rm(process.env.STORE_DIR, { recursive: true, force: true }); });

let cookie = '';
const get = (p) => fetch(base + p, { headers: { cookie } }).then(async (r) => ({ status: r.status, body: await r.json(), headers: r.headers }));
const post = (p, body, headers = {}) => fetch(base + p, {
  method: 'POST', body: body instanceof FormData || body instanceof Uint8Array ? body : JSON.stringify(body), headers: { cookie, origin: base, ...headers },
}).then(async (r) => ({ status: r.status, body: await r.json(), headers: r.headers }));

/** A module as FIG_APP makes it: the manifest, and its exports. */
function moduleOf(id, name, exports = ['draw']) {
  const s = (t) => [t.length, ...Buffer.from(t)];
  const section = (n, body) => [n, ...(body.length < 128 ? [body.length] : [128 | (body.length & 127), body.length >> 7]), ...body];
  return new Uint8Array([
    0, 0x61, 0x73, 0x6d, 1, 0, 0, 0,
    ...section(7, [exports.length, ...exports.flatMap((e, i) => [...s(e), 0, i])]),
    ...section(0, [...s('figos_app'), ...Buffer.from(`abi=1\nid=${id}\nname=${name}\nseed=9BC2E5\nicon=add\n`)]),
  ]);
}
/** A small image with a whole one's header. */
function imageOf(build, board = 'jx402_01_3089c') {
  const b = Buffer.alloc(0x1000, 7);
  b.write('AOTA', 0, 'latin1');
  b.write(`<ota><version_code>0x${build.toString(16)}</version_code><board_name>${board}</board_name></ota>`, 0x400, 'latin1');
  b.writeUInt16LE(0x400, 0x12);
  b.writeUInt32LE(0xf00, 0x14);
  b.writeUInt32LE(crc32(b.subarray(0x400, 0xf00)), 0x18);
  b.writeUInt32LE(crc32(b.subarray(8, 0x400)), 4);
  return new Uint8Array(b);
}
const form = (o) => {
  const f = new FormData();
  for (const [k, v] of Object.entries(o)) f.set(k, v instanceof Uint8Array ? new Blob([v]) : v);
  return f;
};

test('the apps that come with the site are whole', async () => {
  assert.ok(bundled.length >= 10);
  for (const a of bundled) {
    const file = new Uint8Array(await readFile(new URL(`../public${a.url}`, import.meta.url)));
    assert.equal(await sha256(file), a.sha256, a.id);
    assert.equal(readModule(file).id, a.id);
    assert.equal(file.length, a.sizeBytes);
    assert.ok(a.description.length > 10 && a.about.length > 40 && a.icon, a.id);
    assert.equal(a.shots[0], a.shot);
    for (const s of [a.icon, ...a.shots]) assert.ok((await readFile(new URL(`../public${s}`, import.meta.url))).length > 500, s);
  }
});

test('phones get the list, with what IDK Companion reads', async () => {
  const { status, body, headers } = await get('/api/apps');
  assert.equal(status, 200);
  assert.match(headers.get('cache-control'), /s-maxage=300/);
  assert.equal(body.apps.length, bundled.length);
  for (const k of ['id', 'name', 'description', 'author', 'version', 'versionCode', 'sizeBytes', 'kind', 'url', 'sha256']) assert.ok(body.apps[0][k], k);
  assert.equal((await fetch(base + body.apps[0].url)).status, 200);
  assert.deepEqual((await get('/api/firmware')).body, { latest: null });
});

test('nobody changes the store without the password', async () => {
  assert.equal((await get('/api/admin')).status, 401);
  assert.equal((await post('/api/admin?do=hide', { id: 'dial', hidden: true })).status, 401);
  assert.equal((await post('/api/session', { password: 'a guess' })).status, 401);
  const r = await post('/api/session', { password: 'a test password' });
  assert.equal(r.status, 200);
  const set = r.headers.get('set-cookie');
  assert.match(set, /^__Host-store=\d+\..+; Path=\/; Max-Age=43200; HttpOnly; Secure; SameSite=Strict$/);
  cookie = set.split(';')[0];
  assert.equal((await get('/api/session')).body.in, true);
  assert.equal((await post('/api/admin?do=hide', { id: 'dial', hidden: true }, { origin: 'https://elsewhere.example' })).status, 403);
  const [until, mac] = cookie.split('=')[1].split('.');
  const real = cookie;
  cookie = `__Host-store=${Number(until) + 9999}.${mac}`;
  assert.equal((await get('/api/admin')).status, 401);
  cookie = real;
});

test('a new app, its update, its words, and hiding it', async () => {
  const one = moduleOf('hello', 'Hello');
  let r = await post('/api/admin?do=app', form({ module: one, description: 'Says  hello.', kind: 'app', version: '1.0', author: 'Me' }));
  assert.equal(r.status, 200, JSON.stringify(r.body));
  const find = async () => (await get('/api/apps')).body.apps.find((a) => a.id === 'hello');
  let a = await find();
  assert.deepEqual([a.name, a.description, a.versionCode, a.sha256, a.seed], ['Hello', 'Says hello.', 1, await sha256(one), '9BC2E5']);
  assert.deepEqual(new Uint8Array(await (await fetch(base + a.url)).arrayBuffer()), one);

  const two = moduleOf('hello', 'Hello 2');
  await post('/api/admin?do=app', form({ module: two, description: 'More.', kind: 'game', version: '1.1' }));
  a = await find();
  assert.deepEqual([a.name, a.versionCode, a.version, a.kind, a.sha256], ['Hello 2', 2, '1.1', 'game', await sha256(two)]);
  assert.equal(a.previous, undefined);

  await post('/api/admin?do=app', form({ id: 'hello', description: 'Other words.', kind: 'game', version: '1.1' }));
  a = await find();
  assert.deepEqual([a.description, a.versionCode], ['Other words.', 2]);

  await post('/api/admin?do=hide', { id: 'hello', hidden: true });
  assert.equal(await find(), undefined);
  await post('/api/admin?do=hide', { id: 'hello', hidden: false });
  assert.ok(await find());
});

test("an app of the site's own can be updated and hidden", async () => {
  const was = bundled.find((a) => a.id === 'dial');
  await post('/api/admin?do=app', form({ module: moduleOf('dial', 'Dial', ['face_draw']), description: 'New.', kind: 'face', version: '2.0' }));
  let a = (await get('/api/apps')).body.apps.filter((x) => x.id === 'dial');
  assert.equal(a.length, 1);
  assert.deepEqual([a[0].versionCode, a[0].shot, a[0].icon], [was.versionCode + 1, was.shot, null]);
  await post('/api/admin?do=hide', { id: 'dial', hidden: true });
  a = (await get('/api/apps')).body.apps;
  assert.ok(!a.some((x) => x.id === 'dial'));
});

test('files that are no app are refused, with words', async () => {
  const bad = async (module) => {
    const r = await post('/api/admin?do=app', form({ module, description: 'x' }));
    assert.equal(r.status, 400);
    return r.body.error;
  };
  assert.match(await bad(new Uint8Array(100)), /not a \.wasm/);
  assert.match(await bad(moduleOf('ok', 'x').slice(0, -5)), /cut short/);
  assert.match(await bad(new Uint8Array([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0])), /not a watch app/);
  assert.match(await bad(moduleOf('Bad Id', 'x')), /id has to be/);
  assert.match(await bad(new Uint8Array(300 * 1024)), /256 KB/);
  assert.equal((await post('/api/admin?do=app', form({ module: moduleOf('pic', 'x'), shot: new Uint8Array(50), description: 'x' }))).status, 400);
  assert.equal(readModule(moduleOf('f', 'F', ['face_draw'])).kind, 'face');
});

test('firmware: whole, for this watch, newest first', async () => {
  const publish = async (image, words = {}) => {
    const { body } = await post('/dev/upload', image);
    return post('/api/admin?do=firmware', { url: body.url, version: '2.4', notes: 'New faces.\nLonger battery.', ...words });
  };
  assert.equal((await publish(imageOf(0x10020))).status, 200);
  assert.equal((await publish(imageOf(0x1001f), { version: '2.3' })).status, 200);
  const { latest } = (await get('/api/firmware')).body;
  assert.deepEqual([latest.build, latest.version, latest.notes, latest.sizeBytes], [0x10020, '2.4', 'New faces.\nLonger battery.', 0x1000]);
  const file = new Uint8Array(await (await fetch(base + latest.url)).arrayBuffer());
  assert.equal(await sha256(file), latest.sha256);

  assert.equal((await publish(imageOf(0x10020))).status, 409);
  const broken = imageOf(0x10021);
  broken[0x800] ^= 1;
  assert.match((await publish(broken)).body.error, /damaged/);
  assert.match((await publish(imageOf(0x10021, 'another'))).body.error, /another watch/);
  assert.match((await publish(imageOf(0x10021).slice(0, 0x900))).body.error, /cut short/);
  assert.equal((await fetch(base + latest.url)).status, 200); // a refused copy takes nothing else with it
  assert.equal((await post('/api/admin?do=firmware', { url: '/files/../store.test.js', version: 'x' })).status, 500);

  await post('/api/admin?do=firmware-remove', { build: 0x10020 });
  assert.equal((await get('/api/firmware')).body.latest.build, 0x1001f);
});

test('two changes at once both stay', async () => {
  const rs = await Promise.all(['analog', 'tally', 'dice'].map((id) => post('/api/admin?do=hide', { id, hidden: true })));
  assert.ok(rs.every((r) => r.status === 200), JSON.stringify(rs.map((r) => r.body)));
  const { apps } = (await get('/api/admin')).body;
  for (const id of ['analog', 'tally', 'dice']) assert.equal(apps.find((a) => a.id === id).hidden, true, id);
});

test('the real image, when it is built', { skip: false }, async (t) => {
  const image = await readFile(new URL('../../boards/wp2/firmware/target/fw-wp2.bin', import.meta.url)).catch(() => null);
  if (!image) return t.skip('no target/fw-wp2.bin');
  assert.ok(readFirmware(new Uint8Array(image)).build >= 0x1001f);
});

test('the Claude usage: kept and given with the key only', async () => {
  const { usage } = (await get('/api/admin')).body;
  assert.match(usage, /^[\w-]{43}$/);
  const ask = (key, body) => fetch(`${base}/api/usage`, { method: body ? 'POST' : 'GET', body: body && JSON.stringify(body), headers: { Authorization: `Bearer ${key}` } });
  assert.equal((await ask('no')).status, 401);
  assert.equal((await ask('no', { five_hour: { used_percentage: 1, resets_at: 2 } })).status, 401);
  assert.equal((await ask(usage)).status, 404);
  assert.equal((await ask(usage, { hello: 1 })).status, 400);
  const five_hour = { used_percentage: 41.6, resets_at: 1800000000, email: 'nobody' };
  assert.equal((await ask(usage, { five_hour })).status, 200);
  const kept = await (await ask(usage)).json();
  assert.deepEqual(kept.five_hour, { used_percentage: 42, resets_at: 1800000000 });
  assert.equal(kept.seven_day, null);
  assert.ok(Math.abs(kept.at - Date.now() / 1000) < 5);

  // Claude Code's status line, as it runs on the computer
  const { execFile, spawn } = await import('node:child_process');
  const script = path.resolve(import.meta.dirname, '../../tools/claude-usage.mjs');
  const env = { ...process.env, WATCH_USAGE_DIR: await mkdtemp(path.join(tmpdir(), 'usage-')) };
  const run = (...args) => new Promise((done) => execFile(process.execPath, [script, ...args], { env }, (e, out) => done(out)));
  await run('set', `${base}/api/usage#${usage}`);
  assert.match(await run('test'), /is right/);
  const line = () => new Promise((done) => {
    const p = spawn(process.execPath, [script], { env });
    let out = '';
    p.stdout.on('data', (d) => { out += d; });
    p.on('close', () => done(out.trim()));
    p.stdin.end(JSON.stringify({ rate_limits: { five_hour: { used_percentage: 55.2, resets_at: 1800000100 }, seven_day: { used_percentage: 9, resets_at: 1800500000 } } }));
  });
  assert.equal(await line(), 'Session 55% · Week 9%');
  for (let i = 0; i < 50 && (await (await ask(usage)).json()).five_hour.used_percentage !== 55; i++) await new Promise((r) => setTimeout(r, 100));
  assert.equal((await (await ask(usage)).json()).seven_day.used_percentage, 9);
  await rm(env.WATCH_USAGE_DIR, { recursive: true, force: true });
});

test('several pictures and more words of an app', async () => {
  const pic = (n) => new Blob([new Uint8Array([0x89, 0x50, 0x4e, 0x47, n])]);
  const f = form({ id: 'dice', description: 'Dice.', about: 'One.\n\nTwo.', kind: 'app' });
  f.append('shot', pic(1)); f.append('shot', pic(2));
  assert.equal((await post('/api/admin?do=app', f)).status, 200);
  const a = (await get('/api/admin')).body.apps.find((x) => x.id === 'dice');
  assert.deepEqual([a.about, a.shots.length, a.shots[0] === a.shot], ['One.\n\nTwo.', 2, true]);
});
