// GET /api/firmware: { latest: { build, version, notes, sizeBytes, url, sha256, at } } or { latest: null }.
import { load, newestFirmware } from '../lib/catalog.js';
import { guarded, json, shared } from '../lib/http.js';

export default {
  fetch: guarded(async (request) => {
    if (request.method !== 'GET' && request.method !== 'HEAD') return json({ error: 'GET only' }, 405);
    return json({ latest: newestFirmware((await load()).data) }, 200, shared);
  }),
};
