// The whole site on Vercel with one command: npm run deploy. The first time it signs you in, makes the project and its
// Blob store, and asks for the admin password (Vercel keeps it; nothing is written here). After that it only deploys.
// npm run password: another admin password, then a deploy, which it needs to count.
import { spawnSync } from 'node:child_process';
import { existsSync } from 'node:fs';
import path from 'node:path';
import { createInterface } from 'node:readline';
import { Writable } from 'node:stream';

const PROJECT = 'idk-watch-store';
const root = path.resolve(import.meta.dirname, '..');
const vercel = (args, quiet = false, input = undefined) =>
  spawnSync(`npx --yes vercel@69 ${args}`, {
    cwd: root, shell: true, encoding: 'utf8', input,
    stdio: input !== undefined ? ['pipe', 'inherit', 'inherit'] : quiet ? ['ignore', 'pipe', 'pipe'] : 'inherit',
  });
/** A line typed here, not shown. */
const hidden = (question) =>
  new Promise((resolve) => {
    const rl = createInterface({ input: process.stdin, output: new Writable({ write: (c, e, done) => done() }), terminal: true });
    rl.on('SIGINT', () => process.exit(130));
    process.stdout.write(question);
    rl.question('', (line) => { rl.close(); process.stdout.write('\n'); resolve(line.trim()); });
  });
async function choosePassword() {
  console.log('\nThe admin password: 12 letters or more. It is not shown while you type.');
  for (;;) {
    const one = await hidden('Password: ');
    if (one.length < 12) { console.log(`That has ${one.length}. It needs 12 or more.`); continue; }
    if ((await hidden('Again: ')) !== one) { console.log('Those two differ. Once more.'); continue; }
    const r = vercel('env add ADMIN_PASSWORD production --sensitive --force --confirm-name ADMIN_PASSWORD --yes', false, one);
    if (r.status !== 0) { console.error('\nVercel did not take it. Run npm run password again.'); process.exit(1); }
    return;
  }
}
const step = (what, args) => {
  console.log(`\n${what}`);
  if (vercel(args).status !== 0) {
    console.error(`\nThat did not work: vercel ${args}\nPut it right, then run npm run deploy again: what is done stays done.`);
    process.exit(1);
  }
};

if (vercel('whoami', true).status !== 0) step('Sign in to Vercel', 'login');
if (!existsSync(path.join(root, '.vercel', 'project.json'))) {
  vercel(`project add ${PROJECT}`, true); // (fails when it exists: the link below then finds it)
  step(`The project ${PROJECT}`, `link --yes --project ${PROJECT}`);
}
const env = () => vercel('env ls production', true).stdout ?? '';
let has = env();
if (!has.includes('BLOB_READ_WRITE_TOKEN')) step('A public Blob store for what you upload', 'blob create-store watch-store --access public --yes');
if (process.argv[2] === 'password' || !has.includes('ADMIN_PASSWORD')) await choosePassword();
step('Deploying', 'deploy --prod --yes');
has = env();
if (!has.includes('BLOB_READ_WRITE_TOKEN')) {
  console.log('\nThe Blob store has no read-write token here. In the Vercel project: Storage › watch-store › Projects › Connect, tick "Add a read-write token env var", then npm run deploy again.');
}
console.log('\nPut the address above in IDK Companion (System tab, Store address), and open it with /admin to manage the store.');
