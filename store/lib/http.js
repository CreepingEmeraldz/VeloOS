import { UserError } from './bytes.js';

export const json = (body, status = 200, headers = {}) =>
  new Response(JSON.stringify(body), { status, headers: { 'Content-Type': 'application/json; charset=utf-8', 'Cache-Control': 'no-store', ...headers } });

/** The phones and the front page: Vercel keeps the answer five minutes, and gives the old one while it asks for a new one. */
export const shared = { 'Cache-Control': 'public, max-age=0, s-maxage=300, stale-while-revalidate=600', 'Access-Control-Allow-Origin': '*' };

/** A handler whose errors reach the page as { error }. */
export const guarded = (handle) => async (request) => {
  try {
    return await handle(request);
  } catch (e) {
    if (e instanceof UserError) return json({ error: e.message }, e.status);
    console.error(e);
    return json({ error: `The store's server failed: ${e.message}` }, 500);
  }
};
