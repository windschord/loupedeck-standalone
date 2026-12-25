// Tests for storageMsg() embedded in www/index.html (between the STORAGE-MSG markers): older, broken and too new settings must not be
// mixed up (REQ-0006, REQ-0038, REQ-0039). Usage: node test_storage_msg.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'www', 'index.html'), 'utf8');
const m = html.match(/\/\* ==STORAGE-MSG-BEGIN== \*\/([\s\S]*?)\/\* ==STORAGE-MSG-END== \*\//);
assert(m, 'pure block not found');
const { storageMsg: msg, nvsMsg, linkMsg, RESET_UNSAVED } = new Function(m[1] + '\nreturn {storageMsg,nvsMsg,linkMsg,RESET_UNSAVED};')();
const ok = { mounted: true, degraded: false, config_recovered: false, config_bad_saved: false, config_invalid_kept: false,
  config_newer_format: 0, config_converted_from: 0, config_convert_failed: false, migrated: false, note: '' };
const of = o => msg(Object.assign({}, ok, o));

assert.strictEqual(msg({}), null);
assert.strictEqual(of({}), null);
let r = of({ degraded: true, config_newer_format: 3, note: 'config.json: format 3 is newer' });
assert(r.bad && r.repeat && /新しい形式 \(形式 3\)/.test(r.text) && /壊れておらず/.test(r.text) && /config\.json\.format-3/.test(r.text) && !/\.bad/.test(r.text));
r = of({ degraded: true, config_recovered: true, config_bad_saved: true, note: 'config.json invalid: x' });
assert(r.bad && r.repeat && /壊れているか/.test(r.text) && /config\.json\.bad/.test(r.text) && /invalid: x/.test(r.text) && !/形式/.test(r.text));
r = of({ degraded: true, config_recovered: true, config_invalid_kept: true });
assert(r.bad && r.repeat && /退避を試し/.test(r.text) && !/\(\)/.test(r.text));
r = of({ config_converted_from: 1 });
assert(!r.bad && !r.repeat && /変換しました/.test(r.text) && /config\.json\.format-1/.test(r.text));
r = of({ config_converted_from: 1, config_convert_failed: true });
assert(r.bad && !r.repeat && /書き込めませんでした/.test(r.text));
r = of({ migrated: true });
assert(!r.bad && !r.repeat && /内蔵フラッシュ/.test(r.text));
assert(of({ config_recovered: true, config_bad_saved: true }).bad);     // after the save that replaced a broken file
// What the internal flash did not take (REQ-0037): said as long as it is so, and what happens at a restart
assert.strictEqual(nvsMsg(undefined), '');      // an answer without a login
assert.strictEqual(nvsMsg({ read_only: false, links_not_saved: false }), '');
assert(/保存できません/.test(nvsMsg({ read_only: true })) && !/\n/.test(nvsMsg({ read_only: true })));
assert(/再起動すると連携が切れる/.test(nvsMsg({ links_not_saved: true })) && !/パスワード/.test(nvsMsg({ links_not_saved: true })));
assert.strictEqual(nvsMsg({ read_only: true, links_not_saved: true }), nvsMsg({ read_only: true }) + '\n' + nvsMsg({ links_not_saved: true }));
assert.strictEqual(linkMsg({}), '');
assert.strictEqual(linkMsg({ linked: true, unlink_pending: false, not_saved: false }), '');
assert(/解除を本体に保存できていません/.test(linkMsg({ linked: true, unlink_pending: true })));
assert(/新しい連携情報/.test(linkMsg({ linked: true, not_saved: true })));
// ... on the page: the warning line follows every poll, the service card and the setup screen show theirs
const between = (a, b) => { const i = html.indexOf(a), j = html.indexOf(b, i); assert(i >= 0 && j > i, 'not found: ' + a); return html.slice(i, j); };
(async () => {
  const page = () => { const els = {}; return id => els[id] || (els[id] = { textContent: '', className: '', value: '', style: {}, append() {} }); };
  const pure = '/* ==STORAGE-MSG-BEGIN== */' + m[1];
  {
    const $ = page(); let nvs = { read_only: true, links_not_saved: false };
    const poll = new Function('$', 'api', 'locked', 'saves', 'checkAuth', 'showSaved', 'msg', 'hasSide', pure + between('const told={};', '/* ---- authentication:') + '\nreturn pollState;')(
      $, async () => ({ authenticated: true, ip: '', loupedeck: {}, storage: ok, nvs }), false, 0, () => {}, () => {}, () => {}, true);
    await poll(); assert(/保存できません/.test($('nvsWarn').textContent));
    nvs = { read_only: false, links_not_saved: false };
    await poll(); assert.strictEqual($('nvsWarn').textContent, '');
  }
  for (const [st, want] of [[{ state: 'unset', reset_unsaved: true }, RESET_UNSAVED], [{ state: 'unset', reset_unsaved: false }, ''], [{ state: 'set' }, '']]) {
    const $ = page(); $('authWarn').textContent = 'old';
    const check = new Function('$', 'fetch', 'document', 'clearSensitive', 'PW_RULE', 'ldHeaders', 'startApp', pure + 'let authMode,locked;' + between('function showAuth(', "$('authGo').onclick=") + '\nreturn checkAuth;')(
      $, async () => ({ json: async () => st }), { body: { classList: { add() {}, remove() {} } } }, () => {}, '', () => ({}), () => {});
    await check(); assert.strictEqual($('authWarn').textContent, want);
  }
  {
    const box = { querySelectorAll: () => [], replaceChildren() {}, append(...k) { this.kids = k; } };
    const el = () => ({ style: {}, dataset: {}, kids: [], append(...k) { this.kids.push(...k); } });
    const load = new Function('$', 'document', 'SVC', 'svcLoad', pure + between('async function spLoad()', '/* ---- scripts tab ---- */') + '\nreturn spLoad;')(
      () => box, { createElement: el }, [{ id: 's', name: 'S', auth: 'x', ops: [], status: { linked: true, not_saved: true } }], async () => {});
    await load(); assert(box.kids[0].kids.some(k => k.textContent === linkMsg({ not_saved: true }) && k.className === 'err'));
  }
  console.log('test_storage_msg: OK');
})().catch(e => { console.error(e); process.exit(1); });
