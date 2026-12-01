/* Uncharted launcher: the Help page (answers, a report zip, the speed check). Links are shown as text. */
'use strict';
const FAQ = [
  ['The first minutes stutter', "The game builds its shaders for your graphics card the first time. Shader preparation does it before playing (Advanced > Shader preparation, or Prepare all three games); after that it does not stutter again. A graphics driver update can make it prepare once more."],
  ["The game does not start", "Check the game folder on the Game page: it must hold eboot.bin (your own dump of the collection: EU, US, Spanish or Russian, version 1.00 or 1.02). The Log page and last_run.log say what stopped it."],
  ['"Graphics driver lost" or a frozen screen', "Update the graphics driver first. If it still happens, set Display > Frame pacing to Off and report it with the report zip below."],
  ['Low frame rate or half speed on a 4 or 6 GB card', "Use Render resolution 1920 × 1080, Automatic or Performance: above 1920 × 1080 the game may not fit in the card's memory. FSR needs a little less memory than DLSS."],
  ['The controller does nothing', "Controls > Vibration > Detect controller shows whether it is found. With the game on one screen and other programs on another, turn on Keep the controller working in the background."],
  ['HDR looks grey or too dark', "Turn on Use HDR in the Windows display settings first, then set Peak brightness to your display's peak and Paper white to taste (Display > HDR)."],
  ['Where are my saves?', "In the saves folder (Game page; empty means the user folder next to the launcher): user/savedata. The Saves page lists your games; deleted ones go to savedata-deleted, never erased."],
  ['Going back to an older version', "Advanced > Updates and versions: choose a version and Change version. Saves, settings and the shader cache stay; the version you leave is kept, so you can come back."],
];
function buildHelp() {
  const h = $('#helpBody'); h.innerHTML = '';
  const faq = section(h, 'Common problems');
  for (const [q, a] of FAQ) {
    const d = el('details', 'faq'); d.append(el('summary', '', esc(q)), el('div', 'a', esc(a))); faq.append(d);
  }
  const rep = section(h, 'Report a problem');
  rep.append(el('div', 'line', 'Make a zip with what a report needs: the last game logs, the settings files, the launcher\'s log and a short system summary. It goes on your desktop; nothing is sent anywhere. Attach it to an issue at <b>github.com/Mevlock/uncharted_pc-dev/issues</b>.'));
  rep.append(el('div', 'line muted', 'In the zip and in last_run.log your Windows user name and your user folder are replaced by %USERPROFILE%, and the paths of your own cover pictures are left out.'));
  rep.append(el('div', 'line muted', "If the game crashed, the zip also holds its crash dump (crash.dmp, the program's state at the crash), with your Windows user name and PC name taken out."));
  const rb = el('div', 'btnrow'); const mk = el('button', 'btn sm', 'Make the report zip'); mk.onclick = () => cmd('report');
  const cp = el('button', 'btn sm ghost', 'Copy the issues address'); cp.onclick = () => navigator.clipboard.writeText('https://github.com/Mevlock/uncharted_pc-dev/issues').then(() => toast('Copied.'));
  rb.append(mk, cp); rep.append(rb);
  // The speed check: the game's own benchmark (BB_BENCHMARK): a fixed spot of the game chosen on the Play page, in
  // practice mode, so it needs no save; the results file is read back here, with the previous run to compare.
  const bench = section(h, 'Speed check');
  bench.append(el('div', 'line', 'Runs a 60-second benchmark at a fixed spot; no save needed.'));
  bench.append(el('div', 'line muted', 'It starts the game chosen on the Play page at its benchmark scene, turns the camera once round, shows the result and closes the game. Do not touch the controls meanwhile.'));
  const bb = el('div', 'btnrow');
  const run = el('button', 'btn sm', 'Run the benchmark'); run.id = 'benchBtn'; run.onclick = () => { benchMsg(''); cmd('bench', {}); };
  const quick = el('button', 'btn sm ghost', 'Quick speed check while you play'); quick.title = 'Measures the frame rate every 5 seconds while you play; close the game to see the result.';
  quick.onclick = () => { benchMsg(''); cmd('bench', { quick: true }); };
  bb.append(run, quick); bench.append(bb);
  const msg = el('div', 'line'); msg.id = 'benchMsg'; msg.hidden = true; bench.append(msg);
  const res = el('div', 'bench'); res.id = 'benchRes'; res.hidden = true; bench.append(res);
  const cmp = el('div', 'line muted'); cmp.id = 'benchCmp'; cmp.hidden = true; bench.append(cmp);
  const hist = el('div', 'benchhist'); hist.id = 'benchHist'; bench.append(hist);
  cmd('bench.history');
  const links = section(h, 'Links');
  links.append(el('div', 'line', 'Releases and release notes: <b>github.com/Mevlock/uncharted_pc-dev/releases</b><br>This launcher\'s source and licence (GPL-3.0): the launcher-cs folder of the same repository.'));
}
function benchMsg(text, kind, offer) {
  const m = $('#benchMsg'); if (!m) return;
  m.hidden = !text; m.className = 'line ' + (kind || ''); m.innerHTML = esc(text || '');
  if (offer === 'prepare') { const b = el('button', 'btn sm', 'Prepare shaders now'); b.style.marginLeft = '12px'; b.onclick = () => cmd('play', { prepare: true }); m.append(b); }
  if (offer === 'quick') { const b = el('button', 'btn sm ghost', 'Quick speed check while you play'); b.style.marginLeft = '12px'; b.onclick = () => { benchMsg(''); cmd('bench', { quick: true }); }; m.append(b); }
}
const fps1 = v => v == null ? '–' : (+v).toFixed(1);
handlers.bench = m => {
  const r = $('#benchRes'); if (!r) return;
  if (m.note) { benchMsg(m.note, 'muted'); return; }
  if (m.running) { r.hidden = true; $('#benchCmp').hidden = true; benchMsg(`The benchmark is running: ${m.scene}. It takes about a minute and a half; the game closes by itself.`, 'gold'); return; }
  if (m.failed) { r.hidden = true; $('#benchCmp').hidden = true; benchMsg(m.text, 'error', m.offer); return; }
  // the quick speed check (frame rate lines while playing)
  r.hidden = false;
  if (m.live) { r.innerHTML = `<div><b>${esc(m.fps)}</b><span>FPS now</span></div>`; return; }
  if (!m.windows) { r.innerHTML = '<div class="line muted">No frame rate measured (the game did not run long enough).</div>'; return; }
  r.innerHTML = `<div><b>${esc(m.avg)}</b><span>average FPS</span></div><div><b>${esc(m.low)}</b><span>slowest 5 s</span></div><div><b>${esc(m.worst)} ms</b><span>slowest frame</span></div>`;
};
handlers.benchHistory = m => {
  const r = $('#benchRes'), c = $('#benchCmp'), h = $('#benchHist'); if (!r) return;
  if (m.latest) {
    const x = m.latest;
    benchMsg(`${x.sceneName} · ${x.time}` + (x.settings ? ' · ' + x.settings : ''), 'muted');
    r.hidden = false;
    r.innerHTML = `<div><b>${esc(fps1(x.avg))}</b><span>average FPS</span></div><div><b>${esc(fps1(x.low1))}</b><span>1% low</span></div>` +
      `<div><b>${esc(fps1(x.low01))}</b><span>0.1% low</span></div><div><b>${esc(fps1(x.worst))} ms</b><span>slowest frame</span></div>` +
      `<div><b>${esc(x.over33 ?? '–')}</b><span>frames over 33 ms</span></div>`;
    const notes = [];
    if (x.notComparable) notes.push('A menu, cutscene or loading screen interrupted the run: not comparable.');
    if (x.compiles > 0) notes.push('Shaders were built during the run (hitches): prepare the shaders again.');
    if (m.previous) {
      const p = m.previous, pct = (a, b) => { const d = (a - b) / b * 100; return (d >= 0 ? '+' : '') + d.toFixed(1) + '%'; };
      notes.unshift(`Compared with ${p.time} (same scene and settings): average ${pct(x.avg, p.avg)}, 1% low ${pct(x.low1, p.low1)}.`);
    } else notes.unshift('No earlier run of this scene with these settings to compare.');
    c.hidden = false; c.innerHTML = ''; for (const n of notes) c.append(el('span', '', esc(n)), document.createTextNode(' '));   // (one text per sentence: each is translated)
  }
  h.innerHTML = '';
  if (m.history && m.history.length) {
    h.append(el('div', 'hh', esc('Earlier runs')));
    for (const x of m.history) {
      const row = el('div', 'hr');
      row.append(el('span', 't', esc(x.time)), el('span', 's', esc(x.sceneName)), el('span', 'n', esc(fps1(x.avg) + ' FPS')),
                 el('span', 'n', esc('1% ' + fps1(x.low1))), el('span', 'd', esc(x.result === 'done' ? x.settings : x.result)));
      h.append(row);
    }
  }
};
