// The page that manages the store. A file is read here first, so what is wrong with it is said before it is sent; the
// server reads it again.
import { upload } from '@vercel/blob/client';
import { hex, sha256 } from '../lib/bytes.js';
import { readFirmware } from '../lib/firmware.js';
import { readModule } from '../lib/module.js';

const $ = (id) => document.getElementById(id);
const KIND = { app: 'App', game: 'Game', face: 'Watch face' };
let state = { apps: [], firmware: [], direct: false };
let module = null; // the .wasm picked: { file, is, sha }
let image = null; // the firmware picked: { file, build }
let editing = null; // the app whose words are edited, with no new file

function el(tag, props = {}, ...children) {
  const e = Object.assign(document.createElement(tag), props);
  e.append(...children);
  return e;
}
function say(id, text, bad = false) {
  $(id).textContent = text;
  $(id).classList.toggle('bad', bad);
}
async function ask(url, options = {}) {
  const r = await fetch(url, options).catch(() => { throw new Error('No answer. Check your internet.'); });
  const body = await r.json().catch(() => ({}));
  if (r.status === 401 && !$('inside').hidden) door('Your session ended: sign in again.');
  if (!r.ok) throw new Error(body.error ?? `The store's server failed (${r.status}).`);
  return body;
}
const post = (url, body) => ask(url, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
/** Runs a form's work with its button off, and says what went wrong. */
async function working(button, said, work) {
  $(button).disabled = true;
  try {
    await work();
  } catch (e) {
    say(said, e.message, true);
  } finally {
    $(button).disabled = false;
  }
}

// ----- in and out -----
function door(why = '') {
  $('inside').hidden = $('out').hidden = true;
  $('door').hidden = false;
  say('s-said', why, why !== '');
  $('password').focus();
}
async function inside() {
  state = await ask('/api/admin');
  $('door').hidden = true;
  $('inside').hidden = $('out').hidden = false;
  list();
}
$('signin').addEventListener('submit', (e) => {
  e.preventDefault();
  working('password', 's-said', async () => {
    say('s-said', 'Signing in');
    await post('/api/session', { password: $('password').value });
    $('password').value = '';
    await inside();
  });
});
$('out').addEventListener('click', async () => {
  await ask('/api/session', { method: 'DELETE' }).catch(() => {});
  door();
});

// ----- files -----
function drop(zone, input, take) {
  const box = $(zone);
  for (const t of ['dragenter', 'dragover']) box.addEventListener(t, (e) => { e.preventDefault(); box.classList.add('over'); });
  for (const t of ['dragleave', 'drop']) box.addEventListener(t, (e) => { e.preventDefault(); box.classList.remove('over'); });
  box.addEventListener('drop', (e) => e.dataTransfer.files[0] && take(e.dataTransfer.files[0]));
  $(input).addEventListener('change', () => { const f = $(input).files[0]; $(input).value = ''; if (f) take(f); });
}

function clearApp() {
  module = editing = null;
  $('app').reset();
  $('module-icon').hidden = true;
  $('module-name').textContent = 'Choose the .wasm file, or drop it here';
  $('module-facts').textContent = '256 KB at most';
  $('app-title').textContent = 'Add an app';
  $('app-go').textContent = 'Put it in the store';
  $('app-cancel').hidden = true;
}
function fill(a) {
  $('description').value = a.description ?? '';
  $('about').value = a.about ?? '';
  $('kind').value = a.kind;
  $('author').value = a.author ?? '';
  $('version').value = a.version ?? '';
  $('app-cancel').hidden = false;
}
drop('module-drop', 'module', async (file) => {
  try {
    const bytes = new Uint8Array(await file.arrayBuffer());
    const is = readModule(bytes);
    const known = state.apps.find((a) => a.id === is.id);
    const sha = await sha256(bytes);
    if (!known) editing = null;
    module = { file, is };
    if (known) fill(known); else $('kind').value = is.kind;
    $('app-cancel').hidden = false;
    $('module-name').textContent = `${is.name} (${is.id})`;
    $('module-facts').textContent = `${Math.ceil(file.size / 1024)} KB, ${!known ? 'new in the store' : known.sha256 === sha ? 'the same file the store has' : 'an update'}`;
    $('app-title').textContent = known ? `Update ${is.name}` : `Add ${is.name}`;
    $('app-go').textContent = known ? 'Save' : 'Put it in the store';
    const c = $('module-icon');
    c.hidden = !is.art;
    if (is.art) {
      c.width = c.height = is.art.d;
      c.getContext('2d').putImageData(new ImageData(is.art.rgba, is.art.d), 0, 0);
    }
    say('app-said', known ? 'Write its new version number.' : '');
  } catch (e) {
    say('app-said', e.message, true);
  }
});
drop('image-drop', 'image', async (file) => {
  image = null;
  try {
    say('fw-said', 'Checking the image');
    const { build } = readFirmware(new Uint8Array(await file.arrayBuffer()));
    if (state.firmware.some((f) => f.build === build)) throw new Error(`Build ${hex(build)} is in the store already. Build the new one with a higher --version-code.`);
    image = { file, build };
    $('image-name').textContent = `Build ${hex(build)}`;
    $('image-facts').textContent = `${(file.size / 1048576).toFixed(1)} MB, whole, for the CMF Watch Pro 2`;
    say('fw-said', '');
  } catch (e) {
    $('image-name').textContent = 'Choose fw-wp2.bin, or drop it here';
    $('image-facts').textContent = 'about 18 MB';
    say('fw-said', e.message, true);
  }
});

// ----- apps -----
$('app').addEventListener('submit', (e) => {
  e.preventDefault();
  working('app-go', 'app-said', async () => {
    if (!module && !editing) throw new Error('Choose its .wasm file first.');
    const form = new FormData();
    if (module) form.set('module', module.file);
    else form.set('id', editing.id);
    for (const k of ['description', 'about', 'kind', 'version', 'author']) form.set(k, $(k).value);
    for (const f of [...$('shot').files].slice(0, 5)) form.append('shot', f);
    say('app-said', 'Saving');
    const { app } = await ask('/api/admin?do=app', { method: 'POST', body: form });
    clearApp();
    await inside();
    say('app-said', `${app.name} ${app.version} is saved.`);
  });
});
$('app-cancel').addEventListener('click', () => { clearApp(); say('app-said', ''); });

function edit(a) {
  clearApp();
  editing = a;
  fill(a);
  $('app-title').textContent = `Edit ${a.name}`;
  $('app-go').textContent = 'Save';
  $('module-name').textContent = 'Choose a newer .wasm file, if there is one';
  say('app-said', '');
  $('app-title').scrollIntoView({ behavior: 'smooth' });
  $('description').focus({ preventScroll: true });
}

// ----- firmware -----
$('fw').addEventListener('submit', (e) => {
  e.preventDefault();
  working('fw-go', 'fw-said', async () => {
    if (!image) throw new Error('Choose the image first.');
    const { file } = image;
    $('fw-bar').hidden = false;
    $('fw-bar').value = 0;
    try {
      say('fw-said', 'Uploading');
      const { url } = state.direct
        ? await upload('firmware/fw-wp2.bin', file, {
          access: 'public', handleUploadUrl: '/api/upload', contentType: 'application/octet-stream', multipart: true,
          onUploadProgress: ({ percentage }) => { $('fw-bar').value = percentage; },
        })
        : await ask('/dev/upload', { method: 'POST', body: file });
      $('fw-bar').value = 100;
      say('fw-said', 'The server checks it');
      const { firmware } = await post('/api/admin?do=firmware', { url, version: $('fw-version').value, notes: $('notes').value });
      image = null;
      $('fw').reset();
      $('image-name').textContent = 'Choose fw-wp2.bin, or drop it here';
      $('image-facts').textContent = 'about 18 MB';
      await inside();
      say('fw-said', `Firmware ${firmware.version} (${hex(firmware.build)}) is published.`);
    } finally {
      $('fw-bar').hidden = true;
    }
  });
});

// ----- what is there -----
function row(a, title, facts, off, ...buttons) {
  const pic = a.icon ? el('img', { className: 'icon', src: a.icon, alt: '' }) : el('span', { className: 'icon', textContent: title[0] });
  if (!a.icon && a.seed) pic.style.setProperty('--seed', '#' + a.seed);
  return el('li', { className: off ? 'off' : '' }, pic, el('span', { className: 'what' }, el('strong', { textContent: title }), el('small', { textContent: facts })), ...buttons);
}
const act = (label, said, work) => {
  const b = el('button', { type: 'button', className: 'quiet', textContent: label });
  b.addEventListener('click', async () => {
    b.disabled = true;
    try { await work(b); } catch (e) { say(said, e.message, true); }
    b.disabled = false;
  });
  return b;
};
function list() {
  $('apps').replaceChildren(...state.apps.map((a) => row(
    a, a.name, `${KIND[a.kind] ?? 'App'}, version ${a.version}, ${Math.ceil(a.sizeBytes / 1024)} KB${a.hidden ? ', hidden' : ''}`, a.hidden,
    act('Edit', 'app-said', () => edit(a)),
    act(a.hidden ? 'Show' : 'Hide', 'app-said', async () => { await post('/api/admin?do=hide', { id: a.id, hidden: !a.hidden }); await inside(); }),
  )));
  const newest = Math.max(...state.firmware.map((f) => f.build));
  $('images').replaceChildren(...state.firmware.map((f) => row(
    { seed: 'a6d4ff' }, f.version, `Build ${hex(f.build)}, ${(f.sizeBytes / 1048576).toFixed(1)} MB${f.build === newest ? ', the one phones offer' : ''}`, f.build !== newest,
    act('Delete', 'fw-said', async (b) => {
      if (b.textContent === 'Delete') { // asked once more, in place
        b.textContent = 'Really delete?';
        setTimeout(() => { b.textContent = 'Delete'; }, 4000);
        return;
      }
      await post('/api/admin?do=firmware-remove', { build: f.build });
      await inside();
    }),
  )));
}

$('usage-copy').addEventListener('click', async () => {
  const code = `${location.origin}/api/usage#${state.usage}`;
  await navigator.clipboard.writeText(code).then(() => say('usage-said', 'Copied.'), () => say('usage-said', code));
});

// ----- the start -----
function setup({ password, storage }) {
  const missing = [];
  if (!password) missing.push('Settings › Environment Variables: add ADMIN_PASSWORD, 12 letters or more.');
  if (!storage) missing.push('Storage › Create Database › Blob: a public store, connected to this project with a read-write token.');
  if (!missing.length) return;
  $('setup').hidden = false;
  $('setup').append(
    el('p', { textContent: 'The Vercel project still needs:' }),
    el('ul', {}, ...missing.map((textContent) => el('li', { textContent }))),
    el('p', { textContent: 'Then deploy it again.' }),
  );
}
ask('/api/session').then(async (s) => {
  setup(s);
  if (s.in) await inside();
  else if (s.password) door();
}).catch((e) => { $('setup').hidden = false; $('setup').textContent = e.message; });
