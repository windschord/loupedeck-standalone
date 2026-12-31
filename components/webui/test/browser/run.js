// The Web UI in a real browser (REQ-0070): served as the device serves it (device.js), driven through the browser's own driver (wd.js).
// Usage: node run.js chrome|safari|firefox [directory for pictures]
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert'), { open, wait } = require('./wd.js'), { start } = require('./device.js');
const name = process.argv[2], dir = process.argv[3], tests = [], t = (what, f) => tests.push([what, f]);
fs.readdirSync(__dirname).filter(f => /^test_.*\.js$/.test(f)).sort().forEach(f => require('./' + f)(t, assert, wait));
(async () => {
  const dev = await start(8123), d = await open(name); let bad = 0; console.log('browser: ' + d.version);
  // LOG_SHOTS=1: also as text in the log, for a reader who cannot get at the files
  const shot = async n => { if (!dir) return; await wait(400); const b = await d.shot(); fs.mkdirSync(dir, { recursive: true }); fs.writeFileSync(path.join(dir, name + '-' + n + '.png'), Buffer.from(b, 'base64'));
    if (process.env.LOG_SHOTS) { console.log('SHOT ' + name + '-' + n); for (let i = 0; i < b.length; i += 4000) console.log('B64 ' + b.slice(i, i + 4000)); console.log('ENDSHOT'); } };
  const ui = { ...d, name, shot, dev, text: css => d.js('const e=document.querySelector(arguments[0]);return e?e.textContent:null', css), n: css => d.js('return document.querySelectorAll(arguments[0]).length', css),
    // the page from the start, with these settings
    async fresh(config, o = {}) { const n = require('./device.js').example(); dev.config = config || n; dev.puts.length = 0; dev.tests.length = 0; await d.size(o.w || 1280, o.h || 900); await d.go(dev.url); for (let i = 0; !await d.js('return typeof cfg==="object"&&!cfg.unloaded&&document.querySelectorAll(".deck .cell").length===18&&document.querySelectorAll("#fns .fn").length>9'); i++) { if (i > 100) throw new Error('the page did not get ready'); await wait(50); } },
    async until(css) { for (let i = 0; ; i++) { if (await ui.n(css)) return; if (i > 60) throw new Error('never there: ' + css); await wait(50); } } };
  try { for (const [what, f] of tests) { const at = Date.now(); try { await f(ui); console.log('ok   ' + what + ' (' + (Date.now() - at) + ' ms)'); } catch (e) { bad++; console.log('FAIL ' + what + ': ' + String(e.stack || e).split('\n').slice(0, 6).join(' | ')); await shot('fail-' + bad).catch(() => {}); } } } finally { await d.close().catch(() => {}); dev.close(); }
  console.log(bad ? bad + ' of ' + tests.length + ' FAILED' : tests.length + ' OK'); process.exit(bad ? 1 : 0);
})().catch(e => { console.error(e); process.exit(1); });
