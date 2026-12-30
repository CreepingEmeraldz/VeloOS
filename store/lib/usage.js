// How much of Claude's session and week is used: Claude Code on the owner's computer tells it (../tools/claude-usage.mjs),
// the owner's phone reads it for the watch. One key for both, made from the admin password, shown on the admin page.
import { createHash, createHmac, timingSafeEqual } from 'node:crypto';
import { UserError } from './bytes.js';
import { hasPassword } from './session.js';

const digest = (s) => createHash('sha256').update(s).digest();
const made = (what) => createHmac('sha256', digest(process.env.ADMIN_PASSWORD ?? '')).update(what).digest('base64url');
export const usageKey = () => made('claude usage key');
/** The file's name: a public Blob store gives a file to whoever knows its address, so nobody else can. */
export const usageFile = () => `usage/${made('claude usage file')}.json`;

export function mustHaveKey(request) {
  const said = (request.headers.get('authorization') ?? '').replace(/^Bearer /, '');
  if (!hasPassword() || !timingSafeEqual(digest(said), digest(usageKey()))) throw new UserError('That is not the key.', 401);
}

/** Only the numbers, whatever else came. */
export function readUsage(o) {
  const one = (w) => {
    const pct = Number(w?.used_percentage), at = Number(w?.resets_at);
    return Number.isFinite(pct) && Number.isFinite(at) && pct >= 0 && pct <= 1000 && at > 0 ? { used_percentage: Math.round(pct), resets_at: Math.round(at) } : null;
  };
  const five_hour = one(o?.five_hour), seven_day = one(o?.seven_day);
  if (!five_hour && !seven_day) throw new UserError('No usage in that.');
  return { five_hour, seven_day, at: Math.floor(Date.now() / 1000) };
}
