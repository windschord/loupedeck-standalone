// Tests for the PC app card of the "連携" tab and "全消去" of the "バックアップ" tab in www/index.html (REQ-0055): what is shown and
// asked, that nothing is erased before the word is typed, and that what the device could not store is said, also after a reload.
// No DOM library: small stand-ins. Usage: node test_pc_format_ui.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const read = f => fs.readFileSync(path.join(__dirname, '..', '..', f), 'utf8');
const html = read('webui/www/index.html'), webui = read('webui/webui.c');
const between = (a, b) => { const i = html.indexOf(a), j = html.indexOf(b, i); assert(i >= 0 && j > i, 'not found: ' + a); return html.slice(i, j); };
const src = between('/* ==STORAGE-MSG-BEGIN== */', '/* ==STORAGE-MSG-END== */') + between('/* PC app: state and unlink', '/* ---- scripts tab ---- */') +
  between('/* one at a time: a backup', 'function bkLogClear()') + between('async function bkBackup()', "$('bkBackup').onclick") + between("$('bkReset').onclick=", '/* everything on the SD card') +
  between("/* everything on the SD card (POST /api/storage/format)", 'async function startApp()');

// answers: 'METHOD url' -> value or Error, or a list of them (one after the other); missing: {}
function page({ answers = {}, confirms = [], refresh } = {}) {
  const els = {}, calls = [], asked = [], said = [];
  const $ = id => els[id] || (els[id] = { value: '', textContent: '', className: '', disabled: false, style: {}, focus() { this.focused = true; }, scrollIntoView() {} });
  const api = async (url, opt = {}) => {
    const k = (opt.method || 'GET') + ' ' + url; calls.push(k + (opt.body ? ' ' + opt.body : ''));
    let a = answers[k]; if (Array.isArray(a)) a = a.length > 1 ? a.shift() : a[0];
    a = await a; if (a instanceof Error) throw a;
    return a === undefined ? {} : a;
  };
  const document = { createElement: () => ({ click() {}, remove() {} }), body: { appendChild() {} } };
  const env = { $, api, document, setTimeout() {}, URL: { createObjectURL: () => '', revokeObjectURL() {} }, Blob: function () {}, bkLog() {}, bkLogClear() {}, bkNotSaved: () => null, noHist: () => '',
    bkBuild: o => { calls.push('file: ' + o.icons.length + ' icons'); return {}; }, bkFileName: () => 'f.json', bkGet: async u => { calls.push('GET ' + u); return ''; }, fontInfo: async () => { calls.push('font'); },
    confirm: q => { asked.push(q); return confirms.shift(); }, msg: (t, bad) => said.push([t, !!bad]), bkClear() { calls.push('bkClear'); },
    bkNote: (t, bad) => { $('bkMsg').textContent = t; $('bkMsg').className = bad ? 'err' : 'hint'; }, bkRefreshUi: refresh || (async () => { calls.push('refresh'); }),
    bkJson: (url, method, o) => api(url, { method, body: JSON.stringify(o) }) };
  const names = Object.keys(env);
  const f = new Function(...names, src + '\nreturn {pcMsg,pcAsk,pcLoad,fmtUi,bkBackup,bkHold};')(...names.map(k => env[k]));
  return { ...f, $, calls, asked, said };
}
const err = (m, status) => Object.assign(new Error(m), { status });
const PC = { state: 'connected', paired: true, pairing: 7, time_synced: true, agent_id: 'a1', agent_name: 'DESK-PC', host: '192.168.1.20', port: 47800, error: '' };
const NONE = { state: 'unpaired', paired: false, pairing: 8, time_synced: true, error: '' };
const tests = [], t = (name, fn) => tests.push([name, fn]);

t('state: every state of the firmware has words', () => {
  const { pcMsg } = page();
  const names = [...webui.slice(webui.indexOf('pc_state_name(')).split('\n}')[0].matchAll(/return "(\w+)"/g)].map(x => x[1]).filter(x => x !== 'unknown');
  assert.strictEqual(names.length, 6);
  for (const state of names) if (state !== 'unpaired' && state !== 'disabled') {
    const m = pcMsg({ ...PC, state });
    assert(/連携済み: DESK-PC \(192\.168\.1\.20\)/.test(m.text) && !m.text.includes(state) && m.ok === (state === 'connected'), m.text);
  }
  assert(/登録している PC アプリはありません/.test(pcMsg(NONE).text));
  for (const p of [{ ...NONE, state: 'disabled', warning: 'W' }, { ...NONE, warning: 'W' }]) assert(!/登録している PC アプリはありません/.test(pcMsg(p).text), pcMsg(p).text);   /* there may be one */
  assert(/登録している PC アプリはありません。.*連携は止まっています/.test(pcMsg({ ...NONE, state: 'disabled' }).text));   /* unlinked: said so */
  assert(/時刻/.test(pcMsg({ ...PC, state: 'waiting', time_synced: false }).text) && /ネットワーク/.test(pcMsg({ ...PC, state: 'waiting' }).text));
  assert(/no route/.test(pcMsg({ ...PC, state: 'connecting', error: 'no route' }).text));
  assert(/連携済み: a1 /.test(pcMsg({ ...PC, agent_name: '' }).text) && /名前なし/.test(pcMsg({ paired: true, state: 'waiting' }).text));
});
t('nothing registered: no button', async () => {
  const p = page({ answers: { 'GET /api/pc': NONE } });
  await p.pcLoad();
  assert.strictEqual(p.$('pcUnlink').style.display, 'none');
  assert.strictEqual(p.$('pcWarn').textContent, '');
});
t('unlink: asked first with the name of the PC and what stays; no means nothing happens', async () => {
  const p = page({ answers: { 'GET /api/pc': PC }, confirms: [false] });
  await p.pcLoad();
  assert.strictEqual(p.$('pcUnlink').style.display, '');
  await p.$('pcUnlink').onclick();
  assert(/この本体の SD カードから、PC アプリ「DESK-PC」の登録/.test(p.asked[0]) && /PC に入っているアプリと、この本体のキー設定は消えません/.test(p.asked[0]));
  assert(!p.calls.some(c => c.startsWith('DELETE')) && !p.$('pcUnlink').disabled);
});
t('unlink: done, and the card follows', async () => {
  const p = page({ answers: { 'GET /api/pc': [PC, NONE], 'DELETE /api/pc?pairing=7': { ok: true } }, confirms: [true] });
  await p.pcLoad(); await p.$('pcUnlink').onclick();
  assert.deepStrictEqual(p.said, [['PC アプリとの連携を解除しました', false]]);
  assert(/ありません/.test(p.$('pcState').textContent) && p.$('pcUnlink').style.display === 'none');
});
for (const [name, del] of [['not recorded (200)', { ok: true, warning: 'W' }], ['still on the card (500)', err('W', 500)]]) {
  t('unlink ' + name + ': said, stays in the card, and can be tried again', async () => {
    const p = page({ answers: { 'GET /api/pc': [PC, { ...NONE, warning: 'W' }, NONE], 'DELETE /api/pc?pairing=7': del, 'DELETE /api/pc?pairing=8': { ok: true } }, confirms: [true, false, true] });
    await p.pcLoad(); await p.$('pcUnlink').onclick();
    assert.deepStrictEqual(p.said, [['W', true]]);
    assert(p.$('pcWarn').textContent === 'W' && p.$('pcUnlink').style.display === '' && p.$('pcUnlink').textContent === '解除して登録を消す');
    await p.$('pcUnlink').onclick();
    assert(p.asked.length === 2 && /SD カードから、PC アプリの登録を消します/.test(p.asked[1]) && p.calls.filter(c => c.startsWith('DELETE')).length === 1);
    await p.$('pcUnlink').onclick();
    assert( p.$('pcWarn').textContent === '' && p.$('pcUnlink').style.display === 'none');
  });
}
t('unlink: another PC was registered after the question: nothing is removed, and the next question names the new one', async () => {
  const NEW = { ...PC, pairing: 9, agent_name: 'NEW-PC' };
  const p = page({ answers: { 'GET /api/pc': [PC, NEW, NONE], 'DELETE /api/pc?pairing=7': err('変わったため', 409), 'DELETE /api/pc?pairing=9': { ok: true } }, confirms: [true, true] });
  await p.pcLoad(); await p.$('pcUnlink').onclick();
  assert.deepStrictEqual(p.said, [['変わったため', true]]);
  assert(/NEW-PC/.test(p.$('pcState').textContent) && !p.$('pcUnlink').disabled);
  await p.$('pcUnlink').onclick();
  assert(/「NEW-PC」/.test(p.asked[1]) && p.calls.filter(c => c.startsWith('DELETE')).join() === 'DELETE /api/pc?pairing=7,DELETE /api/pc?pairing=9');
});
t('state cannot be read: not shown as "nothing registered"', async () => {
  const p = page({ answers: { 'GET /api/pc': err('offline') } });
  await p.pcLoad();
  assert(/確かめられませんでした: offline/.test(p.$('pcState').textContent) && p.$('pcUnlink').style.display === 'none');
});

const FORMAT = 'POST /api/storage/format', SENT = FORMAT + ' {"confirm":"FORMAT"}';
const type = (p, w) => { p.$('fmtWord').value = w; p.$('fmtWord').oninput(); };
t('erase: only after the word', async () => {
  const p = page();
  for (const w of ['', '全', '全消', 'FORMAT', '全消去する']) { type(p, w); assert(p.$('fmtRun').disabled, w); await p.$('fmtRun').onclick(); }
  assert.deepStrictEqual(p.calls, []);
  type(p, ' 全消去 '); assert(!p.$('fmtRun').disabled);
  assert(/<button id="fmtRun" disabled>/.test(html));
});
t('erase: sent once, nothing else is asked of the device, and the page shows the defaults; the word is gone', async () => {
  const p = page({ answers: { [FORMAT]: { ok: true } } });
  type(p, '全消去'); await p.$('fmtRun').onclick();
  assert.deepStrictEqual(p.calls, ['bkClear', SENT, 'refresh', 'font']);      /* no reload: it would end safe mode and run a main.be written meanwhile */
  assert(/全て消し、初期設定に戻しました。$/.test(p.$('bkMsg').textContent) && p.$('bkMsg').className === 'hint');
  assert(p.$('fmtWord').value === '' && !p.$('fmtWord').disabled && p.$('fmtRun').disabled);
});
t('erase: what the device could not store, or what failed after it, is said', async () => {
  for (const [answers, re, bad] of [
    [{ [FORMAT]: { ok: true, warning: 'W' } }, /戻しました。W。$/, true],
    [{ [FORMAT]: err('E。', 500) }, /^全消去を終えられませんでした: E。$/, true],
    [{ [FORMAT]: err('Failed to fetch') }, /^全消去が終わったか確かめられませんでした \(Failed to fetch\)。つながったら、もう一度全消去してください。$/, true]]) {
    const p = page({ answers });
    type(p, '全消去'); await p.$('fmtRun').onclick();
    assert(re.test(p.$('bkMsg').textContent), p.$('bkMsg').textContent);
    assert.strictEqual(p.$('bkMsg').className, bad ? 'err' : 'hint');
    assert(p.calls.includes('refresh') && p.calls.includes('font') && !p.$('fmtWord').disabled);
    assert(!p.calls.some(c => c.includes('/api/scripts')));
  }
  const p = page({ refresh: async () => { throw new Error('R'); } });
  type(p, '全消去'); await p.$('fmtRun').onclick();
  assert(/戻しました。画面の更新に失敗しました。ページを再読み込みしてください。$/.test(p.$('bkMsg').textContent));
});
t('erase, backup, restore and defaults: one at a time', async () => {
  const LISTS = { 'GET /api/state': { storage: { degraded: false, data_id: 1 } }, 'GET /api/scripts': Promise.resolve([{ name: 'a.be' }]), 'GET /api/icons': Promise.resolve([{ name: 'i' }]) };
  let go; const wait = new Promise(r => { go = r; }), BTN = ['bkBackup', 'bkImport', 'bkApply', 'bkCancel', 'bkReset', 'save', 'fmtWord', 'fmtRun'];
  const p = page({ answers: { ...LISTS, 'GET /api/config': wait }, confirms: [true] });
  type(p, '全消去'); const running = p.bkBackup();
  for (const b of BTN) assert(p.$(b).disabled, b);
  p.$('fmtWord').oninput(); assert(p.$('fmtRun').disabled);
  const more = [p.$('fmtRun').onclick(), p.$('bkReset').onclick(), p.bkBackup()];
  go({}); await Promise.all([running, ...more]);
  assert(!p.calls.some(c => c.startsWith('POST')) && p.calls.filter(c => c.startsWith('file: ')).join() === 'file: 1 icons', p.calls.join());
  for (const b of BTN) assert(!p.$(b).disabled, b);
  const d = page({ confirms: [true] }), back = d.$('bkReset').onclick();
  for (const b of BTN) assert(d.$(b).disabled, b);
  await back; assert(d.calls[0].startsWith('POST /api/config/reset') && BTN.every(b => b === 'fmtRun' || !d.$(b).disabled));
  let end; const q = page({ answers: { ...LISTS, [FORMAT]: new Promise(r => { end = r; }) }, confirms: [true] });
  type(q, '全消去'); const erasing = q.$('fmtRun').onclick();
  for (const b of BTN) assert(q.$(b).disabled, b);
  type(q, '全消去'); const others = [q.$('fmtRun').onclick(), q.bkBackup(), q.$('bkReset').onclick()];
  end({ ok: true }); await Promise.all([erasing, ...others]);
  assert.deepStrictEqual(q.calls, ['bkClear', SENT, 'refresh', 'font']);
  assert(/async function bkApply\(\)\{if\(!bkState\|\|bkBusy\)return;/.test(html) && between('async function bkApply()', "$('bkApply').onclick").includes('bkHold(true);'));
  assert(/\$\('fmtWord'\)\.value='';fmtUi\(\);/.test(between('function showTab(', 'pollLog')));   /* a typed word does not wait in another tab */
});
t('erase: the way to a backup first', () => { const p = page(); p.$('fmtBackup').onclick(); assert(p.$('bkBackup').focused); });
t('logout: the name of the PC does not stay in the page', () => assert(/\$\('pcState'\)\.textContent=\$\('pcWarn'\)\.textContent='';/.test(between('function clearSensitive()', 'function showAuth('))));
t('the lists name what really goes and stays, and where it is', () => {
  const box = between('<b>全消去', '<button id="fmtRun"'), [gone, stays] = box.split('残るもの');
  assert(/この本体の SD カード/.test(box) && /元に戻せません/.test(box));
  for (const w of ['キー設定', '設定の履歴', 'スクリプト', 'アイコン', 'フォント', '落ちた記録の詳細', 'PC アプリとの連携', 'loupedeck フォルダの中の、ほかの全てのファイル']) assert(gone.includes(w), w);
  for (const w of ['パスワード', 'API トークン', '外部サービス', '落ちた記録の要点', 'ファームウェア', 'PC に入っているアプリ', 'loupedeck フォルダの外にあるファイル']) assert(stays.includes(w), w);
});
t('firmware: the words for what was not stored say what to do next, in the status too', () => {
  const f = webui.slice(webui.indexOf('*unpair_warning(')).split('\n}')[0], texts = [...f.matchAll(/return "(.*)";/g)].map(x => x[1]);
  assert.strictEqual(texts.length, 3);
  for (const x of texts) assert(/^PC 連携(は解除しましたが|の機能が動いていないため)、/.test(x) && /もう一度解除してください。$/.test(x), x);
  assert(/if \(pc_warning\(&st\)\) \{\s+cJSON_AddStringToObject\(j, "warning", pc_warning\(&st\)\)/.test(webui.slice(webui.indexOf('h_pc_status(')).split('\n}')[0]));
  const pw = webui.slice(webui.indexOf('*pc_warning(')).split('\n}')[0];
  assert(/unpair_warning\(st->unpair_err\)/.test(pw) && /st->unreadable\) \{\s+w = st->state == PCLINK_DISABLED\s+\? "起動時の自己診断.*解除して.*\s+: "SD カードにある.*再起動すると、読めて連携が戻ることがあります。.*解除して/.test(pw));
  const fmt = webui.slice(webui.indexOf('h_storage_format(')).split('\n}')[0];
  assert.strictEqual((fmt.match(/もう一度全消去してください。/g) || []).length, 2);
  assert(/erased \? "[^"]*初期設定を用意できませんでした。"\s+: "SD カードに書き込めません。[^"]*",\s+stopped \? "動いていたスクリプトは止めました。" : "[^"]*確かめられませんでした。",\s+erased \? "再起動すると、[^"]*戻ることがあります。もう一度全消去してください。"\s+: "再起動すると、残っているスクリプトがまた動くことがあります。もう一度全消去してください。[^"]*"/.test(fmt));   /* REQ-0055: what a restart brings back */
  assert(/pclink_old_pairing_gone\(\) \? ESP_OK : ESP_ERR_NOT_FINISHED/.test(fmt));
  const pc = read('pclink/pclink.c');
  assert(/s_unpair_err = r;/.test(pc) && /o->unpair_err = s_unpair_err;/.test(pc) && /s_paired = true;\s+s_unpair_err = ESP_OK;\s+s_unreadable = false;/.test(pc));
  assert(/if \(!s_lock\) \{\s+o->state = PCLINK_DISABLED;.*\s+o->unpair_err = ESP_ERR_INVALID_STATE;/.test(pc) && /r < 0\) \{\s+s_unreadable = true;/.test(pc) && /s_state = PCLINK_DISABLED;\s+s_unreadable = true;/.test(pc) && /o->unreadable = s_unreadable;/.test(pc) && /s_unreadable = s_unreadable && r == ESP_FAIL;/.test(pc));
});
t('firmware: an erase ends the script itself, whoever asked for it, and what was erased has another number', () => {
  const fmt = webui.slice(webui.indexOf('h_storage_format(')).split('\n}')[0], at = x => { assert(fmt.includes(x), x); return fmt.indexOf(x); };
  assert(at('s_data_id++;') < at('config_storage_format(&erased)') && at('storage_unlock();') < at('script_stop(') && at('script_stop(') < at('if (r != ESP_OK)'));
  assert(/if \(erased\) \{\s+pclink_unpair\(\);[^}]*\}[^{}]*const bool stopped = script_stop\(8000\) == ESP_OK;\s+request_redraw\(\);/.test(fmt) && !fmt.includes('script_reload('));      /* not only if (erased): the script files go first */
  const cfg = read('config/config.c'), del = cfg.slice(cfg.indexOf('esp_err_t config_storage_format(')).split('\n}')[0];
  assert(del.indexOf('storage_clear_dir(CONFIG_SCRIPT_DIR') < del.indexOf('return err;'));
  assert(/s_data_id = esp_random\(\);\s+httpd_handle_t srv/.test(webui) && /if \(known\) \{\s+cJSON_AddNumberToObject\(st, "data_id", s_data_id\);/.test(webui));
  const task = read('script/script_task.c'), run = task.slice(task.indexOf('case EV_RELOAD:'), task.indexOf('case EV_CALL: {'));
  assert(/if \(ev->a != RELOAD_STOP\) \{\s+const esp_err_t cleared = ev->a == RELOAD_USER && s_safe \? script_safe_mode_clear\(\)/.test(run));     /* neither do_reload() nor script_safe_mode_clear() */
  assert(/if \(stop\) \{\s+s_streak\.count = 0;\s+\(void\)fresh_vm\(\);[^}]*\}\s+return stop;\n\}/.test(task) && /xQueueReceive\(s_q, &ev, wait\) == pdTRUE;\s+\(void\)stop_if_wanted\(\);\s+if \(got\)/.test(task));
  assert(/static void recover_vm\(void\)\n\{\s+s_vm_lost = false;\s+if \(stop_if_wanted\(\)\) \{[^}]*return;/.test(task));       /* a hard stop does not load what is left */
  assert(/script_rl_want_stop\(&s_rl\);[^;]*;?[\s\S]{0,140}request_reload\(RELOAD_STOP, NULL, 0, timeout_ms\);/.test(task) && /\.type = EV_RELOAD, \.a = what,/.test(task));
  const fresh = task.slice(task.indexOf('static bool fresh_vm(void)\n{')).split('\n}')[0];
  assert(fresh.includes('script_vm_open()') && !/script_store_read|script_vm_run|safe_mode_clear/.test(fresh));
  assert(task.includes('return r == ESP_FAIL ? ESP_OK : r;') && /if \(ev->a == RELOAD_USER\) \{\s+s_streak\.count = 0;/.test(run));
  assert(/stopped \? "" : "スクリプトを止められたか確かめられませんでした。本体を再起動すると止まります。"/.test(fmt) && /"%s%s", also, w \? w : ""/.test(webui));
});
t('firmware: unlink with ?pairing=N removes only that record', () => {
  const del = webui.slice(webui.indexOf('h_pc_unpair(')).split('\n}')[0];
  assert(/only < 0\) \{\s+return send_error\(req, "400/.test(del) && /only \? pclink_unpair_only\(pairing\) : pclink_unpair\(\)/.test(del));
  assert(/ESP_ERR_INVALID_VERSION\) \{\s+return send_error\(req, "409[^"]*", "[^"]*解除しませんでした。[^"]*もう一度解除してください。"/.test(del));
  const pc = read('pclink/pclink.c'), un = pc.slice(pc.indexOf('static esp_err_t unpair(')).split('\n}')[0];
  assert(/LOCK\(s_pair_lock\);\s+LOCK\(s_lock\);\s+if \(only && \*only != s_generation\) \{[^}]*return ESP_ERR_INVALID_VERSION;\s+\}\s+pl_wipe\(&s_pair/.test(un));
  assert(un.includes('s_generation++;') && /AddNumberToObject\(j, "pairing", st\.pairing\)/.test(webui));
  assert(/s_generation = esp_random\(\);\s+s_lock = lock;/.test(pc) && /o->pairing = s_generation;/.test(pc) && /s_paired = true;[\s\S]{0,160}s_generation\+\+;/.test(pc));
});
process.exitCode = 1;   /* a test that never ends must not pass */
(async () => { for (const [name, fn] of tests) { try { await fn(); } catch (e) { console.error('FAIL: ' + name); throw e; } } console.log('test_pc_format_ui: ' + tests.length + ' tests OK'); process.exitCode = 0; })().catch(e => { console.error(e); process.exit(1); });
