// The three screens, and the sections of 連携 and 本体の設定: every one opens and has something in it.
'use strict';
module.exports = (t, assert) => {
  t('screens and sections', async ui => {
    await ui.fresh(); await ui.shot('keys');
    for (const [tab, secs] of [['link', ['sp', 'pc', 'mqtt', 'api']], ['dev', ['dev', 'login', 'hist', 'bk', 'reset', 'scr', 'crash']]]) {
      await ui.click('[data-tab=' + tab + ']');
      for (const s of secs) { await ui.click('[data-sec=' + s + ']'); assert.deepStrictEqual(await ui.js('return [...document.querySelectorAll(".sec:not(#bkOut)")].filter(e=>e.offsetHeight).map(e=>e.id)'), ['sec-' + s]); assert(await ui.js('return document.querySelector("#sec-"+arguments[0]).textContent.length', s) > 20, s); await ui.shot('sec-' + s); }
    }
    assert.strictEqual(await ui.n('.sec[id=""]'), 0); await ui.click('[data-tab=cfg]'); assert(await ui.js('return document.querySelector("#mainCfg").offsetHeight') > 0);
  });
  t('nothing is wider than a phone', async ui => {
    await ui.fresh(undefined, { w: 500, h: 900 });   /* no browser window gets narrower than this */
    for (const tab of ['link', 'dev']) { await ui.click('[data-tab=' + tab + ']'); await ui.shot('narrow-' + tab); assert(await ui.js('return document.documentElement.scrollWidth<=innerWidth+1'), tab + ': ' + await ui.js('return document.documentElement.scrollWidth')); }
  });
};
