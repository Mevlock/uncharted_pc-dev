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

  if (window.PAGE_CHECKS_MORE) for (const [name, f] of window.PAGE_CHECKS_MORE) await check(name, f);
  send({ t: 'log', s: `CHECK done ${results.filter(x => x).length}/${results.length}` });
})();
