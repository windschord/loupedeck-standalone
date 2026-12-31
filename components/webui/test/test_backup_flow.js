// Tests for the backup tab of www/index.html (bkBackup and bkApply, docs/BACKUP.md): what is asked before a backup that does not hold the
// settings of the SD card, and in which order a restore writes. No DOM library: small stand-ins. Usage: node test_backup_flow.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'www', 'index.html'), 'utf8');
const between = (a, b) => { const i = html.indexOf(a), j = html.indexOf(b, i); assert(i >= 0 && j > i, 'not found: ' + a); return html.slice(i, j); };
const src = between('/* ==API-ERR-BEGIN==', '/* ==API-ERR-END== */') + between('/* ==BACKUP-PURE-BEGIN== */', '/* ==BACKUP-PURE-END== */') + between('/* ---- バックアップ / 復元', "$('bkReset').onclick=");

// answers: url -> value, Error, a promise of one, or missing (then {}). confirms: what the user answers, one after the other.
function page({ answers = {}, confirms = [] }) {
  const els = {}, calls = [], asked = [], files = [];
  const el = () => ({ value: '', textContent: '', innerHTML: '', className: '', disabled: false, checked: false, style: {}, kids: [],
    append() {}, appendChild(k) { this.kids.push(k); }, click() {}, remove() {} });
  const $ = id => els[id] || (els[id] = el());
  const api = async (url, opt = {}) => {
    calls.push((opt.method || 'GET') + ' ' + url);
    let a = await answers[(opt.method || 'GET') + ' ' + url];
    if (a instanceof Turns) a = a.shift();
    if (a instanceof Error) throw a;
    return a === undefined ? {} : a;
  };
  const document = { createElement: el, body: el() };
  const env = { $, api, document, confirm: q => { asked.push(q); return confirms.shift(); }, setTimeout: () => 0, ldHeaders: () => ({}), checkAuth() {},
    fetch: async () => ({ ok: true, text: async () => '', arrayBuffer: async () => new ArrayBuffer(0) }),
    URL: { createObjectURL: b => { files.push(b); return 'blob:'; }, revokeObjectURL() {} }, Blob: function (parts) { this.text = parts.join(''); },
    NO_HIST: '', reloadCfg: async () => {}, iconCache: {}, sideCache: {}, svcLoad: async () => {}, loadIcons: async () => {}, showCfg() {}, afterSave() {},
    cfg: {}, pg: 0 };
  const names = Object.keys(env);
  const f = new Function(...names, src + '\nreturn {bkBackup,bkApply,bkParse,set:r=>{bkState=r;}};')(...names.map(k => env[k]));
  return { ...f, $, calls, asked, files, writes: () => calls.filter(c => !c.startsWith('GET ')) };
}
class Turns extends Array {}     // one answer after the other
const tests = [], t = (name, fn) => tests.push([name, fn]);

const LISTS = { 'GET /api/icons': [], 'GET /api/scripts': [] };
const SAVED = { mounted: true, degraded: false, note: '', data_id: 5 };
const state = o => ({ ...LISTS, 'GET /api/config': { pages: [{ name: 'X' }] }, 'GET /api/state': { storage: { ...SAVED, ...o } } });
t('backup: nothing is asked while the settings of the card are in use', async () => {
  const p = page({ answers: state({ config_converted_from: 1, config_convert_failed: true }) });      // converted settings, only not stored
  await p.bkBackup();
  assert.strictEqual(p.asked.length, 0);
  assert.strictEqual(p.files.length, 1);
  assert(/保存しました/.test(p.$('bkMsg').textContent) && !/初期設定/.test(p.$('bkMsg').textContent));
  assert.strictEqual(p.$('bkMsg').className, 'hint');
});
for (const [name, o] of [['broken', { config_recovered: true }], ['still in the flash', { migrate_failed: true }]]) {
  t('backup with settings that are ' + name + ': asked first, no file without a yes', async () => {
    const p = page({ answers: state({ degraded: true, ...o }), confirms: [false] });
    await p.bkBackup();
    assert(p.asked.length === 1 && /初期設定/.test(p.asked[0]) && /入りません/.test(p.asked[0]));
    assert.strictEqual(/内蔵フラッシュに残っている/.test(p.asked[0]), !!o.migrate_failed);
    assert.strictEqual(/loupedeck フォルダを PC に写して/.test(p.asked[0]), !o.migrate_failed);     // it does not hold them yet
    assert.strictEqual(p.files.length, 0);
    assert.strictEqual(p.$('bkBackup').disabled, false);
    assert(!/保存しました/.test(p.$('bkMsg').textContent));
  });
  t('backup with settings that are ' + name + ': after a yes the result says what is missing', async () => {
    const p = page({ answers: state({ degraded: true, ...o }), confirms: [true] });
    await p.bkBackup();
    assert.strictEqual(p.files.length, 1);
    assert(/保存しました/.test(p.$('bkMsg').textContent) && /に残っている設定は入りません/.test(p.$('bkMsg').textContent));
    assert.strictEqual(p.$('bkMsg').className, 'err');
  });
}
t('backup: without the state it is not known what the file would hold: no file', async () => {
  for (const s of [new Error('gone'), {}, { storage: null }, { storage: {} }, { storage: { degraded: 'false' } }, { storage: { ...SAVED, data_id: undefined } }]) {
    const p = page({ answers: { ...state({}), 'GET /api/state': s }, confirms: [true] });
    await p.bkBackup();
    assert.strictEqual(p.files.length, 0);
    assert(/失敗/.test(p.$('bkMsg').textContent));
    assert.strictEqual(p.$('bkBackup').disabled, false);
  }
});

t('backup: the card was erased (or the device restarted) while it was read: no file, and it is said', async () => {
  const st = id => ({ storage: { ...SAVED, data_id: id } });
  for (const [last, ok] of [[st(5), true], [st(6), false], [{}, false], [{ storage: {} }, false], [new Error('gone'), false]]) {
    const p = page({ answers: { ...state({}), 'GET /api/state': Turns.of(st(5), last) } });
    await p.bkBackup();
    assert.strictEqual(p.files.length, ok ? 1 : 0);
    assert.strictEqual(/保存しました/.test(p.$('bkMsg').textContent), ok);
    if (last.storage && last.storage.data_id === 6) assert(/失敗.*全消去されたか、本体が再起動しました。.*保存していません。もう一度バックアップして/.test(p.$('bkMsg').textContent));
    assert(p.calls.indexOf('GET /api/icons') < p.calls.lastIndexOf('GET /api/state') && p.calls.at(-1) === 'GET /api/state');    // compared after everything was read
    assert.strictEqual(p.$('bkBackup').disabled, false);
  }
});

const FILE = JSON.stringify({ format: 'loupedeck-standalone-backup', version: 1, config: { pages: [{ name: 'Home' }] },
  scripts: [{ name: 'main.be', text: 'x' }, { name: 'Lib.be', text: 'y' }], icons: [{ name: 'a.rgb565', data: Buffer.alloc(16200).toString('base64') }],
  secrets: { encrypted: false, services: { spotify: { client_id: 'abcdefgh12', refresh_token: 'r' } } } });
const DEVICE = { 'GET /api/icons': [{ name: 'old.rgb565' }], 'GET /api/scripts': [{ name: 'lib.be' }, { name: 'gone.be' }],
  'POST /api/backup/secrets/import': { results: [] } };
const CHECKS = ['POST /api/config/validate', 'POST /api/backup/secrets/import'];    // dry runs
const restore = async (answers, confirms) => {
  const p = page({ answers: { ...DEVICE, ...answers }, confirms });
  const r = p.bkParse(FILE);
  assert(r.ok, r.errs.join('|'));
  p.set(r);
  p.$('bkImpSec').checked = p.$('bkImpReload').checked = true;
  await p.bkApply();
  return p;
};
t('restore: a config that cannot be replaced is found out before anything is written or deleted', async () => {
  const p = await restore({ 'POST /api/config/prepare': Object.assign(new Error('config.json (format 3) could not be copied'), { status: 409 }) }, [true]);
  assert.deepStrictEqual(p.writes(), [...CHECKS, 'POST /api/config/prepare']);
  assert(/置き換えられないため、復元をやめました/.test(p.$('bkMsg').textContent) && /could not be copied/.test(p.$('bkMsg').textContent));
  assert.strictEqual(p.$('bkApply').disabled, false);
});
t('restore: no answer to that question is not a no, but nothing is written either', async () => {
  const p = await restore({ 'POST /api/config/prepare': new Error('Failed to fetch') }, [true]);
  assert.deepStrictEqual(p.writes(), [...CHECKS, 'POST /api/config/prepare']);
  assert(/確かめられないため、復元をやめました/.test(p.$('bkMsg').textContent));
});
t('restore: only a refused config is called wrong', async () => {
  for (const [status, text] of [[400, /不正が見つかりました/], [503, /検査できませんでした/]]) {
    const p = await restore({ 'POST /api/config/validate': Object.assign(new Error('x'), { status }) }, []);
    assert.deepStrictEqual(p.writes(), CHECKS.slice(0, 1));
    assert(text.test(p.$('bkMsg').textContent) && /何も変更していません/.test(p.$('bkMsg').textContent));
  }
});
t('restore: nothing is prepared without a yes', async () => {
  const p = await restore({}, [false]);
  assert.deepStrictEqual(p.writes(), CHECKS);
});
// A newer firmware can have changed more than the page knows: the number of the settings goes first (REQ-0052)
t('restore: a file with settings of a newer format says what to do, whatever else looks wrong in it', async () => {
  const newer = Object.assign(new Error('NEWER'), { status: 400, newer: true }), other = Object.assign(new Error('x'), { status: 400, newer: false });
  const wrong = config => JSON.stringify({ format: 'loupedeck-standalone-backup', version: 1, config });
  const choose = async (text, answer) => {
    const p = page({ answers: { 'POST /api/config/validate': answer } });
    p.$('bkFile').files = [{ name: 'b.json', size: text.length, text: async () => text }];
    await p.$('bkFile').onchange();
    return p;
  };
  const says = p => p.$('bkImpErr').textContent;
  let p = await choose(wrong({ format: 3, screens: [] }), newer);
  assert(/本体は何も変更していません\):\nNEWER$/.test(says(p)), says(p));
  assert.deepStrictEqual(p.writes(), ['POST /api/config/validate']);
  for (const [c, answer] of [[{ format: 3, screens: [] }, other], [{ format: 1 }, newer], [{ format: 'x' }, newer], [{}, newer], [null, newer]]) {
    p = await choose(wrong(c), answer);
    assert(/pages 配列がありません/.test(says(p)) && !/NEWER/.test(says(p)), JSON.stringify(c));
  }
  let answer;                           // another file is chosen before the answer comes
  p = page({ answers: { 'POST /api/config/validate': new Promise(r => { answer = r; }) } });
  const [a, b] = [wrong({ format: 3 }), FILE].map(text => ({ name: 'b.json', size: text.length, text: async () => text }));
  p.$('bkFile').files = [a];
  const first = p.$('bkFile').onchange();
  p.$('bkFile').files = [b];
  await p.$('bkFile').onchange();
  assert.strictEqual(p.calls.length, 1);
  answer(newer);
  await first;
  assert(!says(p) && p.$('bkImpOpt').style.display === '', says(p));
  p = await choose('not json', newer);
  assert(/JSON として読めません/.test(says(p)) && !p.calls.length);
  p = await choose(FILE, newer);        // a file that looks right is asked about when it is applied
  assert(!says(p) && !p.calls.length);
});
t('restore: the order', async () => {
  const p = await restore({}, [true]);
  assert.deepStrictEqual(p.writes(), [...CHECKS, 'POST /api/config/prepare', 'DELETE /api/scripts/lib.be', 'POST /api/icons/a.rgb565', 'PUT /api/scripts/main.be',
    'PUT /api/scripts/Lib.be', 'POST /api/backup/secrets/import', 'PUT /api/config', 'DELETE /api/scripts/gone.be', 'DELETE /api/icons/old.rgb565', 'POST /api/scripts/reload']);
  assert.strictEqual(p.$('bkMsg').textContent, '復元が完了しました');
});

(async () => {
  for (const [name, fn] of tests) { try { await fn(); } catch (e) { e.message = name + ': ' + e.message; throw e; } }
  console.log('test_backup_flow: ' + tests.length + ' tests OK');
})().catch(e => { console.error(e); process.exit(1); });
