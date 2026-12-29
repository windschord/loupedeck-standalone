// Tests for the pure backup-file functions embedded in www/index.html (between the BACKUP-PURE markers): base64, file name, passphrase
// rule, building a backup file and validating one before anything is written. Usage: node test_backup_ui.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'www', 'index.html'), 'utf8');
const m = html.match(/\/\* ==BACKUP-PURE-BEGIN== \*\/([\s\S]*?)\/\* ==BACKUP-PURE-END== \*\//);
assert(m, 'pure block not found');
const src = f => fs.readFileSync(path.join(__dirname, '..', '..', f), 'utf8');
const between = (a, b) => { const i = html.indexOf(a), j = html.indexOf(b, i); assert(i >= 0 && j > i, 'not found: ' + a); return html.slice(i, j); };
const ERR = between('/* ==API-ERR-BEGIN==', 'const NAME_CLASH=');
const F = new Function(ERR + m[1] + '\nreturn {newerMsg,bkB64enc,bkB64dec,bkFileName,bkCheckPassphrase,bkBuild,bkParse,bkPlan,BK_FORMAT,BK_VERSION};')();
let n = 0; const t = (name, fn) => { fn(); n++; };

const key = new Uint8Array(16200).map((_, i) => i * 7), side = new Uint8Array(10800).map((_, i) => i * 3);
const good = () => F.bkBuild({
  config: { brightness: 6, pages: [{ name: 'Home', keys: [] }, { name: 'B' }] },
  scripts: [{ name: 'main.be', text: 'print("日本語 ✓")\n' }, { name: 'a-b_1.be', text: '' }],
  icons: [{ name: 'k.rgb565', bytes: key }, { name: 's.rgb565', bytes: side }],
  secrets: null, now: new Date('2026-12-19T01:02:03Z') });
const rtp = o => F.bkParse(JSON.stringify(o));

t('base64 round trip incl. big and all byte values', () => {
  const all = Uint8Array.from({ length: 256 }, (_, i) => i);
  assert.deepStrictEqual(Array.from(F.bkB64dec(F.bkB64enc(all))), Array.from(all));
  const big = new Uint8Array(200000).map((_, i) => (i * 31) & 255);
  assert.strictEqual(F.bkB64enc(big), Buffer.from(big).toString('base64'));
  assert.deepStrictEqual(Array.from(F.bkB64dec(F.bkB64enc(big))), Array.from(big));
  assert.strictEqual(F.bkB64enc(new Uint8Array(0)), '');
  assert.strictEqual(F.bkB64dec('').length, 0);
});
t('base64 strict decode', () => {
  for (const bad of ['Zm9', 'Zm 9', 'Zm9v\n', 'Zm-_', 'Zg==Zg==', 'Z===', 5, null, undefined, 'Zm9v=']) assert.strictEqual(F.bkB64dec(bad), null, String(bad));
});
t('file name from a local date', () => {
  assert.strictEqual(F.bkFileName(new Date(2026, 0, 2, 3, 4, 5)), 'loupedeck-backup-20260102-030405.json');
  assert.strictEqual(F.bkFileName(new Date(2026, 11, 19, 13, 14, 15)), 'loupedeck-backup-20261219-131415.json');
});
t('passphrase rule mirrors the firmware', () => {
  assert.strictEqual(F.bkCheckPassphrase('12345678', '12345678'), '');
  assert(F.bkCheckPassphrase('1234567', '1234567'));
  assert.strictEqual(F.bkCheckPassphrase('a'.repeat(128), 'a'.repeat(128)), '');
  assert(F.bkCheckPassphrase('a'.repeat(129), 'a'.repeat(129)));
  assert(F.bkCheckPassphrase('あい', 'あい'), '2 chars = 6 bytes: too short');
  assert.strictEqual(F.bkCheckPassphrase('あいう', 'あいう'), '', '3 chars = 9 bytes');
  assert(F.bkCheckPassphrase('abcd\x01efgh', 'abcd\x01efgh'));
  assert(F.bkCheckPassphrase('abcdefgh\x7f', 'abcdefgh\x7f'));
  assert(F.bkCheckPassphrase('abcdefgh', 'abcdefgH'), 'mismatch');
  assert.strictEqual(F.bkCheckPassphrase('has blank 1', 'has blank 1'), '');
});
t('build -> parse round trip', () => {
  const b = good();
  assert.strictEqual(b.format, F.BK_FORMAT); assert.strictEqual(b.version, 1); assert.strictEqual(b.created, '2026-12-19T01:02:03.000Z');
  assert.strictEqual(b.secrets, undefined, 'no secrets key unless asked');
  assert.deepStrictEqual(b.icons.map(i => i.size), [16200, 10800]);
  const r = rtp(b);
  assert(r.ok, r.errs.join('|'));
  assert.deepStrictEqual(r.summary, { created: '2026-12-19T01:02:03.000Z', pages: 2, scripts: 2, icons: 2, secrets: 'none', services: [] });
  assert.deepStrictEqual(Array.from(r.iconBytes[0].bytes), Array.from(key)); assert.deepStrictEqual(Array.from(r.iconBytes[1].bytes), Array.from(side));
  assert.strictEqual(r.bundle.scripts[0].text, 'print("日本語 ✓")\n');
});
t('secrets: plain / encrypted / absent', () => {
  const b = good(); b.secrets = { encrypted: false, services: { spotify: { client_id: 'abcdefgh12', refresh_token: 'x' }, other_1: { client_id: 'abcdefgh12' } } };
  let r = rtp(b); assert(r.ok); assert.strictEqual(r.summary.secrets, 'plain'); assert.deepStrictEqual(r.summary.services, ['spotify', 'other_1']);
  b.secrets = { encrypted: true, alg: 'PBKDF2-HMAC-SHA256+AES-256-GCM', iter: 100000, salt: 'AAAA', iv: 'AAAA', ct: 'AAAA', tag: 'AAAA' };
  r = rtp(b); assert(r.ok); assert.strictEqual(r.summary.secrets, 'encrypted');
  b.secrets = null; r = rtp(b); assert(r.ok); assert.strictEqual(r.summary.secrets, 'none');
  for (const bad of [5, [], {}, { encrypted: 'yes' }, { encrypted: true }, { encrypted: true, alg: 'a', iter: '1', salt: 'a', iv: 'a', ct: 'a', tag: 'a' },
    { encrypted: true, alg: 'a', iter: 1, salt: 'a', iv: 'a', ct: 'a' }, { encrypted: false }, { encrypted: false, services: [] },
    { encrypted: false, services: { Spotify: { client_id: 'x' } } }, { encrypted: false, services: { spotify: { client_id: 5 } } },
    { encrypted: false, services: { spotify: { client_id: 'a', refresh_token: 5 } } }, { encrypted: false, services: { spotify: 'x' } }]) {
    const c = good(); c.secrets = bad; assert(!rtp(c).ok, JSON.stringify(bad));
  }
});
t('whole-file rejections (nothing is written for any of them)', () => {
  assert(!F.bkParse('not json').ok && F.bkParse('not json').errs[0].includes('JSON'));
  assert(!F.bkParse('').ok); assert(!F.bkParse('[]').ok); assert(!F.bkParse('null').ok); assert(!F.bkParse('{}').ok);
  assert(!rtp({ ...good(), format: 'other' }).ok);
  assert(!rtp({ ...good(), version: 0 }).ok); assert(!rtp({ ...good(), version: 1.5 }).ok); assert(!rtp({ ...good(), version: '1' }).ok);
  const v2 = rtp({ ...good(), version: 2 }); assert(!v2.ok && v2.errs[0].includes('新しい形式') && v2.errs[0].endsWith('ファームウェアを新しくしてから読み込み直してください'));
  assert(!rtp({ ...good(), config: null }).ok); assert(!rtp({ ...good(), config: [] }).ok); assert(!rtp({ ...good(), config: {} }).ok); assert(!rtp({ ...good(), config: { pages: {} } }).ok);
});
t('scripts are checked', () => {
  const bad = x => { const b = good(); b.scripts = x; const r = rtp(b); assert(!r.ok, JSON.stringify(x).slice(0, 80)); return r; };
  bad('x'); bad([null]); bad([{ name: 'a.txt', text: '' }]); bad([{ name: '../x.be', text: '' }]); bad([{ name: '.be', text: '' }]);
  bad([{ name: 'a'.repeat(33) + '.be', text: '' }]); bad([{ name: 'a b.be', text: '' }]); bad([{ name: 'a.be', text: 5 }]); bad([{ name: 'a.be' }]);
  bad([{ name: 'a.be', text: '' }, { name: 'a.be', text: 'x' }]);
  bad([{ name: 'a.be', text: 'x'.repeat(32769) }]);
  bad([{ name: 'a.be', text: 'あ'.repeat(10923) }]);   // 32769 bytes of UTF-8
  for (const ok of [[{ name: 'a'.repeat(32) + '.be', text: '' }], [{ name: 'a.be', text: 'x'.repeat(32768) }], [{ name: 'a.be', text: 'あ'.repeat(10922) }], []]) {
    const b = good(); b.scripts = ok; assert(rtp(b).ok, JSON.stringify(ok).slice(0, 60));
  }
  const b = good(); delete b.scripts; assert(rtp(b).ok && rtp(b).summary.scripts === 0, 'scripts may be absent');
});
t('icons are checked', () => {
  const bad = x => { const b = good(); b.icons = x; assert(!rtp(b).ok, JSON.stringify(x).slice(0, 80)); };
  const d = F.bkB64enc(key);
  bad('x'); bad([null]); bad([{ name: 'a.png', data: d }]); bad([{ name: 'a b.rgb565', data: d }]); bad([{ name: 'a'.repeat(33) + '.rgb565', data: d }]);
  bad([{ name: 'a.rgb565', data: '!!!' }]); bad([{ name: 'a.rgb565' }]); bad([{ name: 'a.rgb565', data: F.bkB64enc(new Uint8Array(100)) }]);
  bad([{ name: 'a.rgb565', data: d, size: 10800 }]); bad([{ name: 'a.rgb565', data: d }, { name: 'a.rgb565', data: d }]);
  bad([{ name: 'a.rgb565', data: F.bkB64enc(new Uint8Array(16201)) }]);
  const b = good(); b.icons = [{ name: 'a.rgb565', data: d }]; assert(rtp(b).ok, 'size field is optional');
  const c = good(); delete c.icons; assert(rtp(c).ok);
});
t('many errors are capped, ok results carry no errors', () => {
  const b = good(); b.scripts = Array.from({ length: 50 }, () => ({ name: 'x', text: '' }));
  const r = rtp(b); assert(!r.ok && r.errs.length === 12);
  const b2 = good(); b2.scripts = Array.from({ length: 301 }, (_, i) => ({ name: 's' + i + '.be', text: '' })); assert(!rtp(b2).ok, 'item cap');
  assert.deepStrictEqual(rtp(good()).errs, []);
});
t('unknown top-level keys are ignored (forward compatible)', () => {
  const b = good(); b.future = { a: 1 }; b.app = 'x'; assert(rtp(b).ok);
});
t('import plan: writes = bundle items, deletes = device items not in the bundle', () => {
  const b = good();   // scripts main.be, a-b_1.be; icons k.rgb565, s.rgb565
  let p = F.bkPlan(b, ['main.be', 'old.be', 'zz.be'], ['k.rgb565', 'gone.rgb565', 'aa.rgb565']);
  assert.deepStrictEqual(p.writeScripts, ['main.be', 'a-b_1.be']); assert.deepStrictEqual(p.writeIcons, ['k.rgb565', 's.rgb565']);
  assert.deepStrictEqual(p.delScripts, ['old.be', 'zz.be']); assert.deepStrictEqual(p.delIcons, ['aa.rgb565', 'gone.rgb565']);
  p = F.bkPlan(b, ['main.be', 'a-b_1.be'], ['k.rgb565', 's.rgb565']); assert.deepStrictEqual([p.delScripts, p.delIcons], [[], []]);
  p = F.bkPlan(b, null, null); assert.deepStrictEqual([p.delScripts, p.delIcons], [[], []], 'unknown device list: delete nothing');
  const e = good(); delete e.scripts; delete e.icons;   // bundle without scripts/icons wipes the device's
  p = F.bkPlan(e, ['x.be'], ['y.rgb565']); assert.deepStrictEqual(p, { writeIcons: [], writeScripts: [], delScripts: ['x.be'], delIcons: ['y.rgb565'], caseScripts: [], caseIcons: [] });
  p = F.bkPlan(b, [], []); assert.deepStrictEqual([p.delScripts, p.delIcons], [[], []]);
});
t('import plan: names that differ only in upper/lower case are deleted before the write, never after it', () => {
  const b = good();
  let p = F.bkPlan(b, ['Main.be', 'old.be'], ['K.rgb565', 'gone.rgb565']);
  assert.deepStrictEqual([p.caseScripts, p.delScripts, p.caseIcons, p.delIcons], [['Main.be'], ['old.be'], ['K.rgb565'], ['gone.rgb565']]);
  p = F.bkPlan(b, ['main.be'], null); assert.deepStrictEqual([p.caseScripts, p.caseIcons], [[], []]);
});
t('config of the SD card firmware ("saved_at", "history") survives the round trip', () => {
  const o = good(); Object.assign(o.config, { history: 5, saved_at: 1766366000 });
  const r = rtp(o); assert(r.ok, r.errs.join()); assert.deepStrictEqual(r.bundle.config, o.config);
});
// Settings of a newer format (REQ-0052): the refusal of the firmware reaches the user as what to do, and nothing is written
(async () => {
  const text = /SET_ERR\("(format %d is newer than this firmware[^"]*)", had, current\)/.exec(src('config/config_format.c'));
  assert(text, 'the refusal in config_format.c');
  const error = text[1].replace('%d', '3').replace('%d', '1'), says = /より新しい形式 \(番号 3\) の設定です。ファームウェアを新しくしてから読み込み直してください/;
  assert(says.test(F.newerMsg(error)));
  for (const x of ['config larger than 32768 bytes', 'my format 3 is newer than this firmware', undefined, null, 5]) assert.strictEqual(F.newerMsg(x), '');
  const calls = [], notes = [], $ = () => ({ checked: false, value: '' });
  const make = (status, body) => new Function('fetch', 'ldHeaders', 'checkAuth', '$', 'bkNote', 'bkLogClear', ERR + between('const NAME_CLASH=', '/* ==ICON-PURE-BEGIN==') +
    'let bkBusy=false;const bkHold=b=>{bkBusy=b;};let bkState={summary:{secrets:"none"},bundle:{config:{}}};' + between('const bkJson=', '\n') + between('async function bkApply()', "$('bkApply').onclick") + '\nreturn {api,bkApply};')(
    async (url, opt) => { calls.push((opt.method || 'GET') + ' ' + url); return { ok: false, status, text: async () => JSON.stringify(body) }; }, () => ({}), () => {}, $, (x, bad) => notes.push([x, bad]), () => {});
  await assert.rejects(make(400, { error }).api('/api/config/history/9/restore', { method: 'POST' }), e => says.test(e.message) && e.newer === true && e.status === 400);
  await assert.rejects(make(400, { error: 'x' }).api('/a'), e => e.message === 'x' && e.newer === false);
  await assert.rejects(make(500, '').api('/a'), e => e.message === '500' && !e.newer);
  calls.length = 0;
  await make(400, { error }).bkApply();
  assert.deepStrictEqual(calls, ['POST /api/config/validate']);
  assert(says.test(notes[notes.length - 1][0]) && /本体は何も変更していません/.test(notes[notes.length - 1][0]) && !/不正/.test(notes[notes.length - 1][0]) && notes[notes.length - 1][1]);
  await make(400, { error: 'x' }).bkApply();
  assert(/不正が見つかりました.*: x$/.test(notes[notes.length - 1][0]));
  console.log('test_backup_ui: ' + (n + 1) + ' groups OK');
})().catch(e => { console.error(e); process.exit(1); });
