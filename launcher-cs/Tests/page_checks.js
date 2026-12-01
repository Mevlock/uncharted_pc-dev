// SPDX-License-Identifier: GPL-3.0-or-later
// Checks run inside the launcher's page (page_checks.ps1 starts the launcher hidden, with temporary folders, and puts
// this file in UNCHARTED_SHOT_JS). Each check logs "page: CHECK ok <name>" or "page: CHECK FAIL <name>: <why>"; the
// last line is "page: CHECK done <passed>/<total>".
(async () => {
  const wait = ms => new Promise(r => setTimeout(r, ms));
  const until = async (f, ms = 4000) => { for (let t = 0; t < ms; t += 100) { try { if (f()) return true; } catch (e) { } await wait(100); } return false; };
  const results = [];
  const check = async (name, f) => {
    try { const why = await f(); results.push(!why); send({ t: 'log', s: why ? `CHECK FAIL ${name}: ${why}` : `CHECK ok ${name}` }); }
    catch (e) { results.push(false); send({ t: 'log', s: `CHECK FAIL ${name}: ${e.message}` }); }
  };
  await until(() => window.ST && window.SCHEMA || (typeof ST !== 'undefined' && ST && SCHEMA));

  await check('display refresh rate after the frame rate hint', async () => {
    if (!ST.display || !(ST.display.hz > 1)) return 'no refresh rate in the state';
    const d = document.querySelector('[data-opt="frame_rate"] .d');
    if (!d) return 'no frame rate row';
    const hz = d.querySelector('.hz');
    return hz && hz.textContent.trim() === `Your display runs at ${ST.display.hz} Hz.` ? '' : 'hint: ' + d.textContent;
  });
  await check('no refresh rate on other rows', async () =>
    document.querySelectorAll('[data-opt] .d .hz').length === 2 ? '' : 'rows with it: ' + document.querySelectorAll('[data-opt] .d .hz').length);

  await check('language list: all of them while the copy is not read', async () => {
    const all = SCHEMA.options.find(o => o.key === 'language').values;
    if (languageValues(all, null, '1') !== all || languageValues(all, [], '1') !== all) return 'filtered without a list';
    const sel = document.querySelector('[data-opt="language"] select');
    if (!sel) return 'no Language row';
    return ST.langs || sel.options.length === all.length ? '' : `${sel.options.length} of ${all.length} choices`;
  });
  await check('language list: only the languages of the copy, with what each has', async () => {
    const all = SCHEMA.options.find(o => o.key === 'language').values;
    const got = languageValues(all, [['1', true], ['18', true], ['2', true], ['14', false]], '2');
    const want = [['1', 'English (United States) (text and voices)'], ['18', 'English (United Kingdom) (text and voices)'],
                  ['2', 'French (text and voices)'], ['14', 'Danish (text, English voices)']];
    return JSON.stringify(got) === JSON.stringify(want) ? '' : JSON.stringify(got);
  });
  await check('language list: a stored language the copy lacks stays, shown as English', async () => {
    const all = SCHEMA.options.find(o => o.key === 'language').values;
    const got = languageValues(all, [['1', true], ['2', true]], '0');
    if (JSON.stringify(got[0]) !== JSON.stringify(['0', 'English (your Language, Japanese, is not in this copy)'])) return JSON.stringify(got[0]);
    if (got.length !== 3 || got[1][0] !== '1' || got[2][0] !== '2') return JSON.stringify(got);
    const s = select(got, '0', () => { });
    if (s.value !== '0' || s.options.length !== 3) return `selected ${s.value} of ${s.options.length}`;
    for (const lang of ['de', 'ja']) {
      const t = I18N.table && I18N.table[lang];
      if (!t || !t['English (your Language, {}, is not in this copy)'] || !t['{} (text and voices)'] || !t['{} (text, English voices)']) return 'no translation: ' + lang;
    }
    return '';
  });

  await check('fullscreen resolutions: every size that fits, smallest to largest', async () => {
    const sel = document.querySelector('[data-opt="fullscreen_resolution"] select');
    if (!sel) return 'no Fullscreen resolution row';
    const vals = [...sel.options].map(o => o.value);
    if (vals[0] !== 'desktop') return 'Desktop is not first: ' + vals.join(',');
    if (JSON.stringify(vals) !== JSON.stringify(ST.fsres)) return `order ${vals.join(',')} vs ${ST.fsres.join(',')}`;
    const d = ST.display; if (!d) return '';
    const sizes = vals.slice(1).map(v => v.split('x').map(Number));
    if (sizes.some(([w, h]) => w > d.w || h > d.h)) return 'a size larger than the desktop ' + d.w + 'x' + d.h;
    if (sizes.some(([w, h], i) => i > 0 && (w < sizes[i - 1][0] || (w === sizes[i - 1][0] && h < sizes[i - 1][1])))) return 'not smallest to largest';
    send({ t: 'log', s: `CHECK note fullscreen list on ${d.w}x${d.h}: ${[...sel.options].map(o => o.textContent).join(' | ')}` });
    return '';
  });

  // typed entry beside a slider (menu_size: 70-160 %, step 5)
  const box = () => document.querySelector('[data-opt="menu_size"] .rngv');
  const type = (text, how = 'enter') => {
    const v = box(); v.focus(); v.value = text;
    if (how === 'enter') v.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true }));
    else if (how === 'escape') v.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
    else v.dispatchEvent(new Event('change'));
  };
  await check('slider entry: typed value taken (rounded to the step)', async () => {
    if (!box()) return 'no entry box beside the menu size slider';
    type('72');
    return await until(() => ST.store.menu_size === '70') ? (box().value === '70%' ? '' : 'box shows ' + box().value) : 'store ' + ST.store.menu_size;
  });
  await check('slider entry: clamped to the range', async () => {
    type('999', 'change');
    return await until(() => ST.store.menu_size === '160') ? (box().value === '160%' ? '' : 'box shows ' + box().value) : 'store ' + ST.store.menu_size;
  });
  await check('slider entry: not a number puts the value back', async () => {
    type('abc');
    await wait(300);
    return ST.store.menu_size === '160' && box().value === '160%' ? '' : `store ${ST.store.menu_size}, box ${box().value}`;
  });
  await check('slider entry: Escape puts the value back', async () => {
    type('100', 'escape');
    await wait(300);
    return ST.store.menu_size === '160' && box().value === '160%' ? '' : `store ${ST.store.menu_size}, box ${box().value}`;
  });
  await check('slider entry: the slider follows', async () => {
    type('125');
    await until(() => ST.store.menu_size === '125');
    const r = document.querySelector('[data-opt="menu_size"] input[type=range]');
    return r && +r.value === 125 ? '' : 'slider at ' + (r && r.value);
  });
  await check('slider entry: decimal comma (log slider on Controls)', async () => {
    const v = document.querySelector('#p-controls .rngv');
    if (!v) return 'no entry on the Controls page';
    v.value = '1,5'; v.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true }));
    await wait(200);
    return parseFloat(v.value) === 1.5 ? '' : 'box shows ' + v.value;
  });

  // the cover picture editor, on a picture of the player's own (page_checks.ps1: 400 x 200, PAGE_ART)
  const pic = () => document.getElementById('artEdPic');
  await check('picture editor: opens on ours, the sliders off', async () => {
    openArtEditor('u1');
    if (!document.getElementById('artEd').classList.contains('on')) return 'not open';
    const inputs = [...document.querySelectorAll('#artEdCtl input')];
    return inputs.length === 6 && inputs.every(i => i.disabled) && !document.getElementById('artEdOrig').hidden ? '' : 'controls ' + inputs.length;
  });
  await check('picture editor: the player\'s picture drawn with its crop', async () => {
    if (!window.PAGE_ART) return 'no test picture';
    document.getElementById('artEd').classList.remove('on');
    cmd('art', { key: 'u1' });   // (page_checks.ps1: UNCHARTED_TEST_PICK answers the picker; the page's "set" takes no path)
    if (!await until(() => ST.settings.art_u1 === window.PAGE_ART)) return 'art_u1 not set';
    openArtEditor('u1');
    if (!await until(() => AE.iw === 400)) return 'picture not loaded';
    // a 2:1 picture in a square: twice as wide as the box, centred
    const s = pic().style;
    return s.backgroundSize === '200% 100%' && s.backgroundPosition === '50% 50%' ? '' : `${s.backgroundSize} / ${s.backgroundPosition}`;
  });
  const typeIn = (k, text) => { const v = document.querySelector(`#artEdCtl [data-k="${k}"] .rngv`); v.value = text; v.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true })); };
  await check('picture editor: focus point and zoom', async () => {
    typeIn('x', '0');
    const a = pic().style.backgroundPosition;
    typeIn('zoom', '2');
    const s = pic().style;
    return a === '0% 50%' && s.backgroundSize === '400% 200%' && s.backgroundPosition === '0% 50%' ? '' : `${a}; ${s.backgroundSize} / ${s.backgroundPosition}`;
  });
  await check('picture editor: Save keeps the crop; the cover shows it', async () => {
    [...document.querySelectorAll('#artEdActs button')].find(b => b.textContent === 'Save changes').click();
    if (!await until(() => ST.settings.art_crops && ST.settings.art_crops.u1 && ST.settings.art_crops.u1.zoom === 2 && ST.settings.art_crops.u1.x === 0)) return 'saved ' + JSON.stringify(ST.settings.art_crops);
    const cv = document.querySelector('.bc[data-g="u1"] .cv');
    return await until(() => cv.style.backgroundSize === '400% 200%' && cv.style.backgroundPosition === '0% 50%') ? '' : `cover ${cv.style.backgroundSize} / ${cv.style.backgroundPosition}`;
  });
  await check('picture editor: values out of range are clamped', async () => {
    cmd('art.save', { key: 'u1', source: 'current', crop: { zoom: 9, x: -1, y: 'x' } });
    return await until(() => ST.settings.art_crops.u1.zoom === 3 && ST.settings.art_crops.u1.x === 0 && ST.settings.art_crops.u1.y === 0.5) ? '' : JSON.stringify(ST.settings.art_crops.u1);
  });
  await check('picture editor: Restore goes back to ours', async () => {
    openArtEditor('u1');
    await until(() => AE.iw === 400);
    const buttons = [...document.querySelectorAll('#artEdActs button')];
    buttons.find(b => b.textContent === 'Restore').click();
    if (![...document.querySelectorAll('#artEdCtl input')].every(i => i.disabled)) return 'sliders still on';
    buttons.find(b => b.textContent === 'Save changes').click();
    return await until(() => ST.settings.art_u1 === '' && ST.settings.art_crops.u1.zoom === 1) ? '' : `art_u1 ${ST.settings.art_u1}`;
  });

  if (window.PAGE_CHECKS_MORE) for (const [name, f] of window.PAGE_CHECKS_MORE) await check(name, f);
  send({ t: 'log', s: `CHECK done ${results.filter(x => x).length}/${results.length}` });
})();
