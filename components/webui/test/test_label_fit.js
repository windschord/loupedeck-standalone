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
assert(small.size === 7 && cut > 100, 'the jobs reach every size and the cut');

/* the preview: where the text is, in a document that only remembers what was set */
const labelView = new Function('document', pure[0] + html.match(/function labelView\(k,side\)\{[\s\S]*?return s;\}\n/)[0] + ';return labelView;')
  ({ createElement: () => ({ style: {} }) });
const box = (k, side) => { const s = labelView(k, side), px = v => parseInt(v, 10); return { t: s.textContent, size: px(s.style.fontSize), left: px(s.style.left) + 2, w: px(s.style.width),
  top: px(s.style.top) + 2, bottom: px(s.style.top) + 2 + s.textContent.split('\n').length * px(s.style.lineHeight), color: s.style.color }; };
for (const side of [false, true]) for (const label_pos of ['top', 'center', 'bottom', undefined]) for (const label of ['A', 'SmartHome', 'Living Room Ceiling Light', 'リビングの照明']) {
  const b = box({ label, label_pos, label_size: 'large' }, side), W = side ? 60 : 90, x = side ? 6 : 5, y0 = side ? 7 : 5;
  assert(b.left >= x && b.left + b.w <= W - x && b.top >= y0 && b.bottom <= 85, 'inside the visible part: ' + JSON.stringify([side, label_pos, label, b]));
}
assert.deepStrictEqual(box({ label: 'SmartHome', label_size: 'small' }, false).t, 'SmartHome');
assert.strictEqual(box({ label: 'Music' }, false).size, 20, 'a key: medium unless set');
assert.strictEqual(box({ label: 'Page' }, true).size, 14, 'a side screen: small unless set');
assert.strictEqual(box({ label: 'x', label_color: '#123456' }, true).color, '#123456');
assert(box({ label: 'a', label_pos: 'top' }, false).top < box({ label: 'a' }, false).top && box({ label: 'a' }, false).top < box({ label: 'a', label_pos: 'bottom' }, false).top);
for (const k of [undefined, {}, { label: '' }]) assert.strictEqual(labelView(k, false).textContent, undefined, 'nothing to show');

/* speed: the whole preview (12 keys, 6 side screens) is far below a frame (16 ms) */
const t0 = process.hrtime.bigint();
for (let i = 0; i < 200; i++) for (let j = 0; j < 18; j++) labelFit(jobs[(i * 18 + j) % jobs.length][3], 5, 76, 76);
const ms = Number(process.hrtime.bigint() - t0) / 1e6 / 200;
assert(ms < 16, 'layout of 18 labels: ' + ms + ' ms');
assert(/font-display:swap;src:url\(label\.woff2\)/.test(html), 'the text does not wait for the font');
console.log('test_label_fit: ' + jobs.length + ' labels as in the firmware, 18 labels in ' + ms.toFixed(2) + ' ms');
