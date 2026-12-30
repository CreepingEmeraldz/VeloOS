#!/usr/bin/env node
// Claude Code's status line that also tells the watch: how much of the 5-hour session and of the week is used goes to
// your own watch store (store/api/usage.js), and IDK Companion shows it in the Claude Usage app. Only those two
// percentages and the times they start again are sent.
//
//   node tools/claude-usage.mjs set CODE      the code of the store's admin page (Claude Usage › Copy the code)
//   node tools/claude-usage.mjs test          is the code right?
//
// Then in ~/.claude/settings.json (forward slashes, also on Windows):
//   "statusLine": { "type": "command", "command": "node F:/path/to/figOS/tools/claude-usage.mjs" }
//
// Claude Code gives the numbers to a Claude subscription's session after its first answer. Something is sent when they
// changed, at most every ten minutes and forty times a day (a free Blob store takes 2,000 uploads a month).
import { spawn } from 'node:child_process';
import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { homedir } from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const folder = process.env.WATCH_USAGE_DIR ?? path.join(homedir(), '.claude');
const CODE = path.join(folder, 'watch-usage-code');
const SENT = path.join(folder, 'watch-usage-sent.json');
const EVERY_S = 600, A_DAY = 40;
const json = async (f) => JSON.parse(await readFile(f, 'utf8').catch(() => '{}'));

async function send(method, body) {
  const [url, key] = (await readFile(CODE, 'utf8')).trim().split('#');
  return fetch(url, { method, body, headers: { Authorization: `Bearer ${key}`, 'Content-Type': 'application/json' }, signal: AbortSignal.timeout(20000) });
}

const [what, arg] = process.argv.slice(2);
if (what === 'set') {
  if (!/^https?:\/\/[^#]+\/api\/usage#[\w-]{20,}$/.test(arg ?? '')) { console.error('That is not a code from the admin page.'); process.exit(1); }
  await mkdir(folder, { recursive: true });
  await writeFile(CODE, arg, { mode: 0o600 });
  console.log(`Kept in ${CODE}`);
} else if (what === 'test') {
  const r = await send('GET').catch((e) => ({ status: 0, why: e.message }));
  console.log(r.status === 200 || r.status === 404 ? 'The code is right.' : r.status === 401 ? 'The store does not know this code: copy it again.' : `No answer from the store (${r.status || r.why}).`);
} else if (what === 'send') {
  await send('POST', arg).catch(() => {});
} else {
  let input = '';
  for await (const c of process.stdin) input += c;
  let limits = {};
  try { limits = JSON.parse(input).rate_limits ?? {}; } catch { /* nothing to show */ }
  const { five_hour, seven_day } = limits;
  const pct = (w) => Math.round(w.used_percentage);
  console.log([five_hour && `Session ${pct(five_hour)}%`, seven_day && `Week ${pct(seven_day)}%`].filter(Boolean).join(' · ') || 'Claude');
  if (five_hour || seven_day) {
    const body = JSON.stringify({ five_hour, seven_day });
    const sent = await json(SENT).catch(() => ({}));
    const now = Date.now() / 1000, day = new Date().toDateString(), n = sent.day === day ? sent.n : 0;
    const mark = `${five_hour ? pct(five_hour) : ''}/${seven_day ? pct(seven_day) : ''}/${five_hour?.resets_at}`;
    const code = await readFile(CODE, 'utf8').catch(() => '');
    if (code && sent.mark !== mark && now - (sent.at ?? 0) >= EVERY_S && n < A_DAY) {
      await writeFile(SENT, JSON.stringify({ mark, at: now, day, n: n + 1 }));
      spawn(process.execPath, [fileURLToPath(import.meta.url), 'send', body], { detached: true, stdio: 'ignore', windowsHide: true }).unref();   // (the line doesn't wait for it)
    }
  }
}
