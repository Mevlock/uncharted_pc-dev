/* Uncharted launcher: the per-game pages (Saves, Checkpoints, Cheats, Trophies) and their shared game switcher.
   The switcher starts on the game the home page plays and stays where the player puts it (decision 12b: no setting
   silently follows the home page's game). */
'use strict';
let pageGame = null;   // null: the home page's game until the player picks one here
const curGame = () => pageGame || (ST && ST.start) || 'u1';

function buildSwitchers() {
  for (const box of $$('[data-gsel]')) {
    box.innerHTML = '';
    for (const [k] of GAMES) {
      const b = el('b', '', GAME_NAMES[k]); b.dataset.g = k; b.tabIndex = 0;
      b.onclick = () => { pageGame = k; refreshGamePage(); };
      box.append(b);
    }
  }
}
function refreshGamePage() {
  $$('[data-gsel] b').forEach(b => b.classList.toggle('on', b.dataset.g === curGame()));
  renderCheats();
  const p = ($('.page.on') || {}).id;
  if (p === 'p-saves') cmd('saves', { game: curGame() });
  if (p === 'p-checkpoints') cmd('checkpoints', { game: curGame() });
  if (p === 'p-trophies') cmd('trophies', { game: curGame() });
}
function renderCheats() {
  if (!ST) return;
  $$('[data-gsel] b').forEach(b => b.classList.toggle('on', b.dataset.g === curGame()));
  $$('#cheatsBody > div').forEach(d => d.hidden = d.dataset.g !== curGame());
}

/* ---- Saves ---- */
// The groups of the game's own menu: your games, plus (when there are any) the practice saves (made while practice
// mode was on: Load makes one your next game) and the Undo copy (the save a New save or a load replaced).
// Redrawn live when the save folders change: the scroll place and the focused button are kept.
handlers.saves = m => {
  if (m.game !== curGame()) return;
  const b = $('#savesBody'), pg = $('#p-saves'), top = pg ? pg.scrollTop : 0;
  const focused = document.activeElement && b.contains(document.activeElement) ? document.activeElement.dataset.key : null;
  b.innerHTML = '';
  const s = section(b, GAME_NAMES[m.game] + ' · your games');
  if (m.noFolder) { s.append(el('div', 'line muted', 'Choose the game folder on the Game page first.')); return; }
  // (the game's save files are not read while it runs: it writes them then)
  if (m.running) { s.append(el('div', 'line muted', 'The game is running: your games show here once it is closed.')); return; }
  if (!m.games.length) { s.append(el('div', 'line muted', 'No saved games yet: they appear here once the game has saved.')); }
  const card = (grid, g, kind, title, loadTip, canDelete) => {
    const c = el('div', 'slot' + (g.playing ? ' on' : ''));
    const pic = el('div', 'pic' + (g.picture ? '' : ' logo'));
    if (g.picture) pic.style.backgroundImage = `url("${g.picture}")`;
    const where = g.known ? `Chapter ${g.chapter} · ${g.chapterTitle}` : 'Checkpoint not known';
    c.append(pic, el('div', 't', esc(title) + (g.playing ? ' <span class="tag">playing</span>' : '')),
             el('div', 's', esc(where)), el('div', 's', esc(g.date)));
    const acts = el('div', 'acts');
    const load = el('button', 'btn sm', 'Load'); load.title = loadTip; load.dataset.key = `load:${kind}:${g.digit}`;
    load.onclick = () => cmd('saves.load', { game: m.game, digit: g.digit, kind }); load.disabled = ST.running;
    acts.append(load);
    if (canDelete) {
      const del = el('button', 'btn sm ghost', 'Delete'); del.dataset.key = `del:${kind}:${g.digit}`;
      del.onclick = () => cmd('saves.delete', { game: m.game, digit: g.digit, kind }); del.disabled = ST.running; acts.append(del);
    }
    c.append(acts); grid.append(c);
  };
  const grid = el('div', 'slots'); s.append(grid);
  for (const g of m.games) card(grid, g, 'game', `Game ${g.digit + 1}`, 'Starts the game; Continue starts at this game.', !g.playing);
  if (m.practice && m.practice.length) {
    const p = section(b, 'Practice');
    p.append(el('div', 'line muted', 'Saved while practice mode was on (checkpoint jumps). Load makes one of them your next game and starts it; the next practice session starts these afresh.'));
    const pgrid = el('div', 'slots'); p.append(pgrid);
    for (const g of m.practice)
      card(pgrid, g, 'practice', g.new ? 'New save in practice' : `Game ${g.digit + 1} · played on in practice`, 'Makes it one of your games (the next free number) and starts the game there.', true);
  }
  if (m.undo) {
    const u = section(b, 'Undo');
    u.append(el('div', 'line muted', 'The save that was replaced last (by a New save or a load). Load puts it back; the save it replaces becomes the next Undo.'));
    const ugrid = el('div', 'slots'); u.append(ugrid);
    card(ugrid, m.undo, 'undo', `Game ${m.undo.digit + 1} · before it was replaced`, 'Puts this save back and starts the game there.', false);
  }
  const r = el('div', 'btnrow');
  // (the collection and the games sold on their own keep their saves apart: their games of this title copied in)
  for (const i of m.import || []) {
    const what = i.collection ? 'the collection' : `${i.title}, sold on its own`;
    const imp = el('button', 'btn sm', i.count === 1 ? `Copy 1 save from ${what}` : `Copy ${i.count} saves from ${what}`);
    imp.title = 'Copies them in as new games (the next free numbers). The originals stay where they are.';
    imp.dataset.key = 'import:' + i.title; imp.disabled = ST.running;
    imp.onclick = () => cmd('saves.import', { game: m.game, from: i.title }); r.append(imp);
  }
  const o = el('button', 'btn sm ghost', 'Open the saves folder'); o.dataset.key = 'open'; o.onclick = () => cmd('saves.open', { game: m.game }); r.append(o); s.append(r);
  if (pg) pg.scrollTop = top;
  if (focused) { const f = b.querySelector(`[data-key="${focused}"]`); if (f) f.focus(); }
};

/* ---- Checkpoints ---- */
handlers.checkpoints = m => {
  if (m.game !== curGame()) return;
  const b = $('#cpBody'); b.innerHTML = '';
  if (m.nowName) b.append(el('div', 'line gold', esc('Your game is at: ' + m.nowName)));
  let sec = null, chapter = -1;
  for (const c of m.list) {
    if (c.chapter !== chapter) { chapter = c.chapter; sec = section(b, `Chapter ${c.chapter} · ${c.chapterTitle}`); }
    const r = el('div', 'cp' + (m.nowRow != null && c.row <= m.nowRow ? ' done' : '') + (m.nowRow === c.row ? ' now' : ''));
    r.append(el('span', 'n', String(c.number)), el('span', '', esc(c.name.replace(/-/g, ' '))));
    // Play from here: straight into this checkpoint, in practice mode (your saves stay as they are)
    const go = el('button', 'btn sm ghost cpplay', 'Play from here'); go.title = 'Starts the game at this checkpoint in practice mode: your saves stay as they are.';
    go.onclick = () => cmd('checkpoints.play', { game: m.game, task: c.task }); go.disabled = !!(ST && ST.running);
    r.append(go);
    sec.append(r);
  }
  const now = $('.cp.now', b);
  if (now) requestAnimationFrame(() => { const pg = $('#p-checkpoints'); pg.scrollTop = Math.max(0, now.offsetTop - pg.clientHeight / 2); });
};

/* ---- Trophies ---- */
let trFilter = 'all', trTimer = 0;
$$('#trFilter b').forEach(b => b.onclick = () => { trFilter = b.dataset.f; $$('#trFilter b').forEach(x => x.classList.toggle('on', x === b)); cmd('trophies', { game: curGame() }); });
const GRADE = { P: 'Platinum', G: 'Gold', S: 'Silver', B: 'Bronze' };
let trLast = '';
handlers.trophies = m => {
  if (m.game !== curGame()) return;
  const key = JSON.stringify([m.game, trFilter, m.list && m.list.map(t => t.when)]);
  if (key === trLast) return;   // (polled every 1.5 s: redrawn only when something changed)
  trLast = key;
  const b = $('#trBody'); b.innerHTML = '';
  if (m.none) { $('#trSummary').textContent = ''; b.append(el('div', 'line muted', 'No trophy list for this game. Set the game folder on the Game page (it needs sce_sys/trophy/trophy0N.trp).')); return; }
  const earned = m.list.filter(t => t.when), total = {}, got = {};
  for (const t of m.list) { total[t.grade] = (total[t.grade] || 0) + 1; if (t.when) got[t.grade] = (got[t.grade] || 0) + 1; }
  const grades = 'PGSB'.split('').filter(g => total[g]).map(g => `${GRADE[g]} ${got[g] || 0}/${total[g]}`).join('   ');
  $('#trSummary').innerHTML = `<b>${esc(m.title)}</b><br>${earned.length} of ${m.list.length} earned · ${Math.floor(earned.length * 100 / m.list.length)}%   ·   ${esc(grades)}`;
  const list = el('div', 'trl'); b.append(list);
  let shown = 0;
  for (const t of m.list) {
    if (trFilter === 'earned' && !t.when || trFilter === 'locked' && t.when) continue;
    shown++;
    const hidden = t.hidden && !t.when;
    const r = el('div', 'tr' + (t.when ? ' got' : ''));
    const ic = el('div', 'ic'); ic.style.backgroundImage = `url("${t.icon}")`;
    const mid = el('div', 'mid');
    mid.append(el('div', 't', esc(hidden ? 'Hidden trophy' : t.name)), el('div', 's', esc(hidden ? 'Keep playing to find out how to earn it.' : t.detail)));
    const side = el('div', 'side'); side.append(el('div', 'g g' + t.grade, esc(GRADE[t.grade] || 'Bronze')), el('div', 's', esc(t.when || 'Locked')));
    r.append(ic, mid, side); list.append(r);
  }
  if (!shown) b.append(el('div', 'line muted', trFilter === 'earned' ? 'Nothing here yet.' : 'Every trophy is earned.'));
};
// The game writes an unlock as it happens: the page asks again every 1.5 s while it is open.
setInterval(() => { if (($('.page.on') || {}).id === 'p-trophies') cmd('trophies', { game: curGame() }); }, 1500);
