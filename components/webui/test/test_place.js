// Tests for www/place.js (REQ-0070, REQ-0071, REQ-0072): what can be assigned, where it may go, and what putting, moving and taking away does to the settings.
// The services are those of the firmware (browser/services.json). Usage: node test_place.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const read = p => fs.readFileSync(path.join(__dirname, p), 'utf8');
const names = ['LOOK', 'named', 'fnList', 'setsOf', 'fnOfAction', 'fnOfTurn', 'slotFor', 'placeFn', 'placeSet', 'setKeys', 'setKnobs', 'clearSlot', 'swap', 'svcPlaces', 'groupTo', 'moveGroup', 'changes', 'firstProblem', 'getAt', 'posName', 'canon', 'catOf', 'NAME_MAX', 'LABEL_MAX', 'bytesOf', 'spotifyList', 'addLinks', 'playlistKnobs'];
const P = new Function(read('../www/place.js') + ';return {' + names.join() + '};')();
const html = read('../www/index.html'), icons = new Function(read('../www/icons.js') + ';return BUILTIN_ICONS;')();
const A = new Function(/\/\* ==ACTFORM-PURE-BEGIN== \*\/([\s\S]*?)\/\* ==ACTFORM-PURE-END== \*\//.exec(html)[1] + ';return {svcSet,actCheck,actToForm,actBuild,dialToForm,dialBuild,keysOf,keysText};')();
const svc = P.named([JSON.parse(read('browser/services.json'))]), fns = P.fnList(svc, 'cmd'), fn = id => fns.find(f => f.id === id);
A.svcSet(svc);
const sp = (op, more) => ({ type: 'service', service: 'spotify', op, ...more }), clone = x => JSON.parse(JSON.stringify(x));
const page = (keys = [], knobs = []) => ({ name: 'P', keys, knobs }), idx = l => l.map(x => x.index).sort((a, b) => a - b);
let n = 0; const t = (what, f) => { try { f(); n++; } catch (e) { console.error('FAIL: ' + what); throw e; } };

t('the list has everything that the firmware offers, once, with an icon that exists', () => {
  assert.strictEqual(new Set(fns.map(f => f.id)).size, fns.length); for (const f of fns) assert(icons[f.icon], f.id + ' ' + f.icon);
  for (const o of svc[0].ops) assert(fn('op:spotify:' + o.id), o.id); for (const m of svc[0].modes) assert(fn('dial:spotify:' + m.id), m.id);
  for (const k of ['ops', 'modes']) assert.deepStrictEqual(Object.keys(P.LOOK.spotify[k]).sort(), svc[0][k].map(x => x.id).sort(), 'LOOK has a name for every one and for nothing else');
  const types = new Set(fns.filter(f => f.t === 'k').map(f => f.action().type)); assert.deepStrictEqual([...types].sort(), ['http', 'mqtt', 'page', 'pc', 'script', 'service', 'wol']);
  for (const s of P.setsOf('cmd')) for (const id of [...s.keys.map(k => k[2]), ...s.knobs]) assert(fn(id), id);
});
t('a service that this page does not know is offered with the words of the firmware', () => {
  const l = P.fnList([{ id: 'lamp', name: 'Lamp', ops: [{ id: 'on', label: 'つける', inputs: ['key'], params: [] }], modes: [{ id: 'dim', label: '明るさ', kind: 'delta', params: [] }] }], 'ctrl');
  assert.strictEqual(l[0].name, 'つける'); assert(l.some(f => f.id === 'dial:lamp:dim')); assert.deepStrictEqual(P.catOf(l[0].cat, [{ id: 'lamp', name: 'Lamp' }])[0], 'Lamp');
  assert(P.slotFor(l[0], 'n', 'press').no, 'not for a knob, says the firmware');
});
t('what is put is recognized again; a form can show it', () => {
  for (const f of fns) if (f.t === 'k') { assert.strictEqual(P.fnOfAction(f.action()), f.id === 'pc:media' ? 'pc:media' : f.id); assert(A.actToForm(f.action()).ok, f.id); assert.deepStrictEqual(A.actBuild(A.actToForm(f.action()).m).a.type, f.action().type); }
    else if (f.id !== 'turn:pair') { const g = page(); assert.strictEqual(P.placeFn(g, 'n', 1, f, '', svc), 'turn'); assert.strictEqual(P.fnOfTurn(g.knobs[0]), ['turn:pczoom', 'turn:pctab'].includes(f.id) ? 'turn:pair' : f.id); }
  assert.strictEqual(P.fnOfTurn({ dial: { service: 'spotify', modes: [{ mode: 'volume' }, { mode: 'seek' }] } }), 'dials'); assert.strictEqual(P.fnOfTurn({ press: sp('next') }), ''); assert.strictEqual(P.fnOfTurn(undefined), '');
  assert.strictEqual(P.fnOfAction({ type: 'page', delta: 2 }), 'page:go'); assert.strictEqual(P.fnOfAction(undefined), ''); assert.strictEqual(P.fnOfAction({ type: 'new' }), 'new');
});
t('where a function may go', () => {
  const go = (id, t, s) => { const r = P.slotFor(fn(id), t, s || ''); return r.no ? 'no' : r; };
  assert.strictEqual(go('op:spotify:next', 'k'), 'key'); assert.strictEqual(go('dial:spotify:volume', 'k'), 'no'); assert.strictEqual(go('dial:spotify:volume', 'n'), 'turn'); assert.strictEqual(go('dial:spotify:volume', 'n', 'press'), 'no');
  assert.strictEqual(go('op:spotify:next', 'n'), 'press'); assert.strictEqual(go('op:spotify:next', 'n', 'turn'), 'no'); assert.strictEqual(go('op:spotify:next', 'n', 'cw'), 'cw'); assert.strictEqual(go('op:spotify:shuffle', 'n', 'cw'), 'no'); assert.strictEqual(go('op:spotify:now_playing', 'n'), 'no');
});
t('put on a key: the action and a look; the one before is gone', () => {
  const g = page([{ index: 3, bg: '#112233', label: 'Old', action: { type: 'wol', mac: 'x' } }]); P.placeFn(g, 'k', 3, fn('op:spotify:shuffle'), '', svc);
  assert.deepStrictEqual(g.keys, [{ index: 3, label: 'Shuffle', icon: 'builtin:shuffle', icon_color: '#4ade80', toggle: true, action: sp('shuffle') }]);
  P.placeFn(g, 'k', 4, fn('op:spotify:now_playing'), '', svc); assert.deepStrictEqual(g.keys[1], { index: 4, action: sp('now_playing') }, 'the cover takes the whole key');
  assert.notStrictEqual(fn('mqtt').action(), fn('mqtt').action(), 'nothing is shared between two keys');
});
t('put on a knob: turning and pressing are apart', () => {
  const g = page(); P.placeFn(g, 'n', 2, fn('op:spotify:next'), '', svc); assert.deepStrictEqual(g.knobs, [{ index: 2, label: 'Next', icon: 'builtin:skip-forward', icon_color: '#4ade80', press: sp('next') }]);
  P.placeFn(g, 'n', 2, fn('dial:spotify:volume'), '', svc); assert.deepStrictEqual(g.knobs, [{ index: 2, press: sp('next'), dial: { type: 'service_dial', service: 'spotify', modes: [{ mode: 'volume' }] } }]);
  P.placeFn(g, 'n', 2, fn('turn:page'), 'turn', svc); assert(!g.knobs[0].dial && g.knobs[0].cw.delta === 1 && g.knobs[0].press.op === 'next' && g.knobs[0].label === 'Page');
  P.placeFn(g, 'n', 2, fn('mqtt'), 'ccw', svc); assert.strictEqual(P.fnOfTurn(g.knobs[0]), 'turn:pair'); assert.strictEqual(g.knobs[0].label, 'Page', 'one direction does not change the look');
  P.clearSlot(g, 'n', 2, 'turn'); assert(!g.knobs[0].cw && g.knobs[0].press); P.clearSlot(g, 'n', 2, 'press'); assert.deepStrictEqual(g.knobs, []);
});
t('refused: nothing changes', () => { const g = page(), b = clone(g); assert(P.placeFn(g, 'k', 0, fn('dial:spotify:seek'), '', svc).no); assert.deepStrictEqual(g, b); });
t('swap, also between pages and with an empty place', () => {
  const a = page([{ index: 0, label: 'A' }, { index: 1, label: 'B' }]), b = page(); assert.strictEqual(P.swap({ page: a, t: 'k', i: 0 }, { page: a, t: 'k', i: 1 }), true); assert.deepStrictEqual([P.getAt(a, 'k', 0).label, P.getAt(a, 'k', 1).label], ['B', 'A']);
  assert.strictEqual(P.swap({ page: a, t: 'k', i: 0 }, { page: b, t: 'k', i: 7 }), false); assert.deepStrictEqual(a.keys, [{ index: 1, label: 'A' }]); assert.deepStrictEqual(b.keys, [{ index: 7, label: 'B' }]);
  const none = { name: 'old' }; P.swap({ page: b, t: 'k', i: 7 }, { page: none, t: 'k', i: 2 }); assert.strictEqual(none.keys[0].index, 2);   /* a page without a list */
});
t('sets stay inside the device', () => {
  const s = P.setsOf('cmd')[0]; for (let i = 0; i < 12; i++) { const k = P.setKeys(s, i); assert.strictEqual(new Set(k).size, 5); assert(k.every(x => x >= 0 && x < 12)); assert(P.setKnobs(s, i).every(x => x >= 1 && x <= 6)); }
  const g = page([{ index: 5, label: 'X', action: sp('pause') }], [{ index: 1, press: sp('pause') }]); assert.strictEqual(P.placeSet(g, 5, s, fns, svc), 2); assert.deepStrictEqual(idx(g.keys), [4, 5, 6, 7, 8]); assert.deepStrictEqual(idx(g.knobs), [1, 2, 3]); assert(!P.getAt(g, 'n', 1).press, 'what was there is gone as a whole');
  const e = page(); P.placeSet(e, 11, P.setsOf('ctrl')[2], fns, svc); assert.deepStrictEqual(e.keys.map(k => [k.index, k.label, k.action.keys.join()]), [[6, 'Copy', 'ctrl,c'], [7, 'Paste', 'ctrl,v'], [10, 'Undo', 'ctrl,z'], [11, 'Save', 'ctrl,s']]);
});
t('everything of a service together: the arrangement stays, nothing is lost', () => {
  const mk = () => page([{ index: 0, label: 'a', action: sp('prev') }, { index: 1, label: 'b', action: sp('next') }, { index: 4, label: 'c', action: sp('shuffle') }, { index: 6, label: 'x', action: { type: 'wol' } }, { index: 11, label: 'y', action: { type: 'wol' } }]);
  for (let to = 0; to < 12; to++) { const g = mk(), m = P.groupTo(g, 'k', 'spotify', 0, to); P.moveGroup(g, g, 'k', m); assert.strictEqual(g.keys.length, 5, 'to ' + to); assert.strictEqual(new Set(idx(g.keys)).size, 5); assert(g.keys.every(k => k.index >= 0 && k.index < 12));
    const at = l => g.keys.find(k => k.label === l).index; assert.strictEqual(at('b') - at('a'), 1); assert.strictEqual(at('c') - at('a'), 4); }
  const g = mk(), b = page([{ index: 1, label: 'z', action: sp('pause') }]), m = P.svcPlaces(g, 'k', 'spotify').map(i => [i, i]); P.moveGroup(g, b, 'k', m); assert.deepStrictEqual(idx(b.keys), [0, 1, 4]); assert.strictEqual(P.getAt(g, 'k', 1).label, 'z', 'what was in the way goes where the mover was');
  const k = page([], [{ index: 1, press: sp('next') }, { index: 3, dial: { service: 'spotify', modes: [] } }]); assert.deepStrictEqual(P.groupTo(k, 'n', 'spotify', 1, 6), [[1, 4], [3, 6]]);
  assert.deepStrictEqual(P.svcPlaces(page([{ index: 13, action: sp('next') }]), 'k', 'spotify'), [], 'a key that this picture does not have stays where it is');
});
t('the list of changes', () => {
  const say = x => x ? x.label : '空き', a = { pages: [page([{ index: 0, label: 'A' }])], brightness: 6 }, b = clone(a); assert.deepStrictEqual(P.changes(a, b, say), []);
  b.pages[0].keys[0] = { label: 'A', index: 0 }; assert.deepStrictEqual(P.changes(a, b, say), [], 'the order of the fields is no change'); delete b.pages[0].knobs; assert.deepStrictEqual(P.changes(a, b, say), []);
  b.pages[0].keys = [{ index: 0, label: 'A', bg: '#000001' }, { index: 5, label: 'B' }]; b.brightness = 3; b.pages[0].name = 'Q'; b.pages.push({ ...page(), name: 'New' });
  assert.deepStrictEqual(P.changes(a, b, say), ['ページの名前: P から Q', 'Q 1段目の1番: A の設定', 'Q 2段目の2番: 空き から B', 'ページ「New」を足した', '画面の明るさ']); assert.deepStrictEqual(P.changes(b, a, say).filter(x => /消した|足した/.test(x)), ['ページ「New」を消した']);
  const pg = (name, ...l) => ({ name, keys: l.map((label, index) => ({ index, label })) }), four = { pages: [pg('Home', 'a', 'b'), pg('Music', 'c'), pg('PC', 'd'), pg('House', 'e')] }, now = f => { const x = clone(four); f(x.pages); return P.changes(four, x, say); };
  assert.deepStrictEqual(now(l => l.shift()), ['ページ「Home」を消した']); assert.deepStrictEqual(now(l => l.splice(2, 1)), ['ページ「PC」を消した']);
  const bare = { pages: ['A', 'B', 'C'].map(name => ({ name, keys: [] })) }; assert.deepStrictEqual(P.changes(bare, { pages: [bare.pages[1], bare.pages[2]] }, say), ['ページ「A」を消した'], 'pages with nothing on them: by the name');
  assert.deepStrictEqual(now(l => { l.shift(); l[0].name = 'Play'; }), ['ページ「Home」を消した', 'ページの名前: Music から Play'], 'what is on a page tells as well');
  assert.deepStrictEqual(now(l => { l.shift(); l.push(pg('Page 4')); }), ['ページ「Home」を消した', 'ページ「Page 4」を足した']); assert.strictEqual(now(l => l.splice(0, 4, pg('X'))).length > 0, true);
});
t('what the device would refuse is found before it is sent, but only in what was changed', () => {
  const dial = d => { const r = A.dialToForm(d); return r.ok ? A.dialBuild(r.m).errs : []; }, find = (a, b) => P.firstProblem(a, b, A.actCheck, dial);
  const bad = { index: 2, action: { type: 'mqtt', topic: '' } }, old = { pages: [page([bad, { index: 3, action: { type: 'from-later' } }])] }; assert.strictEqual(find(old, clone(old)), null, 'as it was saved');
  const cur = clone(old); cur.pages[0].keys.push({ index: 5, action: { type: 'http', url: '' } }); assert.deepStrictEqual([find(old, cur).i, find(old, cur).slot], [5, 'key']);
  const k = clone(old); k.pages[0].knobs.push({ index: 4, dial: { type: 'service_dial', service: 'spotify', modes: [{ mode: 'volume', step: 99 }] } }); assert.strictEqual(find(old, k).slot, 'turn'); k.pages[0].knobs[0] = { index: 4, press: { type: 'script', fn: '' } }; assert.strictEqual(find(old, k).slot, 'press');
  const l = clone(old); l.pages[0].keys.push({ index: 6, label: 'あ'.repeat(16) }); assert(/47 バイト/.test(find(old, l).msg)); l.pages[0].keys[2].label = 'あ'.repeat(15); assert.strictEqual(find(old, l), null);
  for (const f of fns.filter(f => f.t === 'k')) { const c = clone(old); P.placeFn(c.pages[0], 'k', 9, f, '', svc); const p = find(old, c), form = A.actToForm(f.action()).m; assert.strictEqual(!!p, A.actCheck(f.action()).length > 0, f.id); assert(form); }
  /* the name of a page: 31 bytes; which page is meant also after another one is gone */
  const n = clone(old); n.pages[0].name = 'リビングの照明とエアコン'; assert.deepStrictEqual([find(old, n).p, find(old, n).t], [0, '']); assert(/名前が長すぎます/.test(find(old, n).msg)); assert.strictEqual(find(n, clone(n)), null); n.pages[0].name = 'x'.repeat(31); assert.strictEqual(find(old, n), null); n.pages[0].name += 'x'; assert(find(old, n));
  const two = { pages: [{ name: 'A', keys: [] }, { name: 'B', keys: [bad] }] }, one = { pages: [clone(two.pages[1])] }; assert.strictEqual(find(two, one), null);
  const limit = (re, file) => +re.exec(read('../../config/' + file))[1]; assert.strictEqual(P.NAME_MAX, limit(/name \(string <=(\d+)\)/, 'config_validate.c'));
});
t('the two directions of a knob keep what they do when they are to be changed one by one', () => {
  const pair = fns.find(f => f.id === 'turn:pair'), g = page([], [{ index: 4, label: 'Page', cw: { type: 'page', delta: 1 }, ccw: { type: 'page', delta: -1 } }, { index: 5, dial: { service: 'spotify', modes: [{ mode: 'volume' }] } }]), was = clone(g);
  P.placeFn(g, 'n', 4, pair, 'turn', svc); assert.deepStrictEqual(g, was); P.placeFn(g, 'n', 5, pair, 'turn', svc); assert(!P.getAt(g, 'n', 5) || !P.getAt(g, 'n', 5).dial);
  assert.deepStrictEqual(P.svcPlaces(page([], [{ index: 0, press: sp('next') }]), 'n', 'spotify'), [], 'a knob that there is not');
});
t('shortcuts as text', () => {
  for (const a of [{ type: 'pc', cmd: 'hotkey', keys: ['cmd', 'c'], target: 'later' }, { type: 'pc', cmd: 'run', id: 'x', target: 'later' }]) { const r = A.actToForm(a); assert(r.ok, a.cmd); assert.deepStrictEqual(A.actBuild(r.m).a, a, 'a field that the form does not know stays'); }
  for (const k of [['cmd', 'c'], ['ctrl', 'shift', 'tab'], ['cmd', '+'], ['+'], []]) assert.deepStrictEqual(A.keysOf(A.keysText(k)), k); assert.deepStrictEqual(A.keysOf('ctrl+shift+m'), ['ctrl', 'shift', 'm']); assert.deepStrictEqual(A.keysOf('cmd++'), ['cmd', '+']); assert.deepStrictEqual(A.keysOf(' ctrl + '), ['ctrl'], 'not finished yet');
  const c = read('../../pclink/pl_proto.c'), list = /static const char \*const names\[\] = \{([\s\S]*?)\};/.exec(c.slice(c.indexOf('static bool hotkey_name_ok')))[1].match(/"([^"]+)"/g).map(x => x.slice(1, -1));
  const ok = k => !A.actCheck({ type: 'pc', cmd: 'hotkey', keys: [k] }).length; for (const k of [...list, 'F12', 'f1', 'm', '/', 'あ']) assert(ok(k), k); for (const k of ['f13', 'f0', 'escape', '', 'ab']) assert(!ok(k), k); assert(A.actCheck({ type: 'pc', cmd: 'hotkey', keys: Array(7).fill('a') }).length);
});
t('share links of playlists and albums', () => {
  const id = '37i9dQZF1DXcBWIGoYBM5M', uri = 'spotify:playlist:' + id;
  for (const x of ['https://open.spotify.com/playlist/' + id + '?si=abc', 'https://open.spotify.com/intl-ja/playlist/' + id, 'open.spotify.com/embed/playlist/' + id + '/', 'http://open.spotify.com/user/me/playlist/' + id + '#x', uri, 'spotify:user:me:playlist:' + id, ' ' + uri + '\n']) assert.strictEqual((P.spotifyList(x) || {}).uri, uri, x);
  assert.strictEqual(P.spotifyList('https://open.spotify.com/album/' + id).kind, 'アルバム');
  for (const x of ['', 'https://open.spotify.com/track/' + id, 'https://open.spotify.com.evil.example/playlist/' + id, 'https://evil.example/open.spotify.com/playlist/' + id, uri + 'x', 'javascript:alert(1)', 'https://open.spotify.com/user/a?b=/playlist/' + id, 'https://spotify.link/abc']) assert.strictEqual(P.spotifyList(x), null, x);
  const a = P.addLinks([], uri + ' https://open.spotify.com/album/' + id, 8); assert.deepStrictEqual(a, { list: [uri, 'spotify:album:' + id], err: '' });
  for (const [l, text, max] of [[a.list, 'open.spotify.com/playlist/' + id, 8], [a.list, 'nope', 8], [a.list, '  ', 8], [a.list, 'spotify:playlist:' + 'a'.repeat(22), 2]]) { const r = P.addLinks(l, text, max); assert(r.err); assert.deepStrictEqual(r.list, l, 'as it was'); }
  const m = { mode: 'playlist' }, cfg = { pages: [page(), page([], [{ index: 5, dial: { service: 'spotify', modes: [{ mode: 'volume' }, m] } }, { index: 6, press: sp('next') }])] }; assert.deepStrictEqual(P.playlistKnobs(cfg), [{ p: 1, i: 5, mode: m }]); assert.strictEqual(P.playlistKnobs(cfg)[0].mode, m);
  assert.deepStrictEqual(P.playlistKnobs({ pages: [{ name: 'x' }] }), []);
});
console.log('test_place: ' + n + ' groups OK');
