// Tests for the picture of the device in www/index.html (REQ-0054): every key and knob with a function shows its name, and an
// empty one invites to be filled. drawGrid() and drawKnobs() run on a small stand-in for the DOM; what happens on a click or a drag is tested
// in a browser (browser/). Usage: node test_preview.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'www', 'index.html'), 'utf8');
const cut = (a, b) => { const i = html.indexOf(a), j = html.indexOf(b, i); assert(i >= 0 && j > i, a); return html.slice(i, j); };
function El(tag) { this.tag = tag; this.kids = []; this.style = {}; this.className = ''; this.value = ''; this.own = ''; this.dataset = {}; }
El.prototype = {
  setAttribute() {}, replaceChildren(...e) { this.kids = e; this.own = ''; },
  appendChild(e) { this.kids.push(e); return e; }, append(...e) { this.kids.push(...e); },
  getContext() { return { drawImage() {} }; },
  set innerHTML(v) { this.kids = []; this.own = ''; }, get innerHTML() { return ''; },
  set textContent(v) { this.kids = []; this.own = String(v); }, get textContent() { return this.own + this.kids.map(k => k.textContent).join(''); },
};
const els = {}, $ = id => els[id] || (els[id] = new El('#' + id));
const place = fs.readFileSync(path.join(__dirname, '..', 'www', 'place.js'), 'utf8');
const code = place + cut("const $=id=>", 'const iconCache').replace(/const \$=.*\n/, '') + 'const iconCache={},sideCache={};' +
  cut('/* ==ICON-PURE-BEGIN==', '/* ==LABELFIT-PURE-BEGIN==') + cut('/* ==LABELFIT-PURE-BEGIN==', '/* ---- action form: pure') +
  cut('/* ==ACTFORM-PURE-BEGIN==', '/* ==ACTFORM-PURE-END==');
const env = {
  $, document: { createElement: t => new El(t) }, BUILTIN_ICONS: { play: '<path/>' }, fetch: async () => { await new Promise(r => setTimeout(r, env.slow || 0)); return { ok: false }; }, ldHeaders: () => ({}),
};
const page = new Function(...Object.keys(env), code + `
const pageNames=()=>cfg.pages.map(p=>p.name);
return {setCfg:c=>{cfg=c;},svcSet,drawGrid,drawKnobs,side:v=>{hasSide=v;},select:p=>{pick=p;},group:g=>{grouped=g;}};`)(...Object.values(env));

const wait = ms => new Promise(r => setTimeout(r, ms));
const caption = c => c.kids[1].textContent, picture = c => c.kids[0].textContent;
const next = { type: 'service', service: 'sp', op: 'next' }, dial = { type: 'service_dial', service: 'sp', modes: [{ mode: 'pl' }] };
(async () => {
  const one = { id: 'sp', name: 'Spotify', ops: [{ id: 'next', label: '次の曲', params: [] }], modes: [{ id: 'pl', label: 'プレイリスト', params: [] }] };
  page.svcSet([one, { id: 'x', name: 'X', ops: [], modes: [] }]);
  page.setCfg({ pages: [{ name: 'Home', keys: [
    { index: 0, action: next }, { index: 1, label: 'A', action: next }, { index: 2, icon: 'builtin:play', action: next }, { index: 3, icon: 'x.rgb565', action: next },
    { index: 4, toggle: true, action: next }, { index: 5, label: 'only a label' }, { index: 6, action: { type: 'page', page: 0 } }, { index: 7, action: { type: 'new' } }],
  knobs: [{ index: 1, dial }, { index: 2, dial, label: 'V' }, { index: 3, dial, icon: 'builtin:play' }, { index: 4, cw: next, ccw: next }, { index: 5, dial, icon: 'x.rgb565' }] }] });
  await page.drawGrid(); await page.drawKnobs();
  const keys = $('grid').kids, knobs = [...$('kleft').kids, ...$('kright').kids];
  assert.strictEqual(keys.length, 12); assert.strictEqual(knobs.length, 6);
  for (const i of [0, 1, 2, 3, 4]) assert.strictEqual(caption(keys[i]), 'Spotify: 次の曲', 'key ' + i);
  assert.strictEqual(caption(keys[6]), 'ページ: Home'); assert.strictEqual(caption(keys[7]), 'new');
  for (const i of [5, 8, 9, 10, 11]) assert.strictEqual(caption(keys[i]), '', 'key ' + i + ' has no function');
  for (const i of [0, 1, 2, 4]) assert.strictEqual(caption(knobs[i]), 'Spotify: プレイリスト', 'knob ' + (i + 1));
  assert.strictEqual(caption(knobs[3]), '回す Spotify: 次の曲'); assert.strictEqual(caption(knobs[5]), '');
  assert.strictEqual(picture(keys[0]), '本体で表示'); assert.strictEqual(picture(keys[1]), 'A'); assert.strictEqual(picture(keys[6]), '');
  assert.strictEqual(picture(knobs[0]), '本体で表示');

  /* every place says what it is and where; an empty one is marked; the selected one too */
  assert.deepStrictEqual(keys.map(c => c.dataset.cell), [...Array(12).keys()].map(i => 'k' + i)); assert.deepStrictEqual(knobs.map(c => c.dataset.cell), ['n1', 'n2', 'n3', 'n4', 'n5', 'n6']);
  assert.deepStrictEqual(keys.map((c, i) => c.kids[0].className.includes('empty') ? i : -1).filter(i => i >= 0), [8, 9, 10, 11]); assert(knobs[5].kids[0].className.includes('empty') && !knobs[4].kids[0].className.includes('empty'));
  page.select({ t: 'k', i: 2 }); page.group('sp'); await page.drawGrid(); await page.drawKnobs();
  assert.deepStrictEqual($('grid').kids.map((c, i) => / sel/.test(c.className) ? i : -1).filter(i => i >= 0), [2]); assert.deepStrictEqual($('grid').kids.map((c, i) => / grp/.test(c.className) ? i : -1).filter(i => i >= 0), [0, 1, 2, 3, 4]); assert($('kleft').kids.every(c => !/ sel/.test(c.className) && / grp/.test(c.className)));
  page.select(null); page.group('');
  /* with one service its name would only take room */
  page.svcSet([one]); await page.drawGrid(); await page.drawKnobs(); assert.strictEqual(caption($('grid').kids[0]), '次の曲'); assert.strictEqual(caption($('kright').kids[0]), '回す 次の曲');
  /* a slow icon of an older drawing changes nothing */
  await wait(20); env.slow = 20; const a = [page.drawGrid(), page.drawKnobs()]; await wait(5); env.slow = 0; const b = [page.drawGrid(), page.drawKnobs()];
  await Promise.all([...a, ...b]); await wait(30);
  assert.strictEqual($('grid').kids.length, 12); assert.strictEqual($('kleft').kids.length + $('kright').kids.length, 6);
  assert.deepStrictEqual($('grid').kids.map(c => c.style.gridArea), [1, 2, 3].flatMap(r => [2, 3, 4, 5].map(c => r + ' / ' + c)));
  assert.deepStrictEqual([...$('kleft').kids, ...$('kright').kids].map(c => c.style.gridArea), ['1 / 1', '2 / 1', '3 / 1', '1 / 6', '2 / 6', '3 / 6']);
  page.side(false); await page.drawKnobs(); assert.strictEqual(picture($('kleft').kids[1]), 'V'); assert.strictEqual(caption($('kleft').kids[1]), 'プレイリスト'); page.side(true);

  assert(/\.deck \.grid,\.kcol\{display:contents\}/.test(html), 'keys and knobs share the rows of one grid');
  assert(cut("$('pageName').oninput=", '\n').includes('drawGrid();drawKnobs();'), 'a new page name is on the keys that go there');
  console.log('test_preview: OK');
})().catch(e => { console.error(e); process.exit(1); });
