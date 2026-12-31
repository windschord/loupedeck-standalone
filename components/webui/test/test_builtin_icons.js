// Tests for the built-in icons of the Web UI (REQ-0040): www/icons.js has the same names as the firmware, and the functions of
// www/index.html that show and store them. Usage: node test_builtin_icons.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const read = p => fs.readFileSync(path.join(__dirname, '..', p), 'utf8');
const html = read('www/index.html'), icons = new Function(read('www/icons.js') + ';return BUILTIN_ICONS;')();
const pure = html.match(/==ICON-PURE-BEGIN==[^\n]*\n([\s\S]*?)\/\* ==ICON-PURE-END== \*\//);
assert(pure, 'ICON-PURE block');
const { builtinName, builtinSvg, iconFields } = new Function('BUILTIN_ICONS', pure[1] + ';return {builtinName,builtinSvg,iconFields};')(icons);

const names = [...read('../render/builtin_icons_data.c').matchAll(/^ {4}\{ "([^"]+)", /gm)].map(m => m[1]);
assert(names.length > 50);
assert.deepStrictEqual(Object.keys(icons), names, 'same icons as the firmware');
assert(names.every(n => /^[a-z0-9-]{1,32}$/.test(n)), 'names the config accepts');
assert(Object.values(icons).every(v => /^(<(path|rect|circle|line|polyline|polygon|ellipse) [^<>]*\/>)+$/.test(v)), 'only shapes');
assert(html.indexOf('<script src="icons.js">') < html.indexOf("const $=id"), 'loaded before it is used');

assert.strictEqual(builtinName('builtin:play'), 'play');
for (const v of ['play.rgb565', '', undefined, null, 5]) assert.strictEqual(builtinName(v), '');
const svg = builtinSvg('builtin:play', 40, '#4ADE80');
assert(svg.startsWith('<svg width="40"') && svg.includes('stroke="#4ADE80"') && svg.includes(icons.play));
for (const v of ['builtin:nope', 'builtin:constructor', 'builtin:__proto__', 'builtin:<b>', 'play.rgb565', '']) assert.strictEqual(builtinSvg(v, 40, '#ffffff'), '', String(v));
for (const c of ['red', '#fff', '"><img src=x>', undefined]) assert.strictEqual(builtinSvg('builtin:play', 40, c), '', String(c));

assert.deepStrictEqual(iconFields('', '#ff0000', '#ffffff'), {});
assert.deepStrictEqual(iconFields('a.rgb565', '#ff0000', '#ffffff'), { icon: 'a.rgb565' });
assert.deepStrictEqual(iconFields('builtin:play', '#ff0000', '#ffffff'), { icon: 'builtin:play', icon_color: '#ff0000' });
assert.deepStrictEqual(iconFields('builtin:play', '#ffffff', '#ffffff'), { icon: 'builtin:play' });
assert.deepStrictEqual(iconFields('', '#ff0000', '#ffffff', true), { icon_color: '#ff0000', toggle: true }, 'the colour for "on" without an icon');
assert(!('toggle' in iconFields('builtin:play', '#ff0000', '#ffffff', false)));

// REQ-0042: the preview of an on/off key has the icon and the label where every other key has them
const element = () => ({ style: {}, kids: [], appendChild(c) { this.kids.push(c); } });
const builtinView = new Function('document', 'builtinSvg', html.match(/\/\* ==LABELFIT-PURE-BEGIN==[\s\S]*?\/\* ==LABELFIT-PURE-END== \*\//)[0] + html.match(/function builtinView\([\s\S]*?return d;\}/)[0] + ';return builtinView;')({ createElement: element }, builtinSvg);
const key = { icon: 'builtin:play', label: 'Play', icon_color: '#4ADE80' };
assert.deepStrictEqual(JSON.stringify(builtinView({ ...key, toggle: true }, 40)), JSON.stringify(builtinView(key, 40)));
assert.deepStrictEqual(builtinView(key, 40).kids.map(l => l.textContent), ['Play']);
assert(!/「--」/.test(html), 'the state is never told by a text');
assert(/if\(k&&knownIcon\(k\.icon\)\)\{d\.appendChild\(builtinView\(k,40\)\)/.test(html), 'one size for every key');

// setIcon(): a name that is not in the list is kept (a <select> ignores such a value)
const setIcon = new Function('document', html.match(/function setIcon\([^\n]*/)[0] + ';return setIcon;')({ createElement: () => ({}) });
const select = { opts: ['', 'builtin:play'], v: '', get value() { return this.v; }, set value(x) { this.v = this.opts.includes(x) ? x : ''; }, appendChild(o) { this.opts.push(o.value); } };
setIcon(select, 'builtin:play'); assert(select.value === 'builtin:play' && select.opts.length === 2);
setIcon(select, 'builtin:from-a-newer-firmware'); assert(select.value === 'builtin:from-a-newer-firmware' && select.opts.length === 3);
setIcon(select, ''); assert(select.value === '' && select.opts.length === 3);
assert(!/\$\('k?icon'\)\.value=(?!'')/.test(html), 'only setIcon() sets the icon lists');
for (const id of ['icon', 'kicon']) assert(new RegExp("method:'DELETE'[^\\n]*\\$\\('" + id + "'\\)\\.value='';await loadIcons\\(\\)").test(html), id + ': a deleted icon does not stay selected');

assert(read('www/icons.js').includes('Copyright (c) 2026 Lucide Icons') && read('www/icons.js').includes('Copyright (c) 2013-present Cole Bemis'), 'licence notice');
console.log('builtin icons: ' + names.length + ' icons OK');
