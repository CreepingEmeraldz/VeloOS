// The front page: the screens on a wheel, the one in the middle described under it, all of them in a list.
const $ = (id) => document.getElementById(id);
const KIND = { app: 'App', game: 'Game', face: 'Watch face' };
const wheel = $('wheel');
const calm = matchMedia('(prefers-reduced-motion: reduce)');
let apps = [];
let shown = [];
let current = null;

function el(tag, props = {}, ...children) {
  const e = Object.assign(document.createElement(tag), props);
  e.append(...children);
  return e;
}

function icon(a) {
  if (a.icon) return el('img', { className: 'icon', src: a.icon, alt: '', loading: 'lazy' });
  const e = el('span', { className: 'icon', textContent: a.name[0] });
  e.setAttribute('aria-hidden', 'true');
  e.style.setProperty('--seed', '#' + a.seed);
  return e;
}

function describe(a) {
  if (current === a) return;
  current = a;
  document.documentElement.style.setProperty('--seed', '#' + a.seed);
  $('a-name').textContent = a.name;
  $('a-text').textContent = a.description;
  $('a-facts').textContent = [KIND[a.kind] ?? 'App', a.author && `by ${a.author}`, `version ${a.version}`, `${a.sizeKb} KB`].filter(Boolean).join(', ');
  $('a-more').replaceChildren(...(a.about ?? '').split(/\n+/).filter(Boolean).map((t) => el('p', { textContent: t })));
  const others = (a.shots ?? []).slice(1);
  $('a-shots').hidden = !others.length;
  $('a-shots').replaceChildren(...others.map((src, i) => el('img', { src, alt: `${a.name}, screen ${i + 2}`, loading: 'lazy' })));
  $('a-install').href = `idkstore://app/${encodeURIComponent(a.id)}`;
  $('a-file').href = a.url;
  $('a-file').download = `${a.id}.wasm`;
  $('a-install').hidden = $('a-file').hidden = false;
  $('a-help').hidden = true;
  for (const b of $('list').querySelectorAll('button')) b.setAttribute('aria-current', String(b.dataset.id === a.id));
}

/** Each screen's size and light by its distance from the middle; the nearest one is the one described. */
function turn() {
  const middle = wheel.getBoundingClientRect().left + wheel.clientWidth / 2;
  let best = null;
  for (const b of wheel.children) {
    const r = b.getBoundingClientRect();
    const away = Math.min(1, Math.abs(r.left + r.width / 2 - middle) / b.offsetWidth);
    b.style.setProperty('--k', (1 - 0.38 * away).toFixed(3));
    b.style.setProperty('--o', (1 - 0.55 * away).toFixed(3));
    if (!best || away < best.away) best = { away, b };
  }
  if (best) describe(shown.find((a) => a.id === best.b.dataset.id));
}
let asked = 0;
const soon = () => { cancelAnimationFrame(asked); asked = requestAnimationFrame(turn); };
wheel.addEventListener('scroll', soon, { passive: true });
addEventListener('resize', soon);

function bring(id, smooth = true) {
  const b = [...wheel.children].find((x) => x.dataset.id === id);
  if (!b) return;
  wheel.scrollTo({ left: b.offsetLeft - wheel.offsetLeft - (wheel.clientWidth - b.offsetWidth) / 2, behavior: smooth && !calm.matches ? 'smooth' : 'instant' });
}

function show(kind) {
  shown = apps.filter((a) => !kind || a.kind === kind);
  current = null;
  wheel.replaceChildren(...shown.map((a) => {
    const pic = a.shot ? el('img', { src: a.shot, alt: '', draggable: false }) : el('span', { className: 'blank', textContent: a.name[0] });
    const b = el('button', { type: 'button', onclick: () => bring(a.id) }, pic);
    b.setAttribute('aria-label', a.name);
    b.dataset.id = a.id;
    b.addEventListener('focus', () => { if (b.matches(':focus-visible')) bring(a.id); });
    return b;
  }));
  $('list').replaceChildren(...shown.map((a) => {
    const b = el('button', { type: 'button', onclick: () => { bring(a.id); scrollTo({ top: 0, behavior: calm.matches ? 'instant' : 'smooth' }); } },
      icon(a), el('span', {}, el('strong', { textContent: a.name }), el('small', { textContent: KIND[a.kind] ?? 'App' })));
    b.dataset.id = a.id;
    return el('li', {}, b);
  }));
  if (!shown.length) say('Nothing here yet', 'Pick another list above.');
  else { bring(shown[Math.min(1, shown.length - 1)].id, false); turn(); }
}

function say(title, text) {
  $('a-name').textContent = title;
  $('a-text').textContent = text;
  $('a-facts').textContent = '';
  $('a-more').replaceChildren();
  $('a-install').hidden = $('a-file').hidden = $('a-help').hidden = $('a-shots').hidden = true;
}

$('filters').addEventListener('click', (e) => {
  const b = e.target.closest('button');
  if (!b || !apps.length) return;
  for (const x of $('filters').children) x.setAttribute('aria-pressed', String(x === b));
  show(b.dataset.kind);
});
$('a-install').addEventListener('click', () => setTimeout(() => { $('a-help').hidden = document.hidden; }, 1200));

async function firmware() {
  const { latest: f } = await fetch('/api/firmware').then((r) => r.json());
  if (!f) return;
  $('f-version').textContent = f.version;
  $('f-notes').textContent = f.notes;
  $('f-facts').textContent = `Build 0x${f.build.toString(16).toUpperCase()}, ${(f.sizeBytes / 1048576).toFixed(1)} MB, ${new Date(f.at).toLocaleDateString('en-GB', { day: 'numeric', month: 'long', year: 'numeric' })}`;
  $('f-file').href = f.url;
  $('firmware').hidden = false;
}

fetch('/api/apps').then((r) => (r.ok ? r.json() : Promise.reject(r.status))).then((j) => {
  apps = j.apps;
  show('');
}).catch(() => say('The store did not answer', 'Check your internet, then load the page again.'));
firmware().catch(() => {});
