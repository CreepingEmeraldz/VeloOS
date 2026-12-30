// The one person who may change the store. The password is the ADMIN_PASSWORD variable of the Vercel project; a
// signed cookie remembers it for twelve hours. Another password ends every session.
import { createHash, createHmac, timingSafeEqual } from 'node:crypto';
import { UserError } from './bytes.js';

const NAME = '__Host-store';
const LASTS_S = 12 * 3600;
const PASSWORD_MIN = 12;

const password = () => process.env.ADMIN_PASSWORD ?? '';
export const hasPassword = () => password().length >= PASSWORD_MIN;
const digest = (s) => createHash('sha256').update(s).digest();
const sign = (until) => createHmac('sha256', digest('store session ' + password())).update(String(until)).digest('base64url');
const cookie = (value, age) => `${NAME}=${value}; Path=/; Max-Age=${age}; HttpOnly; Secure; SameSite=Strict`;

/** The cookie of a new session. */
export async function signIn(said) {
  if (!hasPassword()) throw new UserError(`Set ADMIN_PASSWORD (${PASSWORD_MIN} letters or more) in the Vercel project, then deploy again.`, 503);
  await new Promise((r) => setTimeout(r, 800)); // (guessing takes its time)
  if (!timingSafeEqual(digest(String(said ?? '')), digest(password()))) throw new UserError('That is not the password.', 401);
  const until = Math.floor(Date.now() / 1000) + LASTS_S;
  return cookie(`${until}.${sign(until)}`, LASTS_S);
}

export const signOut = () => cookie('', 0);

export function isIn(request) {
  if (!hasPassword()) return false;
  const value = (request.headers.get('cookie') ?? '').split(/;\s*/).find((c) => c.startsWith(NAME + '='))?.slice(NAME.length + 1);
  const [until, mac] = (value ?? '').split('.');
  if (!/^\d+$/.test(until ?? '') || !mac || Number(until) < Date.now() / 1000) return false;
  return timingSafeEqual(digest(mac), digest(sign(until)));
}

/** Throws unless the request comes from the store's own page, from someone signed in. */
export function mustBeIn(request) {
  const origin = request.headers.get('origin');
  const host = request.headers.get('x-forwarded-host') ?? request.headers.get('host') ?? new URL(request.url).host;
  if (request.method !== 'GET' && (!origin || new URL(origin).host !== host)) throw new UserError('That came from another site.', 403);
  if (!isIn(request)) throw new UserError('Sign in first.', 401);
}
