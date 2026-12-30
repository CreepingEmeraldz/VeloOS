// The store's catalog: the apps that came with the site (lib/bundled.js) under what the admin page added or changed.
import { UserError } from './bytes.js';
import { bundled } from './bundled.js';
import { Changed, storage } from './storage.js';

const EMPTY = { apps: {}, firmware: [] };

/** exact: no copy that may be a minute old. */
export async function load(exact = false) {
  const s = storage();
  const { data, etag } = s ? await s.load(exact) : { data: null, etag: null };
  return { data: { ...structuredClone(EMPTY), ...data }, etag };
}

/** Reads, lets [edit] change it, writes; again when somebody else wrote in between. */
export async function change(edit) {
  const s = storage();
  if (!s) throw new UserError('Connect a public Blob store to the Vercel project first (Storage › Create › Blob, with a read-write token).', 503);
  for (let i = 0; i < 4; i++) {
    const { data, etag } = await load(true);
    const out = await edit(data);
    try {
      await s.save(data, etag);
      return out;
    } catch (e) {
      if (!(e instanceof Changed)) throw e;
    }
  }
  throw new UserError('Somebody else is changing the store: try again.', 409);
}

/** Every app, hidden ones too: the newest uploads first, then the site's own as apps.json has them. An uploaded one takes the place of the site's own with that id. */
export function allApps(data) {
  const byId = new Map(bundled.map((a) => [a.id, a]));
  for (const [id, a] of Object.entries(data.apps)) byId.set(id, { ...byId.get(id), ...a, id });
  return [...byId.values()].sort((a, b) => (b.at ?? '').localeCompare(a.at ?? ''));
}

export const shownApps = (data) =>
  allApps(data).filter((a) => !a.hidden && a.url).map(({ hidden, previous, ...a }) => ({ ...a, sizeKb: Math.ceil(a.sizeBytes / 1024) }));

export const newestFirmware = (data) => data.firmware.reduce((best, f) => (!best || f.build > best.build ? f : best), null);
