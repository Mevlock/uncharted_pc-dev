/* Uncharted launcher: the page in the player's language. The page is written in English; every text node and the
   title / placeholder / data-label of an element is looked up in i18n.json (made by tools/export_options.py from the
   Python launcher's and the in-game menu's tables plus launcher-cs/i18n_launcher_cs.py) when it appears, also the
   rows built later and the launcher's messages. A text with values ("Game 3 deleted ...") matches its "{}" template;
   the values themselves are looked up too. The English original stays on the node, so a language change applies at
   once. */
'use strict';
const I18N = { lang: 'en', table: null, templates: [], orig: new WeakMap(), busy: false };
fetch('i18n.json').then(r => r.json()).then(t => { I18N.table = t; buildTemplates(); i18nApply(); }).catch(() => {});

function tr(text) {
  if (I18N.lang === 'en' || !I18N.table) return text;
  const t = I18N.table[I18N.lang]; if (!t) return text;
  const lead = text.match(/^\s*/)[0], tail = text.match(/\s*$/)[0], core = text.trim();
  if (!core) return text;
  if (t[core] !== undefined) return lead + t[core] + tail;
  for (const [re, key] of I18N.templates) {
    const m = re.exec(core);
    if (m) { let i = 1; return lead + t[key].replace(/\{\}/g, () => tr(m[i++] || '')) + tail; }
  }
  return text;
}
function buildTemplates() {
  const t = I18N.table && I18N.table[I18N.lang]; I18N.templates = [];
  if (!t) return;
  for (const key of Object.keys(t)) if (key.includes('{}'))
    I18N.templates.push([new RegExp('^' + key.split('{}').map(s => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')).join('(.+?)') + '$'), key]);
  I18N.templates.sort((a, b) => b[1].length - a[1].length);   // (the most specific first)
}
function i18nNode(n) {
  if (n.nodeType === 3) {
    if (n.parentNode && /^(SCRIPT|STYLE|PRE)$/.test(n.parentNode.nodeName)) return;
    let o = I18N.orig.get(n);
    if (o === undefined || (n.nodeValue !== o && n.nodeValue !== tr(o))) { o = n.nodeValue; I18N.orig.set(n, o); }
    const v = tr(o); if (n.nodeValue !== v) n.nodeValue = v;
  } else if (n.nodeType === 1) {
    for (const a of ['title', 'placeholder', 'data-label']) {
      if (!n.hasAttribute(a)) continue;
      const k = 'i18n-' + a, cur = n.getAttribute(a), was = n.getAttribute(k);
      if (was === null || (cur !== was && cur !== tr(was))) n.setAttribute(k, cur);   // (new English from the page)
      const v = tr(n.getAttribute(k)); if (n.getAttribute(a) !== v) n.setAttribute(a, v);
    }
    if (n.nodeName === 'OPTION' && n.firstChild) i18nNode(n.firstChild);
    for (const c of n.childNodes) i18nNode(c);
  }
}
function i18nApply() { if (I18N.busy) return; I18N.busy = true; try { i18nNode(document.body); document.title = tr('Uncharted'); } finally { I18N.busy = false; } }
function setLanguage(lang) {
  lang = lang || 'en';
  if (lang === I18N.lang) return;
  I18N.lang = lang; buildTemplates(); i18nApply();   // (not documentElement.lang: changing it stalled the WebView2 page capture)
}
new MutationObserver(list => {
  if (I18N.busy || I18N.lang === 'en') return;
  I18N.busy = true;
  try { for (const m of list) { if (m.type === 'characterData') i18nNode(m.target); else for (const n of m.addedNodes) i18nNode(n); if (m.type === 'attributes') i18nNode(m.target); } }
  finally { I18N.busy = false; }
}).observe(document.body, { childList: true, subtree: true, characterData: true, attributes: true, attributeFilter: ['title', 'placeholder', 'data-label'] });
// (toasts and questions are set through textContent: the observer sees them as new text nodes)
