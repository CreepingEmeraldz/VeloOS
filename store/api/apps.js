// GET /api/apps: what IDK Companion and the front page show. The site's own apps are there even when Blob isn't.
import { load, shownApps } from '../lib/catalog.js';
import { json, shared } from '../lib/http.js';

export default {
  async fetch(request) {
    if (request.method !== 'GET' && request.method !== 'HEAD') return json({ error: 'GET only' }, 405);
    try {
      return json({ apps: shownApps((await load()).data) }, 200, shared);
    } catch (e) {
      console.error(e);
      return json({ apps: shownApps({ apps: {} }) });
    }
  },
};
