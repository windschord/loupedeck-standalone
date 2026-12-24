// Tests for the pure action-form functions embedded in www/index.html (between the ACTFORM-PURE markers).
// The block is extracted from the page itself, so nothing is duplicated. Usage: node test_action_form.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'www', 'index.html'), 'utf8');
const m = html.match(/\/\* ==ACTFORM-PURE-BEGIN== \*\/([\s\S]*?)\/\* ==ACTFORM-PURE-END== \*\//);
assert(m, 'pure block not found');
const F = new Function(m[1] + '\nreturn {actToForm,actBuild,actCheck,actEmpty,svcSet,dialToForm,dialBuild,dialEmpty,dialPressUse};')();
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

// ---- service actions / dial: forms generated from the schema served by GET /api/services ----
const P_STEP = { name: 'step', label: '刻み', type: 'int', required: false, min: 1, max: 100, default: 5 };
const P_VAL = { name: 'value', label: '音量', type: 'int', required: true, min: 0, max: 100, default: 50 };
const P_URI = { name: 'uri', label: 'URI', type: 'uri', required: true, max_len: 20 };
const P_ENUM = { name: 'e', label: '種類', type: 'enum', required: false, choices: [{ value: 'a', label: 'エー' }, { value: 'b', label: 'ビー' }] };
const P_STR = { name: 'device', label: 'デバイス', type: 'string', required: true, max_len: 20 };
const P_LIST = { name: 'uris', label: '一覧', type: 'urilist', required: false, max_len: 10, max_items: 2 };
const SCHEMA = [{ id: 'sp', name: 'Sp', auth: 'oauth_pkce', ops: [
  { id: 'next', label: '次', inputs: ['key', 'rotate', 'press'], params: [] },
  { id: 'vol', label: '音量', inputs: ['key'], params: [P_STEP] },
  { id: 'set', label: '指定', inputs: ['key'], params: [P_VAL, P_ENUM] },
  { id: 'play', label: '再生', inputs: ['key'], params: [P_URI] },
  { id: 'dev', label: '転送', inputs: ['key'], params: [P_STR] }],
  modes: [{ id: 'track', label: '曲', kind: 'delta', params: [] }, { id: 'volume', label: '音量', kind: 'delta', params: [P_STEP] },
    { id: 'pl', label: 'リスト', kind: 'select', params: [P_LIST] }] }];
F.svcSet(SCHEMA);
t('service action round trip', () => {
  for (const c of [{ type: 'service', service: 'sp', op: 'next' }, { type: 'service', service: 'sp', op: 'vol', step: 3 },
    { type: 'service', service: 'sp', op: 'set', value: 0, e: 'b' }, { type: 'service', service: 'sp', op: 'play', uri: 'spotify:x', future: 1 }])
    assert.deepStrictEqual(rt(c), c);
});
t('string parameter keeps its surrounding blanks (uri is trimmed)', () => {
  const c = { type: 'service', service: 'sp', op: 'dev', device: ' Room ' };
  assert.deepStrictEqual(rt(c), c);
  const m1 = F.actEmpty('service'); m1.op = 'dev'; m1.params = { device: '   ' };
  assert.strictEqual(F.actBuild(m1).a.device, undefined);   /* blank only: still absent */
  m1.op = 'play'; m1.params = { uri: ' spotify:x ' };
  assert.deepStrictEqual(F.actBuild(m1).a.uri, 'spotify:x');
});
t('service action unknown service / op / types -> JSON mode', () => {
  for (const c of [{ type: 'service', service: 'zz', op: 'next' }, { type: 'service', service: 'sp', op: 'zz' }, { type: 'service', service: 'sp', op: 'vol', step: 'x' },
    { type: 'service', service: 'sp', op: 'play', uri: 5 }, { type: 'service' }])
    assert(!F.actToForm(c).ok, JSON.stringify(c));
});
t('service form defaults + build', () => {
  const m1 = F.actEmpty('service'); assert.strictEqual(m1.service, 'sp'); assert.strictEqual(m1.op, 'next');
  m1.op = 'set'; m1.params = { value: ' 42 ', e: '' };
  assert.deepStrictEqual(F.actBuild(m1), { a: { type: 'service', service: 'sp', op: 'set', value: 42 }, errs: [] });
  m1.params = { value: 'x' };
  assert.deepStrictEqual(F.actBuild(m1).errs.map(x => x.f), ['value']);
});
t('service action check mirrors the firmware schema', () => {
  const f = a => F.actCheck(a).map(x => x.f);
  const ok = { type: 'service', service: 'sp', op: 'set', value: 10 };
  assert.deepStrictEqual(f(ok), []);
  assert.deepStrictEqual(f({ ...ok, value: 101 }), ['value']);
  assert.deepStrictEqual(f({ ...ok, value: 1.5 }), ['value']);
  assert.deepStrictEqual(f({ type: 'service', service: 'sp', op: 'set' }), ['value']);
  assert.deepStrictEqual(f({ ...ok, e: 'z' }), ['e']);
  assert.deepStrictEqual(f({ type: 'service', service: 'sp', op: 'play', uri: '' }), ['uri']);
  assert.deepStrictEqual(f({ type: 'service', service: 'sp', op: 'play', uri: 'x'.repeat(21) }), ['uri']);
  assert.deepStrictEqual(f({ type: 'service', service: 'sp', op: 'next', bogus: 1 }), ['']);
  assert.deepStrictEqual(f({ type: 'service', service: 'zz', op: 'next' }), ['service']);
  assert.deepStrictEqual(f({ type: 'service', service: 'sp', op: 'zz' }), ['op']);
});
t('dial model <-> JSON', () => {
  const d = { type: 'service_dial', service: 'sp', modes: [{ mode: 'volume', step: 4 }, { mode: 'pl', uris: ['a', 'b'] }] };
  const r = F.dialToForm(d); assert(r.ok);
  assert.deepStrictEqual(r.m.items.map(i => i.mode + (i.on ? '+' : '-')), ['volume+', 'pl+', 'track-']);
  assert.deepStrictEqual(F.dialBuild(r.m), { d, errs: [] });
  r.m.items[2].on = true; r.m.items.reverse();
  assert.deepStrictEqual(F.dialBuild(r.m).d.modes.map(x => x.mode), ['track', 'pl', 'volume']);   /* order = list order */
  assert.deepStrictEqual(F.dialToForm(undefined), { ok: true, m: { service: '', items: [] } });
  for (const bad of [{ type: 'service_dial', service: 'zz', modes: [] }, { type: 'x', service: 'sp', modes: [] }, { type: 'service_dial', service: 'sp', modes: [{ mode: 'zz' }] },
    { type: 'service_dial', service: 'sp', modes: [{ mode: 'track' }, { mode: 'track' }] }, { type: 'service_dial', service: 'sp', modes: [{ mode: 'volume', bogus: 1 }] },
    { type: 'service_dial', service: 'sp', modes: [], extra: 1 }, 5])
    assert(!F.dialToForm(bad).ok, JSON.stringify(bad));
  const e = F.dialEmpty('sp'); assert.strictEqual(e.items.length, 3);
  assert.deepStrictEqual(F.dialBuild(e).errs.map(x => x.f), ['modes']);   /* nothing enabled */
  e.items[1].on = true; e.items[1].params = { step: '500' };
  assert.deepStrictEqual(F.dialBuild(e).errs.map(x => x.f), ['volume.step']);
  assert.deepStrictEqual(F.dialBuild({ service: '', items: [] }), { d: undefined, errs: [] });
  assert.strictEqual(F.dialBuild({ service: 'zz', items: [] }).errs.length, 1);
});
t('press action beside a dial (REQ-0049)', () => {
  const use = (...modes) => F.dialPressUse(F.dialToForm(modes.length ? { type: 'service_dial', service: 'sp', modes: modes.map(mode => ({ mode })) } : undefined).m);
  assert.strictEqual(use(), '');
  assert.strictEqual(F.dialPressUse(F.dialEmpty('sp')), '');   /* nothing enabled */
  assert.strictEqual(use('volume'), 'free');
  assert.strictEqual(use('volume', 'pl'), 'mode');
});
console.log('test_action_form: ' + n + ' groups OK');
