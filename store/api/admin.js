// What the admin page does. GET: everything in the store. POST ?do=app | hide | firmware | firmware-remove.
import { UserError, hex, sha256 } from '../lib/bytes.js';
import { allApps, change, load } from '../lib/catalog.js';
import { readFirmware } from '../lib/firmware.js';
import { guarded, json } from '../lib/http.js';
import { MODULE_MAX, readModule } from '../lib/module.js';
import { pictureKind, png } from '../lib/png.js';
import { mustBeIn } from '../lib/session.js';
import { storage } from '../lib/storage.js';
import { usageKey } from '../lib/usage.js';

const KINDS = ['app', 'game', 'face'];
const SHOT_MAX = 1536 * 1024;
const SHOTS = 5;
const line = (v, max) => String(v ?? '').replace(/\s+/g, ' ').trim().slice(0, max);
const lines = (v, max) => String(v ?? '').replace(/\r/g, '').split('\n').map((l) => line(l, max)).join('\n').trim().slice(0, max);
const bytesOf = async (f) => (f && typeof f !== 'string' && f.size > 0 ? new Uint8Array(await f.arrayBuffer()) : null);

async function everything() {
  const { data } = await load(true);
  return json({ apps: allApps(data), firmware: [...data.firmware].sort((a, b) => b.build - a.build), direct: storage()?.direct ?? false, usage: usageKey() });
}

/** A new app, a new version of one, or only other words about it. */
async function saveApp(request) {
  const form = await request.formData();
  const module = await bytesOf(form.get('module'));
  const shots = (await Promise.all(form.getAll('shot').slice(0, SHOTS).map(bytesOf))).filter(Boolean);
  if (module && module.length > MODULE_MAX) throw new UserError('It is bigger than the watch takes: 256 KB at most.');
  if (shots.some((s) => s.length > SHOT_MAX || !pictureKind(s))) throw new UserError('A picture has to be a PNG, JPEG or WebP of 1.5 MB at most.');
  const is = module ? readModule(module) : null;
  const id = is?.id ?? line(form.get('id'), 15);
  const sha = module ? await sha256(module) : '';
  const s = storage();
  const known = allApps((await load()).data).find((a) => a.id === id);
  if (!module && !known) throw new UserError('Pick its .wasm file first.');

  // the files first: the catalog never names one that isn't there
  const files = {};
  if (s && module && sha !== known?.sha256) {
    files.url = await s.add(`apps/${id}.wasm`, module, 'application/wasm');
    if (is.art) files.icon = await s.add(`apps/${id}.png`, png(is.art), 'image/png');
  }
  if (s && shots.length) {
    files.shots = await Promise.all(shots.map((p) => s.add(`shots/${id}.${pictureKind(p)}`, p, `image/${pictureKind(p).replace('jpg', 'jpeg')}`)));
  }

  let gone;
  const saved = await change((data) => {
    const was = allApps(data).find((a) => a.id === id);
    const now = { ...data.apps[id] };
    now.name = is?.name ?? was.name;
    now.description = line(form.get('description'), 400);
    if (form.has('about')) now.about = lines(form.get('about'), 1500);
    now.author = line(form.get('author'), 60);
    now.version = line(form.get('version'), 16) || was?.version || '1.0';
    now.kind = KINDS.includes(form.get('kind')) ? form.get('kind') : is?.kind ?? was?.kind ?? 'app';
    if (files.shots) Object.assign(now, { shot: files.shots[0], shots: files.shots });
    if (files.url) {
      Object.assign(now, { url: files.url, sha256: sha, sizeBytes: module.length, seed: is.seed, icon: files.icon ?? null });
      now.versionCode = (was?.versionCode ?? 0) + 1;
      now.at = new Date().toISOString();
      gone = now.previous; // the version before stays: a phone may have read the catalog a minute ago
      now.previous = data.apps[id]?.url;
    }
    data.apps[id] = now;
    return { ...was, ...now, id };
  });
  if (gone) await s.remove(gone).catch(() => {});
  return json({ app: saved });
}

const hide = async (request) => {
  const { id, hidden } = await request.json();
  await change((data) => {
    if (!allApps(data).some((a) => a.id === id)) throw new UserError('No such app.', 404);
    data.apps[id] = { ...data.apps[id], hidden: Boolean(hidden) };
  });
  return json({ ok: true });
};

/** The image is in the storage already (api/upload.js): read whole, checked, then named in the catalog. */
async function saveFirmware(request) {
  const { url, version, notes } = await request.json();
  const s = storage();
  if (!s || typeof url !== 'string') throw new UserError('No image came.');
  try {
    const image = await s.read(url);
    const { build } = readFirmware(image);
    const firmware = {
      build, version: line(version, 18) || hex(build), notes: lines(notes, 600), sizeBytes: image.length, url,
      sha256: await sha256(image), at: new Date().toISOString(),
    };
    await change((data) => {
      if (data.firmware.some((f) => f.build === build)) {
        throw new UserError(`Build ${hex(build)} is in the store already. Build the new one with a higher --version-code.`, 409);
      }
      data.firmware.push(firmware);
    });
    return json({ firmware });
  } catch (e) { // what isn't in the catalog isn't kept
    const named = await load().then(({ data }) => data.firmware.some((f) => f.url === url), () => true);
    if (!named) await s.remove(url).catch(() => {});
    throw e;
  }
}

const removeFirmware = async (request) => {
  const { build } = await request.json();
  const gone = await change((data) => {
    const i = data.firmware.findIndex((f) => f.build === build);
    if (i < 0) throw new UserError('No such firmware.', 404);
    return data.firmware.splice(i, 1)[0];
  });
  await storage().remove(gone.url).catch(() => {});
  return json({ ok: true });
};

const DO = { app: saveApp, hide, firmware: saveFirmware, 'firmware-remove': removeFirmware };

export default {
  fetch: guarded(async (request) => {
    mustBeIn(request);
    if (request.method === 'GET') return everything();
    const act = DO[new URL(request.url).searchParams.get('do')];
    if (request.method !== 'POST' || !act) return json({ error: 'No such thing to do.' }, 404);
    return act(request);
  }),
};
