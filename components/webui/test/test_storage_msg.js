// Tests for storageMsg() embedded in www/index.html (between the STORAGE-MSG markers): older and broken settings must not be
// mixed up (REQ-0006, REQ-0038). Usage: node test_storage_msg.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'www', 'index.html'), 'utf8');
const m = html.match(/\/\* ==STORAGE-MSG-BEGIN== \*\/([\s\S]*?)\/\* ==STORAGE-MSG-END== \*\//);
assert(m, 'pure block not found');
const { storageMsg: msg, nvsMsg, linkMsg } = new Function(m[1] + '\nreturn {storageMsg,nvsMsg,linkMsg};')();
const ok = { mounted: true, degraded: false, config_recovered: false, config_bad_saved: false, config_invalid_kept: false,
  config_converted_from: 0, config_convert_failed: false, migrated: false, note: '' };
const of = o => msg(Object.assign({}, ok, o));

assert.strictEqual(msg({}), null);
assert.strictEqual(of({}), null);
let r = of({ degraded: true, config_recovered: true, config_bad_saved: true, note: 'config.json invalid: x' });
assert(r.bad && r.repeat && /壊れているか/.test(r.text) && /config\.json\.bad/.test(r.text) && /invalid: x/.test(r.text) && !/形式/.test(r.text));
r = of({ degraded: true, config_recovered: true, config_invalid_kept: true });
assert(r.bad && r.repeat && /退避を試し/.test(r.text) && !/\(\)/.test(r.text));
r = of({ config_converted_from: 1 });
assert(!r.bad && !r.repeat && /変換しました/.test(r.text) && /config\.json\.format-1/.test(r.text));
r = of({ config_converted_from: 1, config_convert_failed: true });
assert(r.bad && !r.repeat && /書き込めませんでした/.test(r.text) && /残っていて/.test(r.text) && !/変わって/.test(r.text));
r = of({ migrated: true });
assert(!r.bad && !r.repeat && /内蔵フラッシュ/.test(r.text));
assert(of({ config_recovered: true, config_bad_saved: true }).bad);     // after the save that replaced a broken file
// What the internal flash did not take (REQ-0055): said as long as it is so, with what to do, and what a restart would undo
assert.strictEqual(nvsMsg(undefined), '');      // an answer without a login
assert.strictEqual(nvsMsg({ read_only: false, links_not_saved: false }), '');
assert(/変更は保存できず.*今の登録はそのまま使えます。再起動すると/.test(nvsMsg({ read_only: true })) && !/\n/.test(nvsMsg({ read_only: true })));
assert(/再起動すると連携が切れる/.test(nvsMsg({ links_not_saved: true })) && !/パスワード/.test(nvsMsg({ links_not_saved: true })));
assert.strictEqual(nvsMsg({ read_only: true, links_not_saved: true }), nvsMsg({ read_only: true }) + '\n' + nvsMsg({ links_not_saved: true }));
assert(/API の認証/.test(nvsMsg({ api_auth_not_saved: true })) && /オフに戻り/.test(nvsMsg({ api_auth_not_saved: true })));
assert.strictEqual(linkMsg({}), '');
assert.strictEqual(linkMsg({ linked: true, unlink_pending: false, not_saved: false }), '');
assert(/解除を本体に保存できていません。再起動すると連携が戻る/.test(linkMsg({ linked: true, unlink_pending: true })));
assert(/新しい連携情報を本体に保存できていません。.*再起動の後に/.test(linkMsg({ linked: true, not_saved: true })));
// ... under the names that the firmware sends
const src = f => fs.readFileSync(path.join(__dirname, '..', '..', f), 'utf8');
for (const k of ['nvs', 'read_only', 'links_not_saved', 'api_auth_not_saved']) assert(src('webui/webui.c').includes('ToObject(' + (k === 'nvs' ? 'j' : 'nv') + ', "' + k + '"'), k);
assert(/"api_auth_not_saved", auth_service_ops_unsaved\(\)/.test(src('webui/webui.c')) && /"read_only", nvs_keep_read_only\(\)/.test(src('webui/webui.c')));
for (const k of ['unlink_pending', 'not_saved']) assert(src('services/services.c').includes('ToObject(o, "' + k + '"'), k);
// ... and what was refused says that it was not saved, and what to do next, in the same words everywhere
const advice = src('nvskeep/include/nvs_keep.h').match(/#define NVS_KEEP_ADVICE "(.*)"/)[1];
assert.strictEqual(advice, '再起動で直らなければ、ファームウェアを書き直してください。');
const refused = f => [...src(f).matchAll(/"([^"\n]*保存できませんでした[^"\n]*。)" NVS_KEEP_ADVICE/g)].map(x => x[1]);
assert.deepStrictEqual(refused('webui/webui.c'), ['パスワードを保存できませんでした。', 'API の認証の変更を保存できませんでした。',
  'API トークンを保存できませんでした。', 'API トークンの無効化を保存できませんでした。']);
assert.deepStrictEqual(refused('services/services.c'), ['連携を保存できませんでした。', 'Client ID を保存できませんでした。',
  '連携情報を保存できませんでした。', '連携情報を保存できませんでした (Client ID だけ復元しました。連携は「連携」タブでやり直してください)。']);
assert.deepStrictEqual(refused('script/script_task.c'), ['セーフモードの終了を保存できませんでした。']);
// ... and what works now, but not after a restart, says so (REQ-0055)
for (const [f, re] of [['webui/webui.c', /認証は必須に戻りましたが、保存できませんでした。再起動するとオフに戻るので/], ['webui/webui.c', /解除を本体に保存できませんでした。再起動すると連携が戻るので/],
  ['services/services.c', /連携の解除を保存できていません。再起動すると連携が戻るので/]]) assert(re.test(src(f)), String(re));
assert(nvsMsg({ read_only: true }).endsWith('直らなければ、' + advice.split('、')[1]));
// ... and fits into the buffers that carry it: it would be cut in the middle of a character
const bytes = t => Buffer.byteLength(t) + 1;
const task = src('script/script_task.c'), clear = task.slice(task.indexOf('script_safe_mode_clear_error(esp_err_t e)\n{'));
const texts = [...clear.slice(0, clear.indexOf('\n}')).matchAll(/return "(.*?)"( NVS_KEEP_ADVICE)?;/g)].map(x => x[1] + (x[2] ? advice : ''));
assert.strictEqual(texts.length, 3);
// ... each for its own reason (REQ-0055): a restart that is under way and a busy moment are not a failure to save
const codes = clear.slice(0, clear.indexOf('\n}')).split('return ').map(x => (x.match(/ESP_ERR_\w+|default/g) || []).join());
assert.deepStrictEqual(codes, ['ESP_ERR_INVALID_STATE', 'ESP_ERR_NOT_FINISHED,ESP_ERR_TIMEOUT', 'default', '']);
assert(/再起動した後/.test(texts[0]) && /もう一度再読込/.test(texts[1]) && texts[2].endsWith(advice));
assert(/case SCRIPT_CLEAR_REBOOT:[^:]*?return ESP_ERR_INVALID_STATE;/.test(task.replace(/"[^"]*"/g, '')) && /case SCRIPT_CLEAR_BUSY:[^:]*?return ESP_ERR_TIMEOUT;/.test(task.replace(/"[^"]*"/g, '')));
assert(/case SCRIPT_CLEAR_NVS:[^:]*?return ESP_FAIL;/.test(task.replace(/"[^"]*"/g, '')));
const clr = task.slice(task.indexOf('esp_err_t script_safe_mode_clear(void)\n{')).split('\n}')[0];
assert.strictEqual((clr.match(/return ESP_ERR_NOT_FINISHED;/g) || []).length, 2);      // being entered now, or again meanwhile
assert(task.includes('strlcpy(s_reload_err, script_safe_mode_clear_error(cleared), sizeof(s_reload_err));'));
assert(/cr == ESP_ERR_INVALID_STATE \|\| cr == ESP_ERR_NOT_FINISHED \? "409 Conflict" : "500 Internal Server Error",\s+script_safe_mode_clear_error\(cr\)/.test(src('webui/webui.c')));
const sizes = [...task.matchAll(/static char s_(?:reload|rl_done)_err\[(\d+)\]/g), ...src('webui/webui.c').matchAll(/char err\[(\d+)\] = "";\s+esp_err_t r = script_reload/g)].map(x => +x[1]);
assert.strictEqual(sizes.length, 3);
for (const size of sizes) for (const t of texts) assert(bytes(t) <= size, bytes(t) + ' > ' + size);
for (const t of refused('services/services.c')) assert(bytes(t + advice) <= +src('services/services.c').match(/#define ERR_MAX +(\d+)/)[1]);
for (const [call, buf] of [['services_set_client_id(', 'err'], ['services_import_secrets(', 'msg']]) {
  const w = src('webui/webui.c'), i = w.indexOf(call), size = +w.slice(w.lastIndexOf('char ' + buf + '[', i)).match(/\[(\d+)\]/)[1];
  assert(i > 0); for (const t of refused('services/services.c')) assert(bytes(t + advice) <= size, call + bytes(t + advice) + ' > ' + size);
}
// ... on the page: the warning line follows every poll, the service card shows its own
const between = (a, b) => { const i = html.indexOf(a), j = html.indexOf(b, i); assert(i >= 0 && j > i, 'not found: ' + a); return html.slice(i, j); };
(async () => {
  const page = () => { const els = {}; return id => els[id] || (els[id] = { textContent: '', className: '', value: '', style: {}, append() {} }); };
  const pure = '/* ==STORAGE-MSG-BEGIN== */' + m[1];
  {
    const $ = page(); let nvs = { read_only: true, links_not_saved: false };
    const poll = new Function('$', 'api', 'locked', 'saves', 'checkAuth', 'showSaved', 'msg', 'hasSide', pure + between('const told={};', '/* ---- authentication:') + '\nreturn pollState;')(
      $, async () => ({ authenticated: true, ip: '', loupedeck: {}, storage: ok, nvs }), false, 0, () => {}, () => {}, () => {}, true);
    await poll(); assert(/変更は保存できず/.test($('nvsWarn').textContent));
    nvs = { read_only: false, links_not_saved: false };
    await poll(); assert.strictEqual($('nvsWarn').textContent, '');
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
