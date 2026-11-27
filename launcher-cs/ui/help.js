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
  const rb = el('div', 'btnrow'); const mk = el('button', 'btn sm', 'Make the report zip'); mk.onclick = () => cmd('report');
  const cp = el('button', 'btn sm ghost', 'Copy the issues address'); cp.onclick = () => navigator.clipboard.writeText('https://github.com/Mevlock/uncharted_pc-dev/issues').then(() => toast('Copied.'));
  rb.append(mk, cp); rep.append(rb);
  const bench = section(h, 'Speed check');
  bench.append(el('div', 'line', 'Starts the game you chose on the Play page and measures the frame rate every 5 seconds while you play or stand still. Close the game to see the result: average, the slowest 5 seconds and the slowest single frame.'));
  const bb = el('div', 'btnrow'); const run = el('button', 'btn sm', 'Run the speed check'); run.id = 'benchBtn'; run.onclick = () => cmd('play', { bench: true });
  bb.append(run); bench.append(bb);
  const res = el('div', 'bench'); res.id = 'benchRes'; res.hidden = true; bench.append(res);
  const links = section(h, 'Links');
  links.append(el('div', 'line', 'Releases and release notes: <b>github.com/Mevlock/uncharted_pc-dev/releases</b><br>This launcher\'s source and licence (GPL-3.0): the launcher-cs folder of the same repository.'));
}
handlers.bench = m => {
  const r = $('#benchRes'); if (!r) return; r.hidden = false;
  if (m.live) { r.innerHTML = `<div><b>${esc(m.fps)}</b><span>FPS now</span></div>`; return; }
  if (!m.windows) { r.innerHTML = '<div class="line muted">No frame rate measured (the game did not run long enough).</div>'; return; }
  r.innerHTML = `<div><b>${m.avg}</b><span>average FPS</span></div><div><b>${m.low}</b><span>slowest 5 s</span></div><div><b>${m.worst} ms</b><span>slowest frame</span></div>`;
};
