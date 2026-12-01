/* Uncharted launcher: the menu theme from the player's own game files (the launcher decodes it once and caches it).
   Web Audio: decoded once, looped without a gap, faded in and out; it stops while the game runs. The Music switch
   (top right) is the launcher's setting launcher_music (off at first), its volume launcher_music_volume. */
'use strict';
const Music = { ctx: null, buf: null, src: null, gain: null, wanted: false, url: null, loading: false,
  // Linux (WebKitGTK) holds a page's sound back until the page is used (autoplay policy; WebView2 is started with
  // --autoplay-policy=no-user-gesture-required, Photino has no such switch): there the launcher opens with the music
  // off whatever the setting says, and the Music switch starts it (a click, which WebKitGTK lets play).
  held: HOST === 'linux' };
function musicVolume() { const v = parseFloat(ST && ST.settings.launcher_music_volume); return isFinite(v) ? Math.min(1, Math.max(0, v / 100)) : 0.4; }
function musicPlay() {
  if (!Music.buf || Music.src) return;
  Music.ctx = Music.ctx || new AudioContext();
  Music.gain = Music.ctx.createGain(); Music.gain.gain.value = 0; Music.gain.connect(Music.ctx.destination);
  Music.src = Music.ctx.createBufferSource(); Music.src.buffer = Music.buf; Music.src.loop = true; Music.src.connect(Music.gain);
  Music.src.start();
  Music.gain.gain.linearRampToValueAtTime(musicVolume(), Music.ctx.currentTime + 1.2);
  $('#bMusic') && $('#bMusic').classList.add('on', 'playing');
}
function musicStop() {
  if (!Music.src) return;
  const src = Music.src, g = Music.gain, t = Music.ctx.currentTime;
  g.gain.cancelScheduledValues(t); g.gain.setValueAtTime(g.gain.value, t); g.gain.linearRampToValueAtTime(0, t + 0.6);
  src.stop(t + 0.65); Music.src = null;
  $('#bMusic') && $('#bMusic').classList.remove('playing');
}
async function musicLoad(url) {
  if (Music.buf || Music.loading) return;
  Music.loading = true;
  try {
    Music.ctx = Music.ctx || new AudioContext();
    const data = await (await fetch(url)).arrayBuffer();
    Music.buf = await Music.ctx.decodeAudioData(data);
  } catch (e) { send({ t: 'log', s: 'music: ' + e.message }); }
  Music.loading = false;
  musicUpdate();
}
function musicUpdate() {
  // wanted: the switch is on and no game is running
  Music.wanted = !!(ST && ST.settings.launcher_music) && !Music.held && !(ST && ST.running);
  const b = $('#bMusic'); if (b) b.classList.toggle('off', !(ST && ST.settings.launcher_music) || Music.held);
  // (held, the music still loads at the start, so the click plays it at once, inside the click)
  if ((Music.wanted || (Music.held && ST && ST.settings.launcher_music && !ST.running)) && !Music.buf && !Music.loading) cmd('music');
  if (Music.wanted && !Music.buf) return;
  else if (Music.wanted) musicPlay(); else musicStop();
  if (Music.src && Music.gain) Music.gain.gain.linearRampToValueAtTime(musicVolume(), Music.ctx.currentTime + 0.3);
}
handlers.music = m => { if (m.none) { const b = $('#bMusic'); if (b) b.title = 'No music found in the game files'; return; } musicLoad(m.url); };
(() => {
  // (the now-playing equaliser: three bars that move while the music plays, flat when it is off or paused for the game)
  const b = el('b', 'mus off', '<span class="eq" aria-hidden="true"><i></i><i></i><i></i></span>&#9835; Music'); b.id = 'bMusic'; b.title = "The collection's menu theme, from your own game files";
  b.onclick = () => {
    // (Linux, music held at the start: the click starts it; with the setting off, the click turns it on as anywhere)
    // (the audio made and woken inside the click: WebKitGTK then lets it play, also after a load that ends later)
    if (HOST === 'linux') { Music.ctx = Music.ctx || new AudioContext(); Music.ctx.resume().catch(() => {}); }
    if (Music.held) { Music.held = false; if (ST && ST.settings.launcher_music) { musicUpdate(); return; } }
    cmd('set', { key: 'launcher_music', value: !(ST && ST.settings.launcher_music) });
  };
  const box = el('div', 'actl'); box.append(b); $('#stage').append(box);
})();
