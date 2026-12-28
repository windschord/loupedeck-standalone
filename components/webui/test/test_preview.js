// Tests for the picture of the device in www/index.html (REQ-0054): every key and knob with a function shows its name, and a press of 反映
// changes the picture at once. drawGrid(), drawKnobs() and the handlers run on a small stand-in for the DOM. Usage: node test_preview.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'www', 'index.html'), 'utf8');
const cut = (a, b) => { const i = html.indexOf(a), j = html.indexOf(b, i); assert(i >= 0 && j > i, a); return html.slice(i, j); };
function El(tag) { this.tag = tag; this.kids = []; this.style = {}; this.className = ''; this.value = ''; this.own = ''; }
El.prototype = {
  appendChild(e) { this.kids.push(e); return e; }, append(...e) { this.kids.push(...e); },
  getContext() { return { drawImage() {} }; },
  set innerHTML(v) { this.kids = []; this.own = ''; }, get innerHTML() { return ''; },
  set textContent(v) { this.kids = []; this.own = String(v); }, get textContent() { return this.own + this.kids.map(k => k.textContent).join(''); },
};
const els = {}, $ = id => els[id] || (els[id] = new El('#' + id));
const code = cut("const $=id=>", 'const iconCache').replace(/const \$=.*\n/, '') + 'const iconCache={},sideCache={};' +
  cut('/* ==ICON-PURE-BEGIN==', '/* the icon list') + cut('/* ==LABELFIT-PURE-BEGIN==', 'function key(i)') + cut('function key(i)', '/* ---- action form: pure') +
  cut('/* ==ACTFORM-PURE-BEGIN==', '/* ==ACTFORM-PURE-END==') + cut('const pageNames=', 'const AFO=') +
  cut("$('apply').onclick=", "$('clear').onclick=") + cut("$('kapply').onclick=", "$('kclear').onclick=");
const env = {
  $, document: { createElement: t => new El(t) }, BUILTIN_ICONS: { play: '<path/>' }, fetch: async () => { await new Promise(r => setTimeout(r, env.slow || 0)); return { ok: false }; }, ldHeaders: () => ({}),
  msg() {}, utf8len: v => Buffer.byteLength(v), afMsg: (l, e) => l + ': ' + e.map(x => x.msg).join(), fillForm() { env.filled = 'key'; }, fillKnob() { if (env.filled !== 'key') env.filled = 'knob'; }, act: {},
};
const page = new Function(...Object.keys(env), code + `
const get=f=>({get:()=>act[f]||{errors:[]}}), afKey=get('key'), afKnob={cw:get('cw'),ccw:get('ccw'),press:get('press')};
let dialM={service:''}, dialRaw=null;
return {setCfg:c=>{cfg=c;},cfg:()=>cfg,svcSet,drawGrid,drawKnobs,side:v=>{hasSide=v;},sel:()=>[sel,ksel],pickKey:i=>{sel=i;},pickKnob:(i,m)=>{ksel=i;dialM=m;}};`)(...Object.values(env));

const wait = ms => new Promise(r => setTimeout(r, ms));
const caption = c => c.kids[1].textContent, picture = c => c.kids[0].textContent;
const next = { type: 'service', service: 'sp', op: 'next' }, dial = { type: 'service_dial', service: 'sp', modes: [{ mode: 'pl' }] };
(async () => {
  page.svcSet([{ id: 'sp', name: 'Spotify', ops: [{ id: 'next', label: '次の曲', params: [] }], modes: [{ id: 'pl', label: 'プレイリスト', params: [] }] }]);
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
  assert.strictEqual(picture(knobs[0]), '1 TL本体で表示');

  /* a click on the picture or on the text selects; a slow icon of an older drawing changes nothing */
  keys[1].kids[1].onclick(); assert.deepStrictEqual(page.sel(), [1, 0]); knobs[1].kids[0].onclick(); assert.deepStrictEqual(page.sel(), [-1, 2]);
  await wait(20); env.slow = 20; const a = [page.drawGrid(), page.drawKnobs()]; await wait(5); env.slow = 0; const b = [page.drawGrid(), page.drawKnobs()];
  await Promise.all([...a, ...b]); await wait(30);
  assert.strictEqual($('grid').kids.length, 12); assert.strictEqual($('kleft').kids.length + $('kright').kids.length, 6);
  assert.deepStrictEqual($('grid').kids.map(c => c.style.gridArea), [1, 2, 3].flatMap(r => [2, 3, 4, 5].map(c => r + ' / ' + c)));
  assert.deepStrictEqual([...$('kleft').kids, ...$('kright').kids].map(c => c.style.gridArea), ['1 / 1', '2 / 1', '3 / 1', '1 / 6', '2 / 6', '3 / 6']);
  page.side(false); await page.drawKnobs(); assert.strictEqual(picture($('kleft').kids[1]), '2 CLV'); assert.strictEqual(caption($('kleft').kids[1]), 'Spotify: プレイリスト'); page.side(true);

  page.pickKey(-1); $('apply').onclick(); assert($('done').textContent.includes('選んで')); $('done').textContent = '';

  /* 反映: the picture and the note next to the button change at once */
  $('label').value = ''; $('icon').value = ''; $('bg').value = '#000000'; $('lcolor').value = $('icolor').value = $('klcolor').value = $('kicolor').value = '#ffffff';
  page.pickKey(9); env.act.key = { action: next, errors: [] }; $('apply').onclick();
  await wait(5); assert.strictEqual(caption($('grid').kids[9]), 'Spotify: 次の曲'); assert($('done').textContent.includes('保存')); assert(!$('done').className.includes('err'));
  env.act.key = { errors: [{ f: '', msg: 'x' }] }; $('apply').onclick(); assert.strictEqual($('done').textContent, 'action: x'); assert($('done').className.includes('err'));
  $('kbg').value = '#000000'; $('krepeat').value = 'step'; $('klsize').value = 'small'; $('klpos').value = 'center'; $('kbar').value = 'horizontal'; $('klabel').value = $('kicon').value = '';
  page.pickKnob(6, { service: 'sp', items: [{ mode: 'pl', on: true, params: {} }] }); $('kapply').onclick();
  await wait(5); assert.strictEqual(caption($('kright').kids[2]), 'Spotify: プレイリスト'); assert($('kdone').textContent.includes('保存'));
  $('klabel').value = 'x'.repeat(48); $('kapply').onclick(); assert($('kdone').className.includes('err')); $('klabel').value = '';
  page.pickKnob(6, { service: 'sp', items: [{ mode: 'pl', on: false, params: {} }] }); $('kapply').onclick(); assert($('kdone').className.includes('err'));
  assert(/\.deck \.grid,\.kcol\{display:contents\}/.test(html), 'keys and knobs share the rows of one grid');
  assert(cut("$('pageName').onchange=", '\n').includes('drawGrid();drawKnobs();'), 'a new page name is on the keys that go there');

  /* the note goes away when something else is selected, and after 保存 */
  assert(cut("$('save').onclick=", "\n/* show cfg").includes("done('done','');done('kdone','')"));
  assert(cut('function fillKnob(){', 'function fillForm').includes("done('kdone','')") && cut('function fillForm(){', 'const BTN_PALETTE').includes("done('done','')"));
  console.log('test_preview: OK');
})().catch(e => { console.error(e); process.exit(1); });
