// GET: am I signed in, and is the project set up? POST { password }. DELETE.
import { guarded, json } from '../lib/http.js';
import { hasPassword, isIn, signIn, signOut } from '../lib/session.js';
import { storage } from '../lib/storage.js';

export default {
  fetch: guarded(async (request) => {
    if (request.method === 'POST') {
      const { password } = await request.json().catch(() => ({}));
      return json({ in: true }, 200, { 'Set-Cookie': await signIn(password) });
    }
    if (request.method === 'DELETE') return json({ in: false }, 200, { 'Set-Cookie': signOut() });
    return json({ in: isIn(request), password: hasPassword(), storage: storage() !== null });
  }),
};
