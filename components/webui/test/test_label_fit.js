// REQ-0057: the labels in the preview of the Web UI (www/index.html) have the size and the line breaks that the firmware gives them.
// Usage: node test_label_fit.js <label_fit_cli> (built by run_host_test.sh from render_text.c)
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert'), { spawnSync } = require('child_process');
const html = fs.readFileSync(path.join(__dirname, '../www/index.html'), 'utf8');
const pure = html.match(/\/\* ==LABELFIT-PURE-BEGIN==[\s\S]*?\/\* ==LABELFIT-PURE-END== \*\//);
assert(pure, 'LABELFIT-PURE block');
const { FIT_PX, FIT_LH, FIT_W, FIT_SIZE, labelFit } = new Function(pure[0] + ';return {FIT_PX,FIT_LH,FIT_W,FIT_SIZE,labelFit};')();
assert(FIT_W.length === 7 && FIT_W.every(w => /^[0-9a-z]{97}$/.test(w)) && FIT_LH.length === 7, 'a width for every character in every size');

/* labels as people write them, then made-up ones: words, long words, runs of spaces, line breaks, Japanese */
let seed = 1;
const rnd = n => (seed = Math.imul(seed, 1103515245) + 12345 & 0x7fffffff, (seed >> 12) % n);
const pick = a => a[rnd(a.length)];
const words = ['Meeting', 'SmartHome', 'Dimmer', 'PC', 'Mute', 'Living', 'Room', 'a', 'I', 'WWWWW', 'Unbelievable', 'Play/Pause', 'Vol', '-', '+', '21°C', '•', 'gjpqy',
  'リビング', '照明', 'サーバールーム', 'エアコン、', 'つけて。', '（弱）', 'PC照明', 'é', 'Ünal', '(on)', '100%', '~', '...'];
const jobs = [];
for (const t of ['Meeting', 'SmartHome', 'Dimmer', 'Volume', 'Repeat', 'PC Mute', 'NOT PAIRED', '', ' ', '\n', 'a\n\nb\n\n'])
  for (const [w, h] of [[76, 76], [46, 74], [76, 16], [46, 48]]) for (let s = 0; s < 7; s++) jobs.push([s, w, h, t]);
for (let i = 0; i < 6000; i++) {
  let t = '';
  for (let n = 1 + rnd(8); n > 0; n--) t += pick(words) + pick([' ', ' ', ' ', '', '  ', '\n']);
  while (Buffer.byteLength(t) > 47) t = [...t].slice(0, -1).join('');   /* the longest label the config accepts */
  jobs.push([rnd(7), pick([76, 46, 73, 30, 8]), pick([76, 74, 48, 16, 5]), t]);
}
const input = FIT_LH.join(' ') + '\n' + FIT_W.map(w => [...w].map(c => parseInt(c, 36)).join(' ')).join('\n') + '\n' +
  jobs.map(([s, w, h, t]) => `${s} ${w} ${h} ${Buffer.byteLength(t)}\n${t}\n`).join('');
const r = spawnSync(process.argv[2], { input, maxBuffer: 1 << 26 });
assert.strictEqual(r.status, 0, 'label_fit_cli: ' + r.stderr);
let at = 0, cut = 0;
const small = new Set();
for (const [s, w, h, t] of jobs) {
  const nl = r.stdout.indexOf(10, at), [size, lines, len] = r.stdout.toString('latin1', at, nl).split(' ').map(Number);
  const text = r.stdout.toString('utf8', nl + 1, nl + 1 + len);
  at = nl + 1 + len + 1;
  const f = labelFit(t, s, w, h), what = JSON.stringify([s, w, h, t]);
  assert.deepStrictEqual([f.px, f.lines.length, f.lines.join('\n')], [FIT_PX[size], lines, text], what);
  assert.strictEqual(f.lh, FIT_LH[size], what);
  small.add(size); if (text.includes('...')) cut++;
}
assert(small.size === 7 && cut > 100, 'the jobs have every size and reach the cut');

/* the preview: where the text is, in a document that only remembers what was set */
const render = fs.readFileSync(path.join(__dirname, '../../render/render.c'), 'utf8');
const edge = n => Number(render.match(new RegExp('#define ' + n + ' (\\d+)'))[1]);
const [KEY_EDGE, SIDE_EDGE, SIDE_EDGE_Y] = ['KEY_EDGE', 'SIDE_EDGE', 'SIDE_EDGE_Y'].map(edge);
assert(/#define NAME RT_SIZES\n/.test(render), 'a label of the user keeps its size');
const el = () => ({ style: {}, kids: [], appendChild(c) { this.kids.push(c); } });
const src = n => html.match(new RegExp('function ' + n + '\\([\\s\\S]*?\\n(?=function |/\\*|const )'))[0];
const { drawLabel, builtinView, knownIcon } = new Function('document', 'BUILTIN_ICONS', pure[0] + html.match(/==ICON-PURE-BEGIN==[^\n]*\n([\s\S]*?)\/\* ==ICON-PURE-END== \*\//)[1] +
  src('drawLabel') + src('builtinView') + ';return {drawLabel,builtinView,knownIcon};')({ createElement: el }, { play: '<path d="M0 0" />' });
const px = v => parseInt(v, 10), num = o => ({ t: o.textContent, size: px(o.style.fontSize), lh: px(o.style.lineHeight) });
const draw = (k, side) => { const d = el(); drawLabel(d, k, side); return d.kids.map(s => ({ ...num(s), left: px(s.style.left) + 2, w: px(s.style.width), top: px(s.style.top) + 2, color: s.style.color })); };
const fits = (t, size, w, h) => { const f = labelFit(t, size, w, h); return { t: f.lines.join('\n'), size: f.px, lh: f.lh, n: f.lines.length }; };
for (const side of [false, true]) for (const label_pos of ['top', 'center', 'bottom', undefined]) for (const label_size of ['small', 'medium', 'large', undefined])
  for (const label of ['A', 'SmartHome', 'Living Room Ceiling Light', 'リビングの照明']) {
    const [W, x, y] = side ? [60, SIDE_EDGE, SIDE_EDGE_Y] : [90, KEY_EDGE, KEY_EDGE], h = 90 - 2 * y;
    const f = fits(label, { small: 2, medium: 5, large: 6 }[label_size || (side ? 'small' : 'medium')], W - 2 * x, h), th = f.n * f.lh;
    assert.deepStrictEqual(draw({ label, label_pos, label_size }, side), [{ t: f.t, size: f.size, lh: f.lh, left: x, w: W - 2 * x,
      top: y + ({ top: 0, bottom: h - th }[label_pos] ?? Math.trunc((h - th) / 2)), color: '#fff' }], JSON.stringify([side, label_pos, label_size, label]));
  }
/* an on/off key without an icon: below the dot; as far from the bottom, for a label in the middle to stay there (render_surface) */
const ROW = edge('STATE_ROW');
assert(/const bool row = sf->state != CONFIG_STATE_NONE && !icon_src;/.test(render) && /end = row && sf->pos == CONFIG_LABEL_CENTER \? STATE_ROW : KEY_EDGE;/.test(render), 'the box of the label is that of the device');
for (const label_pos of ['top', 'center', 'bottom', undefined]) for (const label of ['Shuffle', 'Living Room Ceiling Light']) {
  const h = 90 - ROW - (/top|bottom/.test(label_pos) ? KEY_EDGE : ROW), f = fits(label, 5, 90 - 2 * KEY_EDGE, h), th = f.n * f.lh;
  const at = { t: f.t, size: f.size, lh: f.lh, left: KEY_EDGE, w: 90 - 2 * KEY_EDGE, top: ROW + ({ top: 0, bottom: h - th }[label_pos] ?? Math.trunc((h - th) / 2)), color: '#fff' };
  assert.deepStrictEqual(draw({ label, label_pos, toggle: true }, false), [at]);
  assert.deepStrictEqual(draw({ label, label_pos, toggle: true, icon: 'a.rgb565' }, false), draw({ label, label_pos }, false), 'on a picture: like every other key');
}
assert.strictEqual(draw({ label: 'x', label_color: '#123456' }, true)[0].color, '#123456');
for (const k of [undefined, {}, { label: '' }]) assert.deepStrictEqual(draw(k, false), [], 'nothing to show');
/* a side screen: the first line on its own, the rest below it (draw_side_text) */
const two = draw({ label: 'Vol\nDesk' }, true);
assert.deepStrictEqual(two.map(s => [s.t, s.size, s.top]), [['Vol', 14, SIDE_EDGE_Y], ['Desk', 14, SIDE_EDGE_Y + 16 + 2 + Math.trunc((90 - 2 * SIDE_EDGE_Y - 18 - 16) / 2)]]);
assert.strictEqual(draw({ label: 'Vol\nDesk' }, false)[0].t, 'Vol\nDesk', 'a key: one text');
/* a part that is not whole there: one text in the middle */
assert.deepStrictEqual(draw({ label: 'Volume\nDesk', label_pos: 'top' }, true).map(s => [s.t, s.top]), [['Volu\nme\nDesk', SIDE_EDGE_Y + Math.trunc((74 - 48) / 2)]]);
/* runs of spaces: the device keeps them only on a key */
assert.deepStrictEqual([draw({ label: 'A  B', label_size: 'small' }, true)[0].t, draw({ label: 'A  B' }, false)[0].t], ['A B', 'A  B']);
/* with a built-in icon (draw_icon_key, draw_icon_side) */
const texts = (label, size) => builtinView({ icon: 'builtin:play', label }, size).kids.map(num);
assert(/static void draw_icon_key\([^)]*\)\n\{(?:(?!\n\}).|\n(?!\}))*sf->w - 2 \* KEY_EDGE/.test(render), 'the widths below are those of the device');
assert(/const int below = KEY_EDGE \+ BUILTIN_ICON_LARGE, room = sf->h - KEY_EDGE - below;/.test(render) && /name_h\(label, RT_14, w, room\) > lh/.test(render), 'and the heights');
const icon1 = (label, w, h) => { const f = fits(label, 2, w, h); return { t: f.t, size: f.size, lh: 16 }; };
for (const label of ['Play', 'Desk light', 'Living Room', 'Conversation', 'Conversations about it'])
  assert.deepStrictEqual(texts(label, 40), [icon1(label, 90 - 2 * KEY_EDGE, 90 - 2 * KEY_EDGE - 40)]);
assert.deepStrictEqual(texts('', 40), []);
/* two lines stand closer: the class moves the icon up */
const cls = label => builtinView({ icon: 'builtin:play', label }, 40).className;
assert.deepStrictEqual([cls('Play'), cls('SmartHome')], ['bi nm', 'bi nm l2']);
/* names of one word are whole wherever the device puts them: box of the text, size (render.c) */
for (const name of ['Volume', 'Dimmer', 'Repeat', 'Speaker', 'Shuffle', 'Playlist', 'SmartHome', 'Brightness'])
  for (const [what, size, w, h] of [['key', 5, 76, 76], ['key, icon', 2, 76, 36], ['side', 2, 46, 74], ['side, medium', 5, 46, 74], ['side, icon', 2, 46, 48],
    ['side, value and bar', 2, 46, 44], ['side, value and bar, medium', 3, 46, 44], ['side, value and upright bar', 2, 37, 52]]) {
    if (what === 'side, value and bar, medium' && name.length > 8) continue;   /* longer ones of that size move while the knob is used (REQ-0058) */
    const f = labelFit(name, size, w, h);
    assert(f.whole && f.lines.join('') === name && (what === 'side, medium' || f.lines.every(l => l.length > 1)), what + ': ' + JSON.stringify(f.lines));
  }
const sideText = label => texts(label, 26).map(o => [o.t, o.size, o.lh]);
assert.deepStrictEqual(sideText('Volume'), [['Volu\nme', 14, 16]]);
for (const [label, t] of [['Play/Pause', 'Play/\nPause'], ['Up/Down', 'Up/\nDown'], ['On/Off', 'On/\nOff']]) assert.deepStrictEqual(sideText(label), [[t, 14, 16]], label + ': broken after the "/"');
assert.deepStrictEqual(sideText('Left room/Right side'), [['Left\nroom/\nRigh...', 14, 16]], 'three lines, the rest is cut');
assert.deepStrictEqual(sideText('SmartHome/PC'), [['Smart\nHome\n/PC', 14, 16]], 'whole only without a line of its own for what is before the "/"');
assert.deepStrictEqual(sideText('A/C Living Room')[0][0].replace(/\n/g, ''), 'A/CLivingRoom', 'no dots');
/* render.c has no test of its own: the places that the boxes above are for */
for (const c of [/room = bottom - line_h\(nsz\) - SIDE_EDGE_Y;/, /nsz <= RT_20 \|\|/, /KEY_EDGE, below, w, room, LV_TEXT_ALIGN_CENTER/, /enough = rt_px\[size\] \+ 2;/])
  assert(c.test(render), 'render.c: ' + c + ' changed: check the boxes in this test');
assert.deepStrictEqual(sideText('A/B'), [['A/B', 14, 16]], 'short enough for one line');
/* an icon name that this firmware does not have: a plain label, like on the device */
assert(knownIcon('builtin:play') && !knownIcon('builtin:from-a-newer-firmware') && !knownIcon('') && !knownIcon(undefined) && !knownIcon('a.rgb565'));

/* the address of the font has the checksum of its content: the browser keeps the file for a year */
const sum = require('crypto').createHash('sha256').update(fs.readFileSync(path.join(__dirname, '../www/label.woff2'))).digest('hex').slice(0, 8);
assert(html.includes('font-display:swap;src:url(label.woff2?v=' + sum + ')'), 'label.woff2 changed: write ?v=' + sum + ' in index.html (and the text does not wait for the font)');

/* speed: the whole preview (12 keys, 6 side screens) is far below a frame (16 ms) */
const t0 = process.hrtime.bigint();
for (let i = 0; i < 200; i++) for (let j = 0; j < 18; j++) labelFit(jobs[(i * 18 + j) % jobs.length][3], 5, 76, 76);
const ms = Number(process.hrtime.bigint() - t0) / 1e6 / 200;
assert(ms < 16, 'layout of 18 labels: ' + ms + ' ms');
console.log('test_label_fit: ' + jobs.length + ' labels as in the firmware, 18 labels in ' + ms.toFixed(2) + ' ms');
