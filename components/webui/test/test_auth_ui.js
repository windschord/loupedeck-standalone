// Tests for the login / first-setup button in www/index.html (the login of REQ-0020): it cannot be pressed again until the device answers, it looks
// disabled meanwhile, and it can be pressed again after an error. No DOM library: the handler runs against small stand-ins.
// Usage: node test_auth_ui.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'www', 'index.html'), 'utf8');
const between = (a, b) => { const i = html.indexOf(a), j = html.indexOf(b, i); assert(i >= 0 && j > i, 'not found: ' + a); return html.slice(i, j); };
const src = between("const PW_RULE=", 'function clearSensitive()') + between("$('authGo').onclick=", "$('logout').onclick=");

// One login screen. api() stays pending until answer.ok() / answer.fail(); click() ignores a disabled button like a browser does.
function screen(authMode, fields) {
  const els = {}, calls = [], answer = {};
  const $ = id => els[id] || (els[id] = { value: '', textContent: '', className: '', disabled: false });
  const go = $('authGo');
  go.click = () => go.disabled ? undefined : go.onclick();
  const api = (url, opt) => new Promise((ok, fail) => { calls.push({ url, body: JSON.parse(opt.body) }); answer.ok = () => ok({}); answer.fail = m => fail(new Error(m)); });
  let started = 0;
  new Function('$', 'api', 'authMode', 'hideAuth', 'startApp', src)($, api, authMode, () => {}, () => { started++; });
  for (const k of Object.keys(fields)) $(k).value = fields[k];
  return { $, go, calls, answer, started: () => started };
}
const LOGIN = { authPw: 'correct-horse-1' }, SETUP = { authPw: 'correct-horse-1', authPw2: 'correct-horse-1', authCode: '012345' };
const tests = [];
const t = (name, fn) => tests.push([name, fn]);

for (const [mode, fields, url] of [['login', LOGIN, '/api/auth/login'], ['setup', SETUP, '/api/auth/setup']]) {
  t(mode + ': disabled until the answer, one request however often it is pressed', async () => {
    const s = screen(mode, fields), done = s.go.click();
    assert.strictEqual(s.go.disabled, true);
    s.go.click(); s.$('authPw').onkeydown({ key: 'Enter' });
    assert.deepStrictEqual(s.calls.map(c => c.url), [url]);
    s.answer.ok(); await done;
    assert.strictEqual(s.started(), 1);
    assert.strictEqual(s.go.disabled, false);
  });
  for (const err of ['wrong password', 'Failed to fetch']) t(mode + ': enabled again after "' + err + '", and the next press is sent', async () => {
    const s = screen(mode, fields), done = s.go.click();
    s.answer.fail(err); await done;
    assert.strictEqual(s.go.disabled, false);
    assert.strictEqual(s.$('authMsg').textContent, err);
    assert.strictEqual(s.started(), 0);
    const again = s.go.click();
    assert.strictEqual(s.calls.length, 2);
    s.answer.ok(); await again;
    assert.strictEqual(s.started(), 1);
  });
}
t('an input error sends nothing and leaves the button enabled', async () => {
  for (const [mode, fields] of [['login', {}], ['setup', { ...SETUP, authPw2: 'x' }], ['setup', { ...SETUP, authCode: '12' }]]) {
    const s = screen(mode, fields); await s.go.click();
    assert.strictEqual(s.go.disabled, false);
    assert.strictEqual(s.calls.length, 0);
    assert(s.$('authMsg').textContent);
  }
});
t('a disabled button looks disabled, also with the pointer on it', () => {
  // button:hover and button:disabled have the same specificity, so the later rule wins.
  const css = between('<style>', '</style>'), rule = sel => new RegExp('(?:^|[\\s}])button:' + sel + '\\s*\\{([^}]*)\\}').exec(css);
  const prop = (r, name) => { const m = new RegExp('(?:^|;)\\s*' + name + '\\s*:\\s*([^;]+)').exec(r[1]); return m && m[1].trim(); };
  const hover = rule('hover'), dis = rule('disabled');
  assert(hover && dis, 'button:hover / button:disabled rule not found');
  assert(dis.index > hover.index, 'button:disabled must come after button:hover');
  assert(Number(prop(dis, 'opacity') || 1) <= 0.6, 'not dimmed');
  assert(prop(dis, 'background') && prop(dis, 'background') !== prop(hover, 'background'), 'the hover background would stay');
  assert.strictEqual(prop(dis, 'cursor'), 'not-allowed');
});

(async () => {
  for (const [name, fn] of tests) { try { await fn(); } catch (e) { console.error('FAIL: ' + name); throw e; } }
  console.log('test_auth_ui: ' + tests.length + ' tests passed');
})().catch(e => { console.error(e); process.exit(1); });
