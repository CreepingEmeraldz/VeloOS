// The owner's Claude usage, with the key from the admin page: POST { five_hour, seven_day } keeps it, GET gives it back.
import { UserError } from '../lib/bytes.js';
import { guarded, json } from '../lib/http.js';
import { storage } from '../lib/storage.js';
import { mustHaveKey, readUsage, usageFile } from '../lib/usage.js';

export default {
  fetch: guarded(async (request) => {
    mustHaveKey(request);
    const s = storage();
    if (!s) throw new UserError('The store has no Blob store yet.', 503);
    if (request.method === 'POST') {
      const usage = readUsage(await request.json().catch(() => null));
      await s.keep(usageFile(), JSON.stringify(usage));
      return json({ ok: true });
    }
    if (request.method !== 'GET') return json({ error: 'GET or POST' }, 405);
    const kept = await s.kept(usageFile());
    return kept ? json(JSON.parse(kept)) : json({ error: 'Claude Code has told nothing yet.' }, 404);
  }),
};
