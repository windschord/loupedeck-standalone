// Tests for the pure action-form functions embedded in www/index.html (between the ACTFORM-PURE markers).
// The block is extracted from the page itself, so nothing is duplicated. Usage: node test_action_form.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'www', 'index.html'), 'utf8');
const m = html.match(/\/\* ==ACTFORM-PURE-BEGIN== \*\/([\s\S]*?)\/\* ==ACTFORM-PURE-END== \*\//);
assert(m, 'pure block not found');
const F = new Function(m[1] + '\nreturn {actToForm,actBuild,actCheck,actEmpty};')();
const rt = a => { const r = F.actToForm(a); assert(r.ok, JSON.stringify(a)); const b = F.actBuild(r.m); assert.deepStrictEqual(b.errs, []); return b.a; };
let n = 0; const t = (name, fn) => { fn(); n++; };

t('round trip keeps every key (incl. unknown / odd values)', () => {
  const cases = [
    { type: 'http', method: 'post', url: 'http://x/y', body: '', headers: { A: 'b', C: '' }, timeout_ms: 3000, future: { k: [1] } },
    { type: 'http', url: 'https://x' },
    { type: 'mqtt', topic: 't', payload: '', qos: 2, retain: false, extra: 1 },
    { type: 'mqtt', topic: 't' },
    { type: 'wol', mac: 'aa:bb:cc:dd:ee:ff', broadcast: '192.168.1.255' },
    { type: 'page', page: 2 }, { type: 'page', page: 'Home' }, { type: 'page', delta: -1 },
    { type: 'page', page: 1, delta: 1 },
    { type: 'script', fn: 'f', args: [1, 'a', true, null, { a: 1 }, [1, 2], 1.5, ''], z: 'k' },
    { type: 'script', fn: 'f', args: [] },
  ];
  for (const c of cases) assert.deepStrictEqual(rt(c), c);
});
t('none', () => { assert.strictEqual(F.actBuild(F.actToForm(undefined).m).a, undefined); });
t('unrepresentable -> not ok (stays in JSON mode)', () => {
  for (const c of [{ type: 'foo' }, { type: 'http', url: 5 }, { type: 'http', url: 'http://x', headers: { a: 1 } }, { type: 'mqtt', topic: 't', retain: 'x' },
    { type: 'page' }, { type: 'script', fn: 'f', args: 'x' }, [], 'x'])
    assert(!F.actToForm(c).ok, JSON.stringify(c));
});
t('build errors for bad numbers / JSON args / headers', () => {
  const m1 = F.actEmpty('http'); m1.url = 'http://x'; m1.timeout = 'abc'; m1.headers = [{ k: '', v: 'x' }, { k: 'a', v: '1' }, { k: 'a', v: '2' }];
  const e = F.actBuild(m1).errs.map(x => x.f); assert(e.includes('timeout_ms') && e.filter(x => x === 'headers').length === 2);
  const m2 = F.actEmpty('script'); m2.fn = 'f'; m2.args = [{ t: 'num', v: 'x' }, { t: 'json', v: '{' }];
  assert.strictEqual(F.actBuild(m2).errs.length, 2);
});
t('form values convert', () => {
  const m2 = F.actEmpty('script'); m2.fn = ' f '; m2.args = [{ t: 'num', v: '3' }, { t: 'bool', v: 'false' }, { t: 'null', v: '' }, { t: 'str', v: '3' }];
  assert.deepStrictEqual(F.actBuild(m2).a, { type: 'script', fn: 'f', args: [3, false, null, '3'] });
  const p = F.actEmpty('page'); p.pageMode = 'delta'; p.delta = '-1'; assert.deepStrictEqual(F.actBuild(p).a, { type: 'page', delta: -1 });
});
const f = a => F.actCheck(a).map(x => x.f);
t('validator mirrors firmware', () => {
  assert.deepStrictEqual(f({ type: 'http', url: 'http://x' }), []);
  assert.deepStrictEqual(f({ type: 'http', url: 'ftp://x' }), ['url']);
  assert.deepStrictEqual(f({ type: 'http', url: 'http://x', method: 'TRACE' }), ['method']);
  assert.deepStrictEqual(f({ type: 'http', url: 'http://x', method: 'trace', body: 1, headers: { a: 2 }, timeout_ms: 'x' }).sort(), ['body', 'headers', 'method', 'timeout_ms']);
  assert.deepStrictEqual(f({ type: 'mqtt' }), ['topic']);
  assert.deepStrictEqual(f({ type: 'mqtt', topic: 't', qos: 3, retain: 1, payload: 1 }).sort(), ['payload', 'qos', 'retain']);
  assert.deepStrictEqual(f({ type: 'wol', mac: 'aa:bb:cc:dd:ee' }), ['mac']);
  assert.deepStrictEqual(f({ type: 'wol', mac: 'AA-BB-CC-DD-EE-FF', broadcast: '300.1.1.1' }), ['broadcast']);
  assert.deepStrictEqual(f({ type: 'page' }), ['page']);
  assert.deepStrictEqual(f({ type: 'page', delta: 1 }), []);
  assert.deepStrictEqual(f({ type: 'script', fn: '1a' }), ['fn']);
  assert.deepStrictEqual(f({ type: 'script', fn: 'a'.repeat(64) }), ['fn']);
  assert.deepStrictEqual(f({ type: 'script', fn: 'f', args: new Array(9).fill(1) }), ['args']);
  assert.deepStrictEqual(f({ type: 'nope' }), ['type']);
  assert.deepStrictEqual(f([]), ['']);
});
console.log('test_action_form: ' + n + ' groups OK');
