/* Uncharted launcher: the page. It draws and takes the mouse, keyboard and controller; everything real (settings, the
   game, its folders) is the launcher's, behind messages (the pattern of the Triforce launcher's ui/app.js):

   page -> launcher  {t:'ready'} {t:'win', a:'min'|'close'} {t:'log', s} {t:'cmd', c, ...}
                     c: set {key,value} (settings.json, launcher names) · opt {key,value} (bbport.ini options) ·
                        play {game?,prepare?,collection?} · stop · prepAgain · pickFolder {key} · open {what} · url {url} ·
                        reset · clearCache · shortcut · notes · refresh · controller {test}
   launcher -> page  {t:'schema'} once · {t:'state'} · {t:'run'} · {t:'log', text} · {t:'logset', text} · {t:'toast'} ·
                     {t:'ask'} · {t:'notes'} · {t:'go', page} · {t:'crashed'} · {t:'controller'}
   Without a launcher (a plain browser) nothing answers: the page shows its empty frame. */
'use strict';
const $ = (s, r = document) => r.querySelector(s), $$ = (s, r = document) => [...r.querySelectorAll(s)];
const esc = s => String(s ?? '').replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const el = (tag, cls, html) => { const e = document.createElement(tag); if (cls) e.className = cls; if (html != null) e.innerHTML = html; return e; };

/* ---------------- the window this page lives in ---------------- */
const HOST = window.chrome && window.chrome.webview ? 'win' : (window.external && typeof window.external.sendMessage === 'function' ? 'linux' : null);
const handlers = {};
function send(o) {
  const s = JSON.stringify(o);
  if (HOST === 'win') window.chrome.webview.postMessage(s);
  else if (HOST === 'linux') window.external.sendMessage(s);
}
const cmd = (c, args) => send(Object.assign({ t: 'cmd', c }, args || {}));
function fromHost(s) {
  let m; try { m = typeof s === 'string' ? JSON.parse(s) : s; } catch { return; }
  const h = handlers[m.t]; if (h) try { h(m); } catch (e) { send({ t: 'log', s: 'page: ' + e.message + ' ' + e.stack }); }
}
if (HOST === 'win') window.chrome.webview.addEventListener('message', e => fromHost(e.data));
else if (HOST === 'linux') window.external.receiveMessage(fromHost);
if (HOST) document.documentElement.classList.add('host-' + HOST);
window.addEventListener('error', e => send({ t: 'log', s: 'page error: ' + e.message + ' @' + e.lineno }));

/* ---------------- state ---------------- */
let SCHEMA = null, ST = null, capturing = null, lastPage = 'play';
const OPT = {};   // options by store key
const GAMES = [['u1', "Drake's Fortune", 'Uncharted 1 · 2007'], ['u2', 'Among Thieves', 'Uncharted 2 · 2009'], ['u3', "Drake's Deception", 'Uncharted 3 · 2011']];

handlers.schema = m => {
  SCHEMA = m;
  for (const o of m.options) OPT[o.key] = o;
  buildPages();
  render();   // (a state that came first is drawn now)
};
handlers.state = m => { ST = m; render(); };
handlers.toast = m => toast(m.text, m.kind);
handlers.go = m => show(m.page);
handlers.ask = m => ask(m);
handlers.notes = m => showNotes(m.notes, m.afterUpdate, m.card);
handlers.log = m => appendLog(m.text, m.max || 6000);
handlers.logset = m => { $('#log').textContent = m.text; };
handlers.crashed = () => show('log');
handlers.controller = m => { const n = $('#ctlName'), s = $('#ctlStatus'), t = $('#ctlTest');
  if (n) n.textContent = m.name; if (s) s.textContent = m.status; if (t) t.disabled = !m.canTest;
  const was = controllerName; controllerName = m.connected ? m.name + ' · connected' : '—'; renderFacts();
  // (a change shows as a short glow on the quick fact; no message)
  const f = $('#facts span:last-child'); if (was && was !== controllerName && f) f.classList.add('changed'); };
handlers.run = m => {
  if (!ST) return;
  ST.status = m.status ? { text: m.status, kind: 'gold' } : ST.status; ST.entered = m.entered;
  if (m.prep) ST.prepStatus = { text: m.prep, kind: 'gold', percent: m.percent };
  renderRun();
};
let controllerName = '';
handlers.fsr4 = m => { const t = $('#fsr4Text'), b = $('#fsr4Btn'); if (t) t.textContent = m.text; if (b) b.disabled = m.busy || m.text === 'Installed'; };
handlers.versions = m => {
  const vr = $('#verRow'); if (!vr) return;
  const c = $('.ctl', vr); c.innerHTML = '';
  const w = el('div', 'folder');
  const items = m.list.length ? m.list.map(v => [v.name, v.name + (v.installed ? ' (installed)' : '') + (v.test ? ' (test build)' : '')])
    : [[m.installed, m.installed + ' (installed)' + (m.loading ? ' · loading the list…' : '')]];
  if (!items.some(i => i[0] === m.installed)) items.unshift([m.installed, m.installed + ' (installed)']);
  const s = select(items, m.installed, v => { $('#verNote').textContent = v === m.installed ? '' : 'This version may prepare its shaders once more.'; $('#verNote').className = 'line gold'; });
  // (a version change that stopped halfway and is not undone: no other change, no Remove backups, only the undo again)
  const go = el('button', 'btn sm', 'Change version'); go.disabled = m.updating || m.stuck;
  go.onclick = () => cmd('versions.change', { name: s.value });
  w.append(s, go); c.append(w);
  const kr = $('#keptRow'), kc = $('.ctl', kr); kc.innerHTML = '';
  kr.hidden = !m.kept.length && !m.removable && !m.stuck;
  const kw = el('div', 'folder');
  if (m.stuck) { const u = el('button', 'btn sm', 'Undo the stopped change again'); u.disabled = m.updating; u.onclick = () => cmd('versions.repair'); kw.append(u); }
  for (const k of m.kept) { const b = el('button', 'btn sm', esc('Back to ' + k.version)); b.disabled = m.updating || m.stuck; b.onclick = () => cmd('versions.back', { path: k.path }); kw.append(b); }
  if (m.removable) { const r = el('button', 'btn sm ghost', esc('Remove backups' + (m.mb != null ? ` (${m.mb} MB)` : ''))); r.onclick = () => cmd('versions.remove'); kw.append(r); }
  kc.append(kw);
  if (m.note != null) { $('#verNote').textContent = m.note; $('#verNote').className = 'line ' + (m.kind === 'error' ? 'gold' : m.kind || ''); }
};
handlers.update = m => {
  $('#footRight').innerHTML = m.progress != null ? `Downloading version ${esc(m.version)}… ${m.progress}%`
    : `↻ ${esc(m.version)} is ready · <span class="lnk" id="updGo">Update</span> · <span class="lnk" id="updNotes">What's new</span>`;
  const g = $('#updGo'); if (g) g.onclick = () => cmd('update.install');
  const n = $('#updNotes'); if (n) n.onclick = () => cmd('update.notes');
};

/* ---------------- navigation ---------------- */
function show(p) {
  if (!$('#p-' + p)) return;
  $$('.rail a').forEach(a => a.classList.toggle('on', a.dataset.p === p));
  $$('.page').forEach(x => x.classList.toggle('on', x.id === 'p-' + p));
  if (p !== 'play') lastPage = p;
  if (p === 'controls') cmd('controller', { test: false });
  if (p === 'advanced') cmd('versions.load');
  if (p === 'play') fitHome();
  if (['saves', 'checkpoints', 'trophies', 'cheats'].includes(p)) { trLast = ''; refreshGamePage(); }
}
$$('.rail a').forEach(a => a.addEventListener('click', () => show(a.dataset.p)));
document.addEventListener('click', e => {
  const t = e.target.closest('[data-go],[data-act],[data-win],[data-close],a[href]');
  if (!t) return;
  if (t.matches('a[href]')) { e.preventDefault(); const u = t.getAttribute('href'); if (/^https?:/i.test(u)) cmd('url', { url: u }); return; }
  if (t.dataset.go) show(t.dataset.go);
  if (t.dataset.win) send({ t: 'win', a: t.dataset.win });
  if (t.dataset.close) $('#' + t.dataset.close).classList.remove('on');
  const a = t.dataset.act;
  // (the big button: Continue into the selected game's latest save when it has one, else Play; Main menu: Play.
  // With 'Big button: Play' on (play_main_menu) the two swap: the button is Play, the link under it Continue.)
  const cont = !!(ST && ST.cont), swap = playMainMenu();
  if (a === 'play') cmd(cont && !swap ? 'continue' : 'play', cont && !swap ? { game: ST.start } : {});
  else if (a === 'mainmenu') cmd(cont && swap ? 'continue' : 'play', cont && swap ? { game: ST.start } : {});
  else if (a === 'stop') cmd('stop');
  else if (a === 'collection') cmd('play', { collection: true });
  else if (a === 'notes') cmd('notes');
  else if (a === 'copylog') navigator.clipboard.writeText($('#log').textContent).then(() => toast('The log is copied.'), () => toast('Could not copy the log.', 'error'));
  else if (a === 'openlog') cmd('open', { what: 'log' });
});

/* The sidebar's labels: the layout changes once, then the page slides (transform) and the rail is revealed (clip-path)
   over 200 ms; closing animates first and changes the layout at the end. The choice is the launcher's (rail_wide). */
(() => {
  const win = $('.win'), rail = $('#rail'), stage = $('#stage'), rt = $('#rtog');
  const D = 200, E = 'cubic-bezier(.2,.7,.2,1)', dx = 112; let busy = false;
  const label = w => { rt.innerHTML = w ? '&laquo; Hide labels' : '&raquo;'; rt.title = w ? 'Hide labels' : 'Show labels'; };
  label(win.classList.contains('rwide'));
  rt.addEventListener('click', () => {
    if (busy) return; busy = true;
    const open = !win.classList.contains('rwide');
    if (open) {
      win.classList.add('rwide'); label(true);
      stage.animate([{ transform: `translateX(-${dx}px)` }, { transform: 'none' }], { duration: D, easing: E });
      rail.animate([{ clipPath: `inset(0 ${dx}px 0 0)` }, { clipPath: 'inset(0 0 0 0)' }], { duration: D, easing: E }).onfinish = () => busy = false;
    } else {
      stage.animate([{ transform: 'none' }, { transform: `translateX(-${dx}px)` }], { duration: D, easing: E });
      rail.animate([{ clipPath: 'inset(0 0 0 0)' }, { clipPath: `inset(0 ${dx}px 0 0)` }], { duration: D, easing: E })
        .onfinish = () => { win.classList.remove('rwide'); label(false); busy = false; };
    }
    cmd('set', { key: 'rail_wide', value: open });
  });
})();

/* ---------------- small widgets ---------------- */
let toastTimer = 0;
function toast(text, kind) {
  const t = $('#toast'); t.textContent = text; t.className = 'toast on ' + (kind || '');
  clearTimeout(toastTimer); toastTimer = setTimeout(() => t.classList.remove('on'), kind === 'error' ? 6000 : 3500);
}
function ask(m) {
  $('#askTitle').textContent = m.title; $('#askText').textContent = m.text;
  const acts = $('#askActs'); acts.innerHTML = '';
  for (const b of m.buttons) {
    const btn = el('button', 'btn' + (b.main ? '' : ' ghost'), esc(b.label));
    btn.onclick = () => { $('#ask').classList.remove('on'); cmd(m.reply, { id: b.id, ctx: m.ctx }); };
    acts.append(btn);
  }
  $('#ask').classList.add('on');
}
function toggle(on, onChange) {
  const t = el('span', 'tog' + (on ? ' on' : '')); t.tabIndex = 0;
  t.addEventListener('click', () => { t.classList.toggle('on'); onChange(t.classList.contains('on')); });
  t.addEventListener('keydown', e => { if (e.key === ' ' || e.key === 'Enter') { e.preventDefault(); if (!e.repeat) t.click(); } });
  return t;
}
function select(values, current, onChange) {
  const s = el('select'); let found = false;
  for (const [v, n] of values) { const o = new Option(n, v); if (v === current) { o.selected = true; found = true; } s.add(o); }
  if (!found && current != null && current !== '') { const o = new Option(current, current); o.selected = true; s.add(o); }
  s.addEventListener('change', () => onChange(s.value));
  return s;
}
// The value beside the slider is a box the number can be typed into (as the Python launcher's sliders): Enter or
// leaving the box takes it, clamped to the range and rounded to the slider's step; Escape puts the shown value back.
function sliderValue(text, lo, hi, step) {
  const x = parseFloat(String(text).replace(',', '.'));
  if (!isFinite(x)) return null;
  const c = Math.min(hi, Math.max(lo, x));
  return +(Math.round(c / step) * step).toFixed(6);
}
function slider(lo, hi, step, value, fmt, onChange, log) {
  const w = el('div', 'rng'), r = el('input'), v = el('input', 'rngv');
  r.type = 'range'; v.type = 'text'; v.inputMode = 'decimal'; v.spellcheck = false;
  const toPos = x => log ? Math.log(x / lo) / Math.log(hi / lo) * 1000 : x, fromPos = p => log ? lo * Math.pow(hi / lo, p / 1000) : p;
  if (log) { r.min = 0; r.max = 1000; r.step = 1; } else { r.min = lo; r.max = hi; r.step = step; }
  const num = parseFloat(value); r.value = toPos(isFinite(num) ? num : lo);
  const cur = () => { const x = fromPos(+r.value); return log ? Math.round(x / step) * step : x; };
  const show = () => { v.value = fmt(cur()); };
  show();
  r.addEventListener('input', show);
  r.addEventListener('change', () => onChange(cur()));
  const take = () => {
    const x = sliderValue(v.value, lo, hi, step);
    if (x == null) { show(); return; }
    const changed = Math.abs(x - cur()) > 1e-9;
    r.value = toPos(x); v.value = fmt(x);
    if (changed) onChange(x);
  };
  v.addEventListener('keydown', e => { if (e.key === 'Enter') { e.preventDefault(); take(); v.blur(); } else if (e.key === 'Escape') { e.stopPropagation(); show(); v.blur(); } });
  v.addEventListener('change', take);
  v.addEventListener('focus', () => v.select());
  w.append(r, v); return w;
}
function row(label, ctl, desc, cls) {
  const r = el('div', 'opt' + (cls ? ' ' + cls : ''));
  r.append(el('div', 'l', esc(label)));
  const c = el('div', 'ctl'); if (ctl) c.append(ctl); r.append(c);
  r.append(el('div', 'd', desc ? esc(desc) : ''));
  return r;
}
function section(parent, title) {
  const s = el('div', 'sec'); s.append(el('h3', '', esc(title))); parent.append(s); return s;
}

/* ---------------- options from the table (scripts/port_options.py via options.json) ---------------- */
const GAME_NAMES = { u1: 'Uncharted 1', u2: 'Uncharted 2', u3: 'Uncharted 3' };
function optLabel(o) {
  let l = o.label;
  if (o.games.length && o.games.length < 3 && o.page !== 'cheats') l += ' (' + o.games.map(g => GAME_NAMES[g]).join(', ') + ' only)';
  return l;
}
function condOk(o, store) {
  if (!o.when) return true;
  return o.when.split(',').filter(Boolean).every(p => {
    const [k, v] = p.split('='); const not = k.endsWith('!'); const key = not ? k.slice(0, -1) : k;
    return (store[key] === v) !== not;
  });
}
const optRows = [];   // [{o, row, ctl}] rebuilt when the state changes
const HZ_HINT = ['frame_rate', 'frame_gen'];   // options whose hint ends with the display's refresh rate
function optRow(parent, o, extraDesc) {
  const r = row(optLabel(o), null, o.desc + (extraDesc ? ' ' + extraDesc : ''));
  r.dataset.opt = o.key;
  parent.append(r);
  optRows.push({ o, r });
  return r;
}
// The Language option's list for the selected game's copy (langs: [[PS4 id, own voices], ...] from the game's own
// language table; none: the full list). Only the languages the copy has, each with what the game has in it: its own
// voices, or the text with the English voices. A stored language the copy does not have stays stored and selected,
// shown as what the game then uses (English, as the port answers the game's first-start list).
function languageValues(values, langs, current) {
  if (!langs || !langs.length) return values;
  const voices = new Map(langs);
  const list = values.filter(([x]) => voices.has(x))
    .map(([x, n]) => [x, n + (voices.get(x) ? ' (text and voices)' : ' (text, English voices)')]);
  if (current != null && current !== '' && !voices.has(current)) {
    const name = (values.find(([x]) => x === current) || [current, current])[1];
    list.unshift([current, 'English (your Language, ' + name + ', is not in this copy)']);
  }
  return list;
}
function fillOptRow(o, r) {
  const store = ST.store, v = store[o.key];
  const c = $('.ctl', r); c.innerHTML = '';
  const set = val => cmd('opt', { key: o.key, value: val });
  let values = o.values;
  if (o.key === 'upscaler') values = values.filter(([x]) => ST.aa.includes(x));
  if (o.key === 'language') values = languageValues(values, ST.langs, v);
  // (the sizes this desktop can show, in the launcher's order: smallest to largest)
  if (o.key === 'fullscreen_resolution' && ST.fsres) values = ST.fsres.map(x => values.find(v => v[0] === x)).filter(Boolean);
  if (o.kind === 'toggle') c.append(toggle(v === '1', on => set(on ? '1' : '0')));
  else if (o.kind === 'choice') c.append(select(values, v, set));
  else if (o.kind === 'slider') {
    const [lo, hi, step, fmt] = o.slider;
    c.append(slider(lo, hi, step, v, x => fmt.replace(/%\.(\d)f/, (_, d) => x.toFixed(+d)).replace('%%', '%'), x => set(String(+x.toFixed(4)))));
  } else {
    const i = el('input', 'inp'); i.value = v ?? ''; i.addEventListener('change', () => set(i.value)); c.append(i);
  }
  r.hidden = !condOk(o, store);
  const fixed = ST.fixedEnv.includes(o.key);
  let off = fixed, note = fixed ? 'Set from outside (' + o.env.join(', ') + '): change it there.' : '';
  if (o.key === 'window_size' && store.fullscreen === '1') { off = true; note = 'Fullscreen uses your screen' + (ST.chain.fullscreenScreen ? ': ' + ST.chain.fullscreenScreen : '') + '.'; }
  r.classList.toggle('off', off);
  let n = $('.note', r); if (n) n.remove();
  if (note) { n = el('div', 'note', esc(note)); r.append(n); }
  // the display's refresh rate after the frame rate and frame generation hints (as the Python launcher)
  const d = $('.d', r), old = d && $('.hz', d); if (old) old.remove();
  if (d && HZ_HINT.includes(o.key) && ST.display && ST.display.hz > 1) d.append(el('span', 'hz', ' ' + esc(`Your display runs at ${ST.display.hz} Hz.`)));
  if (o.key === 'render_resolution') {
    // the picture's sizes as the game will make them: render -> output (-> screen ... (scaled))
    const pc = el('div', 'note chainnote');
    const a = el('span', '', esc('Picture: ' + ST.chain.base)); pc.append(a);
    if (ST.chain.scaledScreen) { pc.append(document.createTextNode(' → ')); pc.append(el('span', '', esc(ST.chain.scaledScreen))); }
    r.append(pc);
  }
}
function fillOptRows() { for (const { o, r } of optRows) fillOptRow(o, r); }
function optSections(parent, pages, skip) {
  const bySec = new Map();
  for (const o of SCHEMA.options) if (pages.includes(o.page) && !(skip && skip(o))) {
    const k = o.page + '|' + o.section; if (!bySec.has(k)) bySec.set(k, []); bySec.get(k).push(o);
  }
  const out = {};
  for (const [k, list] of bySec) { const s = section(parent, k.split('|')[1]); out[k] = s; for (const o of list) optRow(s, o); }
  return out;
}

/* ---------------- launcher-only rows (settings.json) ---------------- */
const lsRows = [];   // [{fill}] rebuilt with the state
const setLs = (key, value) => cmd('set', { key, value });
function lsToggle(parent, key, label, desc, cls) {
  const r = row(label, null, desc, cls); parent.append(r);
  lsRows.push(() => { const c = $('.ctl', r); c.innerHTML = ''; c.append(toggle(!!ST.settings[key], on => setLs(key, on))); });
  return r;
}
function lsFolder(parent, key, label, desc) {
  const r = row(label, null, desc, "folderrow"); parent.append(r);
  lsRows.push(() => {
    const c = $('.ctl', r); c.innerHTML = '';
    const w = el('div', 'folder'), i = el('input', 'inp'); i.value = ST.settings[key] || ''; i.placeholder = 'Not set';
    i.addEventListener('change', () => setLs(key, i.value.trim()));
    const b = el('button', 'btn sm', 'Browse…'); b.onclick = () => cmd('pickFolder', { key });
    const o = el('button', 'btn sm ghost', 'Open'); o.onclick = () => cmd('open', { what: key });
    w.append(i, b, o); c.append(w);
  });
}
function lsText(parent, key, label, desc, mono) {
  const r = row(label, null, desc); parent.append(r);
  lsRows.push(() => { const c = $('.ctl', r); c.innerHTML = ''; const i = el('input', 'inp' + (mono ? ' mono' : '')); i.value = ST.settings[key] || '';
    i.addEventListener('change', () => setLs(key, i.value)); c.append(i); });
}
function lsSlider(parent, key, label, desc, lo, hi, step, fmt, log) {
  const r = row(label, null, desc); parent.append(r);
  lsRows.push(() => { const c = $('.ctl', r); c.innerHTML = '';
    c.append(slider(lo, hi, step, ST.settings[key], fmt, x => setLs(key, fmt(x).replace('%', '')), log)); });
}

/* ---------------- the pages ---------------- */
function buildPages() {
  optRows.length = 0; lsRows.length = 0;
  // Game
  const g = $('#gameBody'); g.innerHTML = '';
  const copy = section(g, 'Your copy');
  lsFolder(copy, 'game_dir', 'Game folder', 'The folder with eboot.bin, big2-ps4_Shipping.elf and big3-ps4_Shipping.elf. Leave it empty if every game has a folder of its own, below.');
  lsFolder(copy, 'user_dir', 'Saves folder', 'Where saves and the shader cache are kept. Empty: the user folder next to the launcher.');
  lsToggle(copy, 'portable', 'Portable', "The launcher's own settings are kept in launcher_settings.json next to the launcher instead of your Windows user profile, so the folder can be moved or copied to another PC with them.");
  const own = section(g, 'Separate game folders');
  own.append(el('div', 'line muted', 'Only when the games are not in one collection folder (each dumped on its own). A game with a folder here is taken from it; the others from the collection folder above.'));
  for (const [k, , sub] of GAMES) lsFolder(own, 'game_dir_' + k, sub.split(' · ')[0], 'Empty: the collection folder.');
  optSections(g, ['game']);
  // Display: the table's display, graphics, anti-aliasing and HDR pages, one after the other
  const d = $('#displayBody'); d.innerHTML = '';
  const secs = optSections(d, ['display', 'graphics', 'antialiasing', 'hdr']);
  const aa = secs['antialiasing|Anti-aliasing'];
  if (aa) {
    const r = row('AMD FSR 4 files', null, 'FSR 4 is not included with the port. The download (about 33 MB) comes from a third party that AMD has not licensed for this use: download it only if you are fine with that.');
    aa.append(r); lsRows.push(() => {
      const c = $('.ctl', r); c.innerHTML = '';
      const w = el('div', 'folder');
      const b = el('button', 'btn sm', 'Download FSR 4 files'); b.id = 'fsr4Btn'; b.disabled = ST.fsr4 === 'Installed';
      b.onclick = () => cmd('fsr4');
      const t = el('span', 'line', esc(ST.fsr4)); t.id = 'fsr4Text'; t.style.padding = '0 0 0 8px';
      w.append(b, t); c.append(w);
    });
  }
  const vn = el('div', 'opt'); vn.id = 'vramNote'; vn.append(el('div', 'warn')); (secs['graphics|Resolution'] || d).append(vn);
  // Controls
  const c = $('#controlsBody'); c.innerHTML = '';
  const mouse = section(c, 'Mouse');
  lsToggle(mouse, 'mouse_look', 'Look around with the mouse', 'The cursor stays in the game window; hold Left Alt (or switch windows) to free it.');
  const f2 = x => x.toFixed(2);
  lsSlider(mouse, 'mouse_sensitivity', 'Mouse sensitivity', 'How far the camera turns for a mouse movement.', 0.1, 10, 0.05, f2, true);
  lsSlider(mouse, 'mouse_aim_sensitivity', 'Aiming sensitivity', 'Times the mouse sensitivity while aiming: 0.50 half as fast for finer aim.', 0.25, 4, 0.05, f2, true);
  lsSlider(mouse, 'mouse_vertical', 'Vertical sensitivity', 'Times the sensitivity for moving the mouse up and down: 1.00 is the same as sideways.', 0.25, 4, 0.05, f2, true);
  lsSlider(mouse, 'mouse_camera_vertical', 'Camera up and down', "Times the up and down speed of the normal camera only (not while aiming); 2 to 4 brings it close to sideways.", 0.25, 8, 0.05, f2, true);
  lsToggle(mouse, 'mouse_invert_y', 'Invert the mouse vertically');
  const kb = section(c, 'Keyboard and mouse buttons');
  kb.append(el('div', 'line muted', 'Click a box, then press a key or a mouse button (the wheel counts too). ✕ removes a binding. Each action can have two.'));
  const keys = el('div', 'keys'); keys.id = 'keys'; kb.append(keys);
  const kbtn = el('div', 'btnrow'); const dk = el('button', 'btn sm', 'Default keys'); dk.onclick = () => setLs('key_bindings', {}); kbtn.append(dk); kb.append(kbtn);
  lsSlider(kb, 'walk_speed', 'Walk speed', 'How far the walk key pushes the stick. Below about 55% the games do not move the character.', 50, 100, 5, x => Math.round(x) + '%');
  const pad = section(c, 'Controller');
  pad.append(el('div', 'line muted', 'Which controller button gives each PS4 button (Xbox / PlayStation names).'));
  for (const [action, title] of SCHEMA.l_button_actions) {
    const r = row(title, null, ''); pad.append(r);
    lsRows.push(() => { const cc = $('.ctl', r); cc.innerHTML = ''; const cur = (ST.settings.pad_bindings || {})[action] || defaultPad(action);
      cc.append(select(SCHEMA.l_pad_buttons, cur, v => { const b = Object.assign({}, ST.settings.pad_bindings || {}); if (v === defaultPad(action)) delete b[action]; else b[action] = v; setLs('pad_bindings', b); })); });
  }
  lsToggle(pad, 'pad_invert_y', 'Invert the right stick vertically');
  const pbtn = el('div', 'btnrow'); const dp = el('button', 'btn sm', 'Default controller buttons'); dp.onclick = () => setLs('pad_bindings', {}); pbtn.append(dp); pad.append(pbtn);
  optSections(c, ['controls']);
  const vib = section(c, 'Vibration');
  vib.append(row('Controller', el('span', '', '<span id="ctlName">Detecting…</span>')), row('Status', el('span', '', '<span id="ctlStatus"></span>')));
  lsToggle(vib, 'pad_vibration', 'Controller vibration', 'The setting applies the next time the game starts.');
  lsSlider(vib, 'pad_vibration_strength', 'Vibration intensity', '', 0, 100, 5, x => Math.round(x) + '%');
  const vb = el('div', 'btnrow'); const det = el('button', 'btn sm', 'Detect controller'); det.onclick = () => cmd('controller', { test: false });
  const tst = el('button', 'btn sm', 'Test vibration'); tst.id = 'ctlTest'; tst.disabled = true; tst.onclick = () => cmd('controller', { test: true });
  vb.append(det, tst); vib.append(vb);
  // Cheats: one game at a time (the shared game switcher)
  buildSwitchers();
  const ch = $('#cheatsBody'); ch.innerHTML = '';
  for (const [k, title, sub] of GAMES) {
    const wrap = el('div'); wrap.dataset.g = k; ch.append(wrap);
    const s = section(wrap, title + ' · ' + sub);
    for (const o of SCHEMA.options.filter(o => o.page === 'cheats' && o.key.startsWith(k + '_'))) optRow(s, o).classList.toggle('sub', o.key.endsWith('_devmode_text'));
  }
  // Advanced
  const a = $('#advBody'); a.innerHTML = '';
  const lang = section(a, 'Launcher');
  lsToggle(lang, 'close_on_play', 'Close the launcher when the game starts');
  lsToggle(lang, 'play_main_menu', 'Big button: Play (intro and main menu)', 'With a save, the big button on the home page starts the game the normal way, with the intro and the main menu; Continue, straight into your latest save, is the link under it. Off: the big button continues and Main menu is the link.');
  lsToggle(lang, 'launcher_music', 'Music', "The collection's menu theme while the launcher is open, read from your own game files (nothing of the game comes with the launcher). It stops while the game runs.");
  lsSlider(lang, 'launcher_music_volume', 'Music volume', '', 0, 100, 5, x => Math.round(x) + '%');
  lsText(lang, 'extra_env', 'Environment', 'Extra variables for the game, NAME=value separated by spaces.', true);
  const sizeRow = row('Text size', null, 'The size of the launcher\'s text (after a restart of the launcher).'); lang.append(sizeRow);
  lsRows.push(() => { const cc = $('.ctl', sizeRow); cc.innerHTML = ''; cc.append(select([['', 'Normal'], ['large', 'Large'], ['larger', 'Larger']], ST.settings.launcher_text_size || '', v => setLs('launcher_text_size', v))); });
  const adv = optSections(a, ['advanced']);
  const prep = adv['advanced|Shader preparation'] || section(a, 'Shader preparation');
  lsToggle(prep, 'prep_unknown_versions', 'Also prepare versions the port has no shader index for', "Other regions' releases of a known game version. The first start then reads all the game files (about 60 GB) once to find the shaders.");
  const pl = el('div', 'line'); pl.id = 'prepLine'; prep.append(pl);
  const pb = el('div', 'btnrow');
  const pn = el('button', 'btn sm', 'Prepare shaders now'); pn.onclick = () => cmd('play', { prepare: true });
  const pa = el('button', 'btn sm', 'Prepare again'); pa.onclick = () => cmd('prepAgain');
  const p3 = el('button', 'btn sm', 'Prepare all three games'); p3.title = 'One after the other; prepared games are skipped. Stop cancels.'; p3.onclick = () => cmd('prepareAll');
  pb.append(p3, pn, pa); prep.append(pb);
  const cache = section(a, 'Shader cache');
  cache.append(el('div', 'line muted', 'Compiled shaders are kept so the game does not stutter again. Clear the cache only when the picture is broken after an update.'));
  const cb = el('div', 'btnrow'); const cl = el('button', 'btn sm', 'Clear shader cache'); cl.onclick = () => cmd('clearCache');
  const os = el('button', 'btn sm', 'Open the saves folder'); os.onclick = () => cmd('open', { what: 'user_dir' }); cb.append(cl, os); cache.append(cb);
  const upd = section(a, 'Updates and versions');
  lsToggle(upd, 'check_updates', 'Look for a new version when the launcher starts');
  lsToggle(upd, 'show_test_builds', 'Show test builds (pre-releases)');
  const vr = row('Version', null, 'Another release of the port: go back to an earlier one if this one has a problem, and forward again. Saves, settings and the shader cache stay as they are.');
  vr.id = 'verRow'; upd.append(vr);
  const kr = row('Kept versions', null, 'Switches back at once, no download.'); kr.id = 'keptRow'; kr.hidden = true; upd.append(kr);
  const vnote = el('div', 'line'); vnote.id = 'verNote'; upd.append(vnote);
  const ub = el('div', 'btnrow');
  const cu = el('button', 'btn sm', 'Check for updates'); cu.onclick = () => cmd('update.check', { manual: true });
  const rp = el('button', 'btn sm', 'Releases page'); rp.onclick = () => cmd('url', { url: 'https://github.com/Mevlock/uncharted_pc-dev/releases/latest' });
  const wn = el('button', 'btn sm', "What's new"); wn.onclick = () => cmd('notes'); ub.append(cu, rp, wn); upd.append(ub);
  const misc = section(a, 'Shortcuts');
  const mb = el('div', 'btnrow'); const sc = el('button', 'btn sm', 'Desktop shortcut'); sc.onclick = () => cmd('shortcut');
  const st = el('button', 'btn sm', 'Add to Steam'); st.onclick = () => cmd('steam'); mb.append(st, sc); misc.append(mb);
  const reset = section(a, 'Reset');
  reset.append(el('div', 'line muted', 'Puts every display, controls, cheats, game and advanced option back to its default. The game folders, the saves folder, the languages, the player name and the cover art stay as they are. Your saves are not touched.'));
  const rb = el('div', 'btnrow'); const r1 = el('button', 'btn sm', 'Reset all settings');
  r1.onclick = () => ask({ title: 'Reset all settings', text: 'Reset every setting to its default?', reply: 'reset', buttons: [{ id: 'yes', label: 'Reset', main: true }, { id: 'no', label: 'Cancel' }] });
  rb.append(r1); reset.append(rb);
  // Help
  const h = $('#helpBody'); h.innerHTML = '';
  buildHelp();
  if (ST) render();
}
function defaultPad(action) { const r = SCHEMA.l_button_actions.find(x => x[0] === action); return r ? r[3] : 'none'; }

/* ---------------- key bindings (key_bindings, as uncharted_launcher.py set_key) ---------------- */
const DEFAULT_KEYS = () => { const d = {}; for (const r of SCHEMA.l_button_actions) d[r[0]] = r[2]; for (const r of SCHEMA.l_stick_actions) d[r[0]] = r[2]; d[SCHEMA.l_menu_action[0]] = SCHEMA.l_menu_action[2]; return d; };
function keyList(action) { const v = (ST.keys || {})[action] || ''; const p = (v.split('|').concat(['', ''])).slice(0, 2); return p.map(x => x.trim()); }
function setKey(action, slot, name) {
  const bindings = Object.assign({}, ST.settings.key_bindings || {});
  const keys = keyList(action); keys[slot] = name;
  if (name) for (const other of Object.keys(DEFAULT_KEYS())) {
    if (other === action) continue;
    let o = keyList(other);
    if (o.includes(name)) { o = o.map(k => k === name ? '' : k); bindings[other] = o.some(Boolean) ? o.join('|').replace(/^\||\|$/g, '') : ''; }
  }
  const k2 = !keys[0] && keys[1] ? [keys[1], ''] : keys;
  bindings[action] = k2.filter(Boolean).join('|');
  capturing = null;
  setLs('key_bindings', bindings);
}
function renderKeys() {
  const box = $('#keys'); if (!box || !ST.keys) return;
  box.innerHTML = '';
  const rows = SCHEMA.l_button_actions.map(r => [r[0], r[1]]).concat(SCHEMA.l_stick_actions.map(r => [r[0], r[1]]), [[SCHEMA.l_menu_action[0], SCHEMA.l_menu_action[1]]]);
  for (const [action, title] of rows) {
    box.append(el('div', 'l', esc(title)));
    const list = keyList(action);
    for (const slot of [0, 1]) {
      const k = el('div', 'key' + (capturing && capturing[0] === action && capturing[1] === slot ? ' cap' : ''), esc(capturing && capturing[0] === action && capturing[1] === slot ? 'Press a key…' : list[slot] || ''));
      k.tabIndex = 0;
      k.addEventListener('click', e => { e.stopPropagation(); capturing = [action, slot]; armed = performance.now() + 200; renderKeys(); });
      const x = el('div', 'kx', '✕'); x.onclick = () => setKey(action, slot, '');
      box.append(k, x);
    }
  }
}
let armed = 0;
const CODES = { Space: 'Space', Enter: 'Return', Escape: 'Escape', Tab: 'Tab', Backspace: 'Backspace', ShiftLeft: 'Left Shift', ShiftRight: 'Right Shift',
  ControlLeft: 'Left Ctrl', ControlRight: 'Right Ctrl', AltRight: 'Right Alt', CapsLock: 'CapsLock', ArrowUp: 'Up', ArrowDown: 'Down', ArrowLeft: 'Left',
  ArrowRight: 'Right', Delete: 'Delete', Insert: 'Insert', Home: 'Home', End: 'End', PageUp: 'PageUp', PageDown: 'PageDown', Minus: '-', Equal: '=',
  ContextMenu: 'Application', BracketLeft: '[', BracketRight: ']', Semicolon: ';', Quote: "'", Comma: ',', Period: '.', Slash: '/', Backslash: '\\',
  Backquote: '`', NumpadEnter: 'Keypad Enter', NumpadAdd: 'Keypad +', NumpadSubtract: 'Keypad -', NumpadMultiply: 'Keypad *', NumpadDivide: 'Keypad /',
  NumpadDecimal: 'Keypad .' };
function keyName(e) {
  if (CODES[e.code]) return CODES[e.code];
  let m = /^Key([A-Z])$/.exec(e.code); if (m) return m[1];
  m = /^Digit(\d)$/.exec(e.code); if (m) return m[1];
  m = /^Numpad(\d)$/.exec(e.code); if (m) return 'Keypad ' + m[1];
  m = /^F(\d+)$/.exec(e.code); if (m) return e.code;
  return null;
}
document.addEventListener('keydown', e => {
  if (!capturing || performance.now() < armed) return;
  e.preventDefault(); e.stopPropagation();
  if (e.code === 'AltLeft') { toast('Left Alt frees the mouse cursor while held.', 'gold'); return; }
  const n = keyName(e); if (n) setKey(capturing[0], capturing[1], n);
}, true);
document.addEventListener('mousedown', e => {
  if (!capturing || performance.now() < armed) return;
  const n = { 0: 'Mouse Left', 1: 'Mouse Middle', 2: 'Mouse Right', 3: 'Mouse 4', 4: 'Mouse 5' }[e.button];
  if (n) { e.preventDefault(); e.stopPropagation(); setKey(capturing[0], capturing[1], n); }
}, true);
document.addEventListener('wheel', e => {
  if (!capturing || performance.now() < armed) return;
  e.preventDefault(); setKey(capturing[0], capturing[1], e.deltaY < 0 ? 'Wheel Up' : 'Wheel Down');
}, { capture: true, passive: false });
document.addEventListener('contextmenu', e => e.preventDefault());

/* ---------------- render the state ---------------- */
let coversDrawn = false;
function render() {
  if (!SCHEMA || !ST) return;
  fillOptRows();
  for (const f of lsRows) f();
  renderKeys();
  renderHome();
  renderCheats();
  $('#chain').hidden = true;   // (the picture's chain is under Render resolution, as in the Python launcher)
  const vn = $('#vramNote'); if (vn) { vn.hidden = !ST.vramNote; $('.warn', vn).textContent = ST.vramNote; }
  const pl = $('#prepLine'); if (pl) { pl.textContent = ST.prepStatus.text; pl.className = 'line ' + (ST.prepStatus.kind || ''); }
  $('#notesHide').classList.toggle('on', !!ST.settings.notes_hide_after_update);
  if (typeof musicUpdate === 'function') musicUpdate();
  if (typeof setLanguage === 'function') setLanguage(ST.uiLang);
}
// The home page's Continue: the big button says CONTINUE when the selected game has a save, with its chapter and
// time below and a Main menu link (the normal start); without a save it is PLAY as before. The line under the button
// keeps its place either way (only its opacity changes): no jump.
function saveWhen(date) {
  const d = new Date(), pad = n => String(n).padStart(2, '0'), day = x => `${x.getFullYear()}-${pad(x.getMonth() + 1)}-${pad(x.getDate())}`;
  const y = new Date(d); y.setDate(d.getDate() - 1);
  const [ymd, hm] = String(date || '').split(' ');
  return ymd === day(d) ? `today ${hm}` : ymd === day(y) ? `yesterday ${hm}` : date || '';
}
handlers.cont = m => { if (!ST) return; ST.cont = m.cont; renderContinue(); };
// The launcher's 'Big button: Play (intro and main menu)' (Advanced > Launcher): with a save the big button is PLAY,
// the game's normal start, and the link under it is Continue (the same line: chapter and time).
function playMainMenu() { return !!(ST && ST.settings && ST.settings.play_main_menu); }
function renderContinue() {
  const c = ST.cont && ST.cont.game === ST.start ? ST.cont : null;
  const swap = playMainMenu();
  $('#playWord').textContent = c && !swap ? 'CONTINUE' : 'PLAY';
  const box = $('#playCont'), sub = $('#playSub'), link = $('#playMenu');
  link.textContent = swap ? 'Continue ›' : 'Main menu ›';
  box.classList.toggle('on', !!c);
  link.tabIndex = c ? 0 : -1;
  sub.innerHTML = '';
  if (c) {
    const parts = [c.known ? `Chapter ${c.chapter} · ${c.chapterTitle}` : 'Checkpoint not known', saveWhen(c.date)];
    parts.forEach((t, i) => { if (i) sub.append(document.createTextNode(' · ')); sub.append(el('span', '', esc(t))); });
  }
  fitPlayRow();
  requestAnimationFrame(fitPlayRow);   // (again once the page's language has been applied to the new text)
}
// The button row stays one line at every text size: the label is fitted into the button's one width (tighter letter
// spacing, then a smaller size); when the row is still too wide (the larger text sizes) the ornaments go, then the
// gaps and the buttons' padding tighten, then the What's new card narrows, and only then does the card make way (the
// notes stay a click away: "what's new" at the bottom). The line below starts under the button; a subtitle without
// room is shortened (…), and dropped when hardly any of it would show.
function fitPlayRow() {
  const b = $('#playBtn'), row = $('.playrow'), pc = $('#playCont'), sub = $('#playSub'), low = $('.homelow');
  if (!b || !row.offsetParent) return;
  b.classList.remove('fit1', 'fit2', 'fit3');
  for (const f of ['fit1', 'fit2', 'fit3']) { if (b.scrollWidth <= b.clientWidth) break; b.classList.add(f); }
  const steps = [[row, 'tight'], [row, 'tighter'], [low, 'newsnarrow'], [low, 'nonews']];
  for (const [e, c] of steps) e.classList.remove(c);
  for (const [e, c] of steps) { if (row.scrollWidth <= row.clientWidth + 1) break; e.classList.add(c); }
  pc.style.marginLeft = Math.max(0, b.offsetLeft - row.offsetLeft) + 'px';
  pc.classList.remove('nosub');
  if (sub.scrollWidth > sub.clientWidth + 1 && sub.clientWidth < 140) pc.classList.add('nosub');
}
function renderHome() {
  renderContinue();
  const box = $('#covers');
  if (!coversDrawn) {
    // First frame: empty frames on the background; each picture fades in once it has loaded (~110 ms apart).
    box.innerHTML = '';
    for (const g of ST.games) {
      const c = el('div', 'bc'); c.dataset.g = g.key; c.tabIndex = 0;
      const cv = el('div', 'cv wait'); c.append(cv, el('div', 'bt', esc(g.title)), el('div', 'bs', esc(g.subtitle)), el('div', 'bp'));
      const ed = el('button', 'edit', '&#9998; Change picture'); ed.onclick = e => { e.stopPropagation(); openArtEditor(g.key); };
      const rs = el('button', 'edit reset', 'Ours'); rs.title = "Back to the port's own picture"; rs.onclick = e => { e.stopPropagation(); cmd('art', { key: g.key, reset: true }); };
      cv.append(ed, rs);
      c.addEventListener('click', () => cmd('set', { key: 'start', value: g.key }));
      c.addEventListener('dblclick', () => cmd('play', { game: g.key }));
      // (a held Enter repeats: only its first press plays)
      c.addEventListener('keydown', e => { if (e.key === 'Enter' && !e.repeat) cmd('play', { game: g.key }); });
      box.append(c);
    }
    coversDrawn = true;
  }
  ST.games.forEach((g, i) => {
    const c = $(`.bc[data-g="${g.key}"]`, box), cv = $('.cv', c);
    c.classList.toggle('on', g.key === ST.start);
    c.classList.toggle('missing', !g.available);
    $('.reset', c).hidden = !ST.settings['art_' + g.key];
    // (null: the covers from the game files are still being made: the frame stays empty until they come)
    // (the player's own picture shows with its zoom and focus point from the picture editor)
    const custom = !!ST.settings['art_' + g.key], crop = custom ? (ST.settings.art_crops || {})[g.key] : null;
    const artKey = g.art + '|' + JSON.stringify(crop || {});
    if (g.art && cv.dataset.art !== artKey) {
      cv.dataset.art = artKey;
      const img = new Image();
      // first time from the game files: a slow fade, one cover after the other; known pictures: a quick one
      const slow = ST.artFresh && g.art.includes('/gameart/');
      img.onload = () => {
        cv.classList.toggle('slow', slow);
        if (!cv.classList.contains('wait')) { cv.classList.add('wait'); void cv.offsetWidth; }
        cv.style.backgroundImage = `url("${g.art}")`;
        if (custom) cropStyle(cv, img.naturalWidth, img.naturalHeight, crop); else cv.style.backgroundSize = cv.style.backgroundPosition = '';
        setTimeout(() => cv.classList.remove('wait'), slow ? i * 110 : 0);
      };
      img.onerror = () => { cv.style.backgroundImage = `url("img/${g.key}.jpg")`; cv.classList.remove('wait'); };
      img.src = g.art;
    }
    $('.bp', c).textContent = !g.available ? (g.set === false ? 'Folder not set' : 'Not in this folder') : g.id ? `${g.id} · ${g.version}` : '';
  });
  // status row: shaders of the three games, what the game will show, the copy
  const st = ST.store, sh = ST.games.map(g => `<b class="${g.prepared ? '' : 'no'}">${g.key.toUpperCase()} ${g.prepared ? '✓' : g.prepared === false ? '…' : '–'}</b>`).join(' ');
  const aa = (SCHEMA.options.find(o => o.key === 'upscaler').values.find(v => v[0] === st.upscaler) || [, st.upscaler])[1];
  const cur = ST.games.find(g => g.key === ST.start);
  $('#statusRow').innerHTML = `<span>Shaders: ${sh}</span><span>${esc(aa)} · ${esc(st.frame_rate)} FPS</span>` +
    (cur && cur.id ? `<span>${esc(cur.id)} ${esc(cur.version)}</span>` : '');
  // banners: what stops Play
  const b = $('#banner'); b.innerHTML = '';
  const noFolder = !ST.games.some(g => g.id);
  if (noFolder) b.append(banner('<b>No game folder yet.</b> Choose the folder with eboot.bin (your own dump of the collection).', 'Choose folder', () => cmd('pickFolder', { key: 'game_dir' })));
  else if (cur && !cur.available) b.append(banner(`<b>${esc(cur.title)} ${cur.set === false ? 'has no folder set yet.' : 'is not in this folder.'}</b>`, 'Game page', () => show('game')));
  else if (cur && cur.unsupported) b.append(banner(`<b>Shader preparation is off for this copy of the game</b> (version ${esc(cur.unsupported)}): the port does not know where its shaders are yet.`, 'Details', () => show('advanced')));
  $('#footVer').textContent = ST.version;
  renderRun();
  renderFacts();
  fitHome();
}
/* The covers' size: 250 px, smaller (down to 140) while the part below them does not fit the page's height: the play
   controls on the left or the What's new card on the right would be cut off. */
function fitHome() {
  const page = $('#p-play'); if (!page.classList.contains('on')) return;
  fitPlayRow();
  const low = $('.homelow'), left = $('.homeleft'), news = $('#news'), root = document.documentElement;
  let size = 250;
  root.style.setProperty('--cover', size + 'px');
  const covers = $('#covers');
  const tooTall = () => left.scrollHeight > low.clientHeight + 1 || (!news.hidden && news.scrollHeight > low.clientHeight + 1) || covers.scrollWidth > covers.clientWidth + 1;
  $('#facts').hidden = false;
  while (size > 140 && tooTall()) { size -= 10; root.style.setProperty('--cover', size + 'px'); }
  // still too tall (the largest text with the labels shown): the quick facts make way, they repeat the Display page
  if (tooTall()) $('#facts').hidden = true;
  fitPlayRow();
}
addEventListener('resize', fitHome);

function banner(html, label, fn) { const d = el('div', 'banner', '&#9888; <span>' + html + '</span>'); const btn = el('button', 'btn sm', esc(label)); btn.onclick = fn; d.append(btn); return d; }
function renderRun() {
  $('#playBtn').disabled = !!ST.running;
  $('#playMenu').classList.toggle('off', !!ST.running);
  $('#collBtn').disabled = !!ST.running; $('#collBtn').hidden = ST.collection === false;   // (no collection set: games sold on their own have no collection menu)
  $('#stopBtn').hidden = !ST.running;
  const rl = $('#runline'), s = ST.status || { text: '', kind: 'muted' };
  rl.textContent = ST.running || s.kind !== 'muted' ? s.text : ST.ready; rl.className = 'runline ' + (ST.running ? 'gold' : s.kind) + (!ST.running && s.kind === 'muted' ? ' ready' : ''); rl.title = rl.classList.contains('ready') ? rl.textContent : '';
  const bar = $('#prepbar'), pct = ST.prepStatus && ST.prepStatus.percent;
  bar.hidden = !(ST.running && ST.preparing);
  if (pct != null && pct >= 0) $('#prepfill').style.transform = `scaleX(${Math.min(100, pct) / 100})`;
  const pl = $('#prepLine'); if (pl && ST.prepStatus) { pl.textContent = ST.prepStatus.text; pl.className = 'line ' + (ST.prepStatus.kind || ''); }
}
function renderFacts() {
  if (!SCHEMA || !ST) return;   // (a controller message can come before the options table)
  const st = ST.store, d = ST.display;
  const [sw, sh] = (ST.chain.screen || '').split('x').map(Number);
  const wide = st.ultrawide !== 'off' && sw / sh > 1.8 ? 'Hor+' : '';
  const facts = [['Picture', ST.chain.text], ['HDR', st.hdr === '1' ? 'on · ' + st.hdr_peak_nits + ' nits' : 'off'],
    ['Frame pacing', (OPT.frame_pacing.values.find(v => v[0] === st.frame_pacing) || [, st.frame_pacing])[1]], ['Controller', controllerName || '—']];
  if (wide) facts[0][1] += ' ' + wide;
  $('#facts').innerHTML = facts.map(([k, v]) => `<span><b>${esc(k)}</b>${esc(v)}</span>`).join('');
}

/* ---------------- the cover picture editor (the Python launcher's edit_art) ----------------
   A picture of the player's own (never copied; the file stays where it is) with a zoom 1-3 and a focus point 0-1,
   saved in art_crops as uncharted_art.crop_image reads them. The crop is drawn with background-size/-position in
   percent, so it is the same at every cover size. */
function cropStyle(node, iw, ih, crop) {
  const w = node.clientWidth || 1, h = node.clientHeight || 1, c = crop || {};
  const zoom = Math.min(3, Math.max(1, +c.zoom || 1));
  const f01 = (v, d) => { const n = parseFloat(v); return isFinite(n) ? Math.min(1, Math.max(0, n)) : d; };
  const scale = Math.max(w / iw, h / ih) * zoom, kx = iw * scale / w, ky = ih * scale / h;
  const pos = (f, k) => k > 1.0001 ? Math.min(1, Math.max(0, (f * k - 0.5) / (k - 1))) * 100 : 50;
  node.style.backgroundSize = `${kx * 100}% ${ky * 100}%`;
  node.style.backgroundPosition = `${pos(f01(c.x, 0.5), kx)}% ${pos(f01(c.y, 0.5), ky)}%`;
}
const AE = { key: null, source: 'current', url: null, crop: null, iw: 0, ih: 0 };
function artEdDraw() {
  const pic = $('#artEdPic');
  $('#artEdOrig').hidden = !!AE.url;
  for (const i of document.querySelectorAll('#artEdCtl input')) i.disabled = !AE.url;
  if (!AE.url) {
    const g = ST.games.find(x => x.key === AE.key);
    pic.style.backgroundImage = g && g.art && !ST.settings['art_' + AE.key] ? `url("${g.art}")` : `url("img/${AE.key}.jpg")`;
    pic.style.backgroundSize = 'cover'; pic.style.backgroundPosition = 'center';
    return;
  }
  if (AE.iw) cropStyle(pic, AE.iw, AE.ih, AE.crop);
}
function artEdLoad() {
  AE.iw = AE.ih = 0;
  if (!AE.url) { artEdDraw(); return; }
  const img = new Image(), url = AE.url;
  img.onload = () => { if (url !== AE.url) return; AE.iw = img.naturalWidth; AE.ih = img.naturalHeight; $('#artEdPic').style.backgroundImage = `url("${url}")`; artEdDraw(); };
  img.onerror = () => { if (url !== AE.url) return; AE.url = null; artEdDraw(); };
  img.src = url;
}
function artEdControls() {
  const ctl = $('#artEdCtl'); ctl.innerHTML = '';
  for (const [k, label, lo, hi] of [['zoom', 'Zoom', 1, 3], ['x', 'Horizontal position', 0, 1], ['y', 'Vertical position', 0, 1]]) {
    const r = el('div', 'aes'); r.dataset.k = k; r.append(el('div', 'l', esc(label)));
    const s = slider(lo, hi, 0.01, AE.crop[k], x => x.toFixed(2), x => { AE.crop[k] = +x.toFixed(4); artEdDraw(); });
    $('input[type=range]', s).addEventListener('input', e => { AE.crop[k] = +e.target.value; artEdDraw(); });
    r.append(s); ctl.append(r);
  }
}
function openArtEditor(key) {
  const g = ST.games.find(x => x.key === key); if (!g) return;
  AE.key = key; AE.source = 'current';
  AE.url = ST.settings['art_' + key] ? `/local/art_${key}?${Date.now()}` : null;
  AE.crop = Object.assign({ zoom: 1, x: 0.5, y: 0.5 }, (ST.settings.art_crops || {})[key] || {});
  $('#artEdTitle').textContent = g.title;
  artEdControls();
  const acts = $('#artEdActs'); acts.innerHTML = '';
  const choose = el('button', 'btn ghost', 'Choose image'); choose.onclick = () => cmd('art.pick', { key });
  const restore = el('button', 'btn ghost', 'Restore');
  restore.onclick = () => { AE.source = 'ours'; AE.url = null; AE.crop = { zoom: 1, x: 0.5, y: 0.5 }; artEdControls(); artEdLoad(); };
  const cancel = el('button', 'btn ghost', 'Cancel'); cancel.onclick = () => $('#artEd').classList.remove('on');
  const save = el('button', 'btn', 'Save changes');
  save.onclick = () => { $('#artEd').classList.remove('on'); cmd('art.save', { key, source: AE.source, crop: AE.crop }); };
  acts.append(choose, restore, el('span', 'sp'), cancel, save);
  $('#artEd').classList.add('on');
  artEdLoad();
  choose.focus();
}
handlers.artpicked = m => { if (m.key !== AE.key) return; AE.source = 'picked'; AE.url = m.url; artEdLoad(); };
(() => {
  const pic = $('#artEdPic');
  pic.addEventListener('click', () => AE.key && cmd('art.pick', { key: AE.key }));
  pic.addEventListener('keydown', e => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); pic.click(); } });
})();

/* ---------------- release notes ---------------- */
let notesCache = null;
function md(text) {
  const lines = text.replace(/\r/g, '').split('\n'); let out = '', inList = false;
  const inline = s => esc(s).replace(/`([^`]+)`/g, '<code>$1</code>').replace(/\*\*([^*]+)\*\*/g, '<strong>$1</strong>')
    .replace(/\[([^\]]+)\]\((https?:[^)\s]+)\)/g, '<a href="$2">$1</a>');
  for (const l of lines) {
    const li = /^\s*[-*] (.*)/.exec(l);
    if (li) { if (!inList) { out += '<ul>'; inList = true; } out += '<li>' + inline(li[1]) + '</li>'; continue; }
    if (inList && l.trim() === '') continue;
    if (inList) { out += '</ul>'; inList = false; }
    let h = /^(#{1,4}) (.*)/.exec(l);
    if (h) { const n = Math.min(3, h[1].length + 1); out += `<h${n}>${inline(h[2])}</h${n}>`; continue; }
    if (/^> /.test(l)) { out += '<blockquote>' + inline(l.slice(2)) + '</blockquote>'; continue; }
    if (l.trim()) out += '<p>' + inline(l) + '</p>';
  }
  return out + (inList ? '</ul>' : '');
}
function showNotes(notes, afterUpdate, cardOnly) {
  if (!notes || !notes.length) { if (!cardOnly) cmd('url', { url: 'https://github.com/Mevlock/uncharted_pc-dev/releases/latest' }); return; }
  notesCache = notes;
  fillNews(notes[0]);
  if (cardOnly) return;
  $('#notesTitle').textContent = notes.length === 1 ? "What's new in " + notes[0].version : "What's new";
  $('#notesBody').innerHTML = notes.map(n => (notes.length > 1 ? `<h2>${esc(n.version)}</h2>` : '') + md(n.text)).join('');
  $('#notes').classList.add('on');
}
function fillNews(n) {
  // The card: the notes' first heading after the title and its first three points.
  const lines = n.text.replace(/\r/g, '').split('\n');
  const head = (lines.find((l, i) => i > 0 && /^##+ /.test(l)) || '').replace(/^#+ /, '').replace(/\*\*/g, '');
  const pts = lines.filter(l => /^\s*[-*] /.test(l)).slice(0, 3).map(l => l.replace(/^\s*[-*] /, '').replace(/\*\*|\*|`/g, '').replace(/\[([^\]]+)\]\([^)]+\)/g, '$1'));
  $('#newsH').textContent = "WHAT'S NEW · " + n.version;
  $('#newsT').textContent = head || 'Version ' + n.version;
  $('#newsL').innerHTML = pts.map(p => '<li><span>' + esc(p) + '</span></li>').join('');
  $('#news').hidden = false;
  fitHome();
}
$('#notesHide').addEventListener('click', () => { const on = !$('#notesHide').classList.contains('on'); $('#notesHide').classList.toggle('on', on); cmd('set', { key: 'notes_hide_after_update', value: on }); });
document.addEventListener('keydown', e => { if (e.key === 'Escape' && !capturing) $$('.modal.on').forEach(m => m.classList.remove('on')); });

/* ---------------- the log ---------------- */
function appendLog(text, max) {
  const pre = $('#log'), atEnd = pre.scrollTop + pre.clientHeight >= pre.scrollHeight - 4;
  pre.append(document.createTextNode(text));
  if (pre.childNodes.length > 400) { pre.textContent = pre.textContent; }
  const lines = pre.textContent.split('\n'); if (lines.length > max) pre.textContent = lines.slice(lines.length - max).join('\n');
  if (atEnd) pre.scrollTop = pre.scrollHeight;
}

/* ---------------- dust motes over the compass rose (canvas; only transform-free drawing) ---------------- */
(() => {
  const c = $('#motes'); const page = $('#p-play');
  let W = 0, H = 0, x = null, P = [];
  function size() {
    const d = devicePixelRatio || 1; W = page.clientWidth || 1208; H = page.clientHeight || 800;
    c.width = W * d; c.height = H * d; x = c.getContext('2d'); x.setTransform(d, 0, 0, d, 0, 0);
  }
  size(); addEventListener('resize', size);
  P = Array.from({ length: 150 }, () => ({ x: Math.random() * W, y: Math.random() * H, r: .4 + Math.random() * 1.1, ph: Math.random() * 6.28, ph2: Math.random() * 6.28,
    sp: .002 + Math.random() * .004, amp: .05 + Math.random() * .07, dr: (Math.random() - .5) * .02, a: .05 + Math.random() * .2, t: Math.random() * 6.28, g: 0 }));
  // Drawn 30 times a second, not at the display's refresh rate (every frame at 144-240 Hz kept a CPU core a quarter busy
  // for slow drifting dust: a player's report, #43); the motion is per time, the same at any rate (one step = a 60 Hz
  // frame, as before). Only while the home page shows in the focused window, the window not minimised and motion not
  // reduced in Windows (then the dust stays still); a focus, a page change or showing the window starts it again.
  const reduced = matchMedia('(prefers-reduced-motion: reduce)');
  let timer = 0, last = 0;
  function step(n) {
    for (const p of P) for (let k = 0; k < n; k++) {
      p.ph += p.sp; p.ph2 += p.sp * .7; p.x += Math.cos(p.ph) * p.amp + p.dr; p.y += Math.sin(p.ph2) * p.amp; p.t += .008;
      if (p.x < -4) p.x = W + 4; if (p.x > W + 4) p.x = -4; if (p.y < -4) p.y = H + 4; if (p.y > H + 4) p.y = -4;
      if (p.g <= 0 && Math.random() < .0008) p.g = 1; if (p.g > 0) p.g -= .012;
    }
  }
  function draw() {
    x.clearRect(0, 0, W, H);
    for (const p of P) {
      const al = Math.min(.55, p.a * (.6 + .4 * Math.sin(p.t)) + Math.max(0, p.g) * .35);
      x.beginPath(); x.arc(p.x, p.y, p.r, 0, 6.283); x.fillStyle = `rgba(236,206,150,${al})`; x.fill();
    }
  }
  const active = () => page.classList.contains('on') && !document.hidden && document.hasFocus() && !reduced.matches;
  function tick() {
    timer = 0;
    if (!active()) { last = 0; return; }   // (woken by wake() below)
    const now = performance.now();
    step(last ? Math.min(30, Math.max(1, Math.round((now - last) / (1000 / 60)))) : 1);
    last = now;
    draw();
    timer = setTimeout(tick, 1000 / 30);
  }
  function wake() { if (!timer && active()) timer = setTimeout(tick, 0); }
  addEventListener('focus', wake); document.addEventListener('visibilitychange', wake);
  reduced.addEventListener('change', () => { wake(); draw(); });
  new MutationObserver(wake).observe(page, { attributes: true, attributeFilter: ['class'] });
  draw(); wake();
})();

/* ---------------- keyboard and controller navigation ---------------- */
function focusables() {
  return $$('.modal.on button, .modal.on .tog').length ? $$('.modal.on button, .modal.on .tog')
    : $$('.page.on button:not(:disabled), .page.on .tog, .page.on select, .page.on input, .page.on .bc, .page.on .key, .page.on .gsel b, .page.on .pmenu[tabindex="0"], .rail a, .rail .rtog').filter(e => e.offsetParent && !e.closest('[hidden]'));
}
function moveFocus(dir) {
  document.body.classList.add('kbnav');
  const f = focusables(); if (!f.length) return;
  let i = f.indexOf(document.activeElement); i = i < 0 ? 0 : (i + dir + f.length) % f.length;
  f[i].focus(); f[i].scrollIntoView({ block: 'nearest' });
}
document.addEventListener('keydown', e => {
  if (capturing) return;
  const t = e.target;
  if (t.tagName === 'INPUT' && t.type !== 'range' || t.tagName === 'SELECT') return;
  if (e.key === 'ArrowDown' || e.key === 'ArrowRight' && !t.matches('input')) { moveFocus(1); e.preventDefault(); }
  else if (e.key === 'ArrowUp' || e.key === 'ArrowLeft' && !t.matches('input')) { moveFocus(-1); e.preventDefault(); }
  else if (e.key === 'Enter' && !e.repeat && t && t.click && !t.matches('button')) { t.click(); }
});
// A held Enter or Space on a button presses it once (the key's repeats would press Play, Load, Continue again).
document.addEventListener('keydown', e => { if (e.repeat && !capturing && (e.key === 'Enter' || e.key === ' ') && e.target.closest('button')) e.preventDefault(); }, true);
document.addEventListener('mousedown', () => document.body.classList.remove('kbnav'));
(() => {
  // The controller: d-pad / left stick move, A presses, B goes back (closes a window, else the home page), LB/RB pages.
  let prev = {}, repeatAt = 0;
  const pages = ['play', 'game', 'display', 'controls', 'checkpoints', 'saves', 'cheats', 'trophies', 'help', 'advanced', 'log'];
  function poll(now) {
    const pads = navigator.getGamepads ? [...navigator.getGamepads()].filter(Boolean) : [];
    if (pads.length && document.hasFocus()) {
      const p = pads[0], b = i => p.buttons[i] && p.buttons[i].pressed;
      const down = b(13) || p.axes[1] > .6, up = b(12) || p.axes[1] < -.6;
      const st = { a: b(0), b: b(1), lb: b(4), rb: b(5), up, down };
      const edge = k => st[k] && !prev[k];
      if ((up || down) && (edge('up') || edge('down') || now > repeatAt)) { moveFocus(down ? 1 : -1); repeatAt = now + (edge('up') || edge('down') ? 380 : 120); }
      if (edge('a') && document.activeElement && document.activeElement.click) document.activeElement.click();
      if (edge('b')) { const m = $('.modal.on'); if (m) m.classList.remove('on'); else show('play'); }
      if (edge('lb') || edge('rb')) { const cur = pages.indexOf(($('.page.on') || {}).id?.slice(2)); show(pages[(cur + (edge('rb') ? 1 : -1) + pages.length) % pages.length]); }
      prev = st;
    }
  }
  // 30 times a second while a controller is connected and the window has the focus, not at every display frame (a
  // request for each frame kept the page and the GPU process redrawing at the monitor's refresh rate while idle)
  let timer = 0;
  const run = () => { poll(performance.now()); };
  function arm() {
    const pads = navigator.getGamepads ? [...navigator.getGamepads()].filter(Boolean) : [];
    if (pads.length && document.hasFocus()) { if (!timer) timer = setInterval(run, 1000 / 30); }
    else if (timer) { clearInterval(timer); timer = 0; prev = {}; }
  }
  addEventListener('gamepadconnected', arm); addEventListener('gamepaddisconnected', arm);
  addEventListener('focus', arm); addEventListener('blur', arm);
  setInterval(arm, 2000);   // (a pad already connected before the page: Chromium reports it only after a button press)
  arm();
})();
// The music bars rest while the window is in the background (a CSS animation repaints at the display's rate).
(() => {
  const set = () => document.body.classList.toggle('idle', !document.hasFocus() || document.hidden);
  addEventListener('focus', set); addEventListener('blur', set); document.addEventListener('visibilitychange', set); set();
})();

/* ---------------- start ---------------- */
// (a question's answer, the page's own Reset one included, comes back to the launcher as cmd(reply, {id, ctx}))
send({ t: 'ready' });
// The What's new card: this version's notes (the modal only opens by itself after an update, from the launcher).
setTimeout(() => cmd('notes', { card: true }), 50);
