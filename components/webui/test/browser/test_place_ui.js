// REQ-0070: a function is dragged from the list onto a key or a knob; where dragging is hard (a phone), ＋ and the list do the same.
'use strict';
module.exports = (t, assert, wait) => {
  const K = i => '.deck [data-cell=k' + i + ']', N = i => '.deck [data-cell=n' + i + ']', F = id => '#fns [data-fn="' + id + '"]';
  const at = (ui, p, list, i) => ui.js('return (cfg.pages[arguments[0]][arguments[1]]||[]).find(x=>x.index===arguments[2])||null', p, list, i);
  const caption = (ui, c) => ui.text(c + ' .fn'), sp = op => ({ type: 'service', service: 'spotify', op });
  t('drag: list to an empty key, with the target marked on the way', async ui => {
    await ui.fresh(); await ui.drag(F('op:spotify:repeat'), K(7), true);
    assert.strictEqual(await ui.n('.deck .drop'), 1); assert.strictEqual(await ui.n('.ghost'), 1); await ui.shot('drag'); await ui.mouse([ui.up]);
    assert.deepStrictEqual((await at(ui, 0, 'keys', 7)).action, sp('repeat')); assert.strictEqual(await caption(ui, K(7)), 'リピート'); assert.strictEqual(await ui.n('.ghost,.drop,.no'), 0);
    assert.strictEqual(await ui.text('#chg'), '保存していない変更 1件'); assert.strictEqual(ui.dev.puts.length, 0, 'only 本体に保存 writes'); await ui.shot('placed');
  });
  t('drag: a function that is turned to a knob, one that is pressed to the press of a knob', async ui => {
    await ui.fresh(); await ui.click('#libKind button:nth-child(2)'); await ui.drag(F('dial:spotify:seek'), N(3)); assert.strictEqual((await at(ui, 0, 'knobs', 3)).dial.modes[0].mode, 'seek');
    await ui.click('#ins .hd button'); await ui.click('#libKind button:nth-child(1)'); await ui.drag(F('op:spotify:next'), N(3)); const k = await at(ui, 0, 'knobs', 3);
    assert.strictEqual(k.dial.modes[0].mode, 'seek'); assert.deepStrictEqual(k.press, sp('next')); await ui.shot('knob');
  });
  t('drag: turned does not go on a key', async ui => {
    await ui.fresh(); await ui.click('#libKind button:nth-child(2)'); await ui.drag(F('dial:spotify:volume'), K(7), true); assert.strictEqual(await ui.n('.deck .no'), 1); await ui.shot('drag-no'); await ui.mouse([ui.up]);
    assert.strictEqual(await at(ui, 0, 'keys', 7), null); assert(/ノブに/.test(await ui.text('#msg')));
  });
  t('drag: key to key swaps, to another page by resting on its name', async ui => {
    await ui.fresh(); await ui.drag(K(0), K(1)); assert.deepStrictEqual((await at(ui, 0, 'keys', 1)).action, sp('prev')); assert.deepStrictEqual((await at(ui, 0, 'keys', 0)).action, sp('play_pause'));
    await ui.drag(K(4), '.pgs [data-pg="1"]', true); await ui.until('.pgs [data-pg="1"][aria-pressed=true]'); const b = await ui.mid(K(5)); await ui.mouse([ui.move(b, 80), ui.up]);
    assert.strictEqual((await at(ui, 1, 'keys', 5)).label, 'Desk'); assert.strictEqual(await at(ui, 0, 'keys', 4), null);
  });
  t('drag: a set, and undo', async ui => {
    await ui.fresh(); await ui.click('.pgs [data-pg="1"]'); await ui.drag(F('set:music'), K(5)); assert.deepStrictEqual(await ui.js('return cfg.pages[1].keys.map(k=>k.index).sort((a,b)=>a-b)'), [0, 4, 5, 6, 7, 8]); await ui.shot('set');
    await ui.click('#undo'); assert.deepStrictEqual(await ui.js('return cfg.pages[1].keys.map(k=>k.index)'), [0]); assert.strictEqual(await ui.text('#chg'), '変更はありません');
  });
  t('all of Spotify together', async ui => {
    await ui.fresh(); await ui.click(K(0)); await ui.js('[...document.querySelectorAll("#ins button")].find(b=>b.textContent.includes("まとめて")).click()'); assert.strictEqual(await ui.n('.deck .grp'), 6);
    await ui.drag(K(0), K(8)); assert.deepStrictEqual(await ui.js('return [8,9,10,11,0,3].map(i=>{const k=cfg.pages[0].keys.find(x=>x.index===i);return k&&k.label||""})'), ['Prev', 'Play', 'Next', 'Shuffle', 'Music', 'Night']); await ui.shot('group');
  });
  t('click: a place, then a function; what is missing stops the save and is shown', async ui => {
    await ui.fresh(); await ui.click(K(9)); await ui.click(F('mqtt')); await ui.click('#save'); await wait(100); assert.strictEqual(ui.dev.puts.length, 0); assert(/3段目の2番.*宛先/.test(await ui.text('#msg'))); await ui.shot('missing'); assert.strictEqual(await ui.js('return document.activeElement.placeholder'), 'home/lamp', 'ready to type');
    await ui.keys([...'home/x'].flatMap(c => [{ type: 'keyDown', value: c }, { type: 'keyUp', value: c }])); await ui.click('#save'); await ui.until('#saveBar:not(.dirty)');
    assert.strictEqual(ui.dev.puts.length, 1); assert.strictEqual(ui.dev.puts[0].pages[0].keys.find(k => k.index === 9).action.topic, 'home/x');
  });
  t('a name of a page that is too long stops the save, and its field is open', async ui => {
    await ui.fresh(); await ui.js("edit(()=>{cfg.pages[1].name='リビングの照明とエアコン';});"); await ui.click('#save'); await wait(100); assert.strictEqual(ui.dev.puts.length, 0); assert(/名前が長すぎます/.test(await ui.text('#msg')));
    assert.deepStrictEqual(await ui.js('return [pg,document.activeElement.id,document.querySelector("#pageNameN").textContent]'), [1, 'pageName', '長すぎます (5 バイト減らしてください)']); await ui.shot('page-name');
  });
  t('while the settings are read again nothing can be changed, and nothing says that it was', async ui => {
    await ui.fresh(); await ui.click(K(5)); ui.dev.delay = 700; try {
      await ui.js('window.done=0;reloadCfg().then(()=>{showCfg();window.done=1;});'); await wait(150); assert.deepStrictEqual(await ui.js('return [cfg.unloaded,pick,document.querySelector("#ins").textContent]'), [true, null, '']);
      for (const f of ["put('op:spotify:next','k',5)", "moveTo({p:0,t:'k',i:0},'k',5)", "[...document.querySelectorAll('#pgs button')].find(b=>b.getAttribute('aria-label')==='ページを足す').click()"]) { await ui.js("msg('');" + f); assert(/変えられません/.test(await ui.text('#msg')), f); }
      for (let i = 0; !await ui.js('return window.done'); i++) { assert(i < 50); await wait(100); }
    } finally { ui.dev.delay = 0; }
    assert.deepStrictEqual(await ui.js('return [cfg.pages.length,dirty()]'), [2, false]);
  });
  t('one more function to turn to: what the settings of the knob had besides stays', async ui => {
    const c = require('./device.js').example(), k = c.pages[0].knobs[0]; Object.assign(k, { cw: { type: 'page', delta: 1 }, repeat: 'once' }); await ui.fresh(c); await ui.click('.deck [data-cell=n1]');
    await ui.js("openD.adv=true;drawIns();[...document.querySelectorAll('#ins label')].find(l=>l.textContent.trim()==='曲送り').querySelector('input').click();"); const now = await at(ui, 0, 'knobs', 1);
    assert.strictEqual(now.dial.modes.length, 2); assert.deepStrictEqual([now.cw, now.repeat], [k.cw, 'once']);
  });
  t('own pictures: never over another one of the same name; how many places use it', async ui => {
    /* a file that is made in the page: Safari on the CI machine may not read one that the driver chooses */
    const png = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';
    await ui.fresh();
    const add = async (cell, n) => { await ui.click(cell); await ui.js(`openD.look=true;drawIns();const t=new DataTransfer(),f=document.querySelector('#ins input[type=file]');
      t.items.add(new File([Uint8Array.from(atob(arguments[0]),c=>c.charCodeAt(0))],'logo.png',{type:'image/png'}));f.files=t.files;f.onchange();[...document.querySelectorAll('#ins button')].find(x=>x.textContent==='画像を足して使う').click();`, png);
      for (let i = 0; Object.keys(ui.dev.icons).length < n || !(await ui.js('return cur().icon||""')).includes('logo'); i++) { assert(i < 50, 'the picture is there: ' + await ui.text('#msg')); await wait(100); } };
    await add(K(4), 1); await add('.deck [data-cell=n4]', 2); await add(K(5), 3); assert.deepStrictEqual(Object.entries(ui.dev.icons).map(([n, b]) => [n, b.length]), [['logo.rgb565', 16200], ['logo-2.rgb565', 10800], ['logo-3.rgb565', 16200]]);
    assert.deepStrictEqual(await ui.js("return [getAt(page(),'k',4).icon,getAt(page(),'n',4).icon,getAt(page(),'k',5).icon]"), ['logo.rgb565', 'logo-2.rgb565', 'logo-3.rgb565']); await ui.shot('picture');
    await ui.js('window.confirm=t=>{window.__asked=t;return false;};'); await ui.click('[data-tab=dev]'); await ui.click('#iconList button'); assert(/1 か所で使っています/.test(await ui.js('return window.__asked')));
  });
  t('phone: ＋, then the function; nothing wider than the window', async ui => {
    await ui.fresh(undefined, { w: 500, h: 900 }); const wide = async w => assert(await ui.js('return document.documentElement.scrollWidth<=innerWidth+1'), w + ': ' + await ui.js('return document.documentElement.scrollWidth')); await wide('start'); await ui.shot('phone-1');
    await ui.click(K(7)); await ui.shot('phone-2'); await wide('list'); await ui.click(F('op:spotify:next')); assert.deepStrictEqual((await at(ui, 0, 'keys', 7)).action, sp('next')); await wide('settings'); await ui.shot('phone-3'); assert.strictEqual(await ui.js('return document.querySelector("#lib").offsetHeight'), 0);
  });
  t('phone: a finger that rests picks a key up, one that moves at once does not', async ui => {
    if (ui.name === 'safari') return;   /* the driver of Safari on a Mac has no finger: it sends a mouse */
    await ui.fresh(undefined, { w: 500, h: 900 }); let a = await ui.mid(K(5)); await ui.touch([ui.move(a), ui.down, ui.move([a[0], a[1] + 40], 60), ui.move([a[0], a[1] + 120], 60), ui.up]); await wait(300);
    assert.strictEqual(await at(ui, 0, 'keys', 9), null, 'moved at once'); a = await ui.mid(K(5)); const b = await ui.mid(K(9));
    await ui.touch([ui.move(a), ui.down, ui.pause(420), ui.move([a[0], a[1] + 40], 80), ui.move(b, 150), ui.pause(60), ui.up]); assert.strictEqual((await at(ui, 0, 'keys', 9)).label, 'Fan'); assert.strictEqual(await at(ui, 0, 'keys', 5), null);
  });
};
