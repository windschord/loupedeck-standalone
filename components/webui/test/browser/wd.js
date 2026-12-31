// A small WebDriver client (W3C) for the browser tests of the page: only what node has, no packages. It drives the real browser through
// its own driver (chromedriver, safaridriver, geckodriver).
'use strict';
const { spawn } = require('child_process');
const EL = 'element-6066-11e4-a52e-4f735466cecf', wait = ms => new Promise(r => setTimeout(r, ms));
const BROWSERS = {
  chrome: { cmd: (process.env.CHROMEWEBDRIVER ? process.env.CHROMEWEBDRIVER + '/' : '') + 'chromedriver', args: p => ['--port=' + p], caps: { browserName: 'chrome', 'goog:chromeOptions': { args: ['--headless=new', '--no-sandbox', '--force-color-profile=srgb'] } } },
  safari: { cmd: 'safaridriver', args: p => ['-p', String(p)], caps: { browserName: 'safari' } },
  firefox: { cmd: (process.env.GECKOWEBDRIVER ? process.env.GECKOWEBDRIVER + '/' : '') + 'geckodriver', args: p => ['--port', String(p)], caps: { browserName: 'firefox', 'moz:firefoxOptions': { args: ['-headless'] } } },
};
async function open(name, port = 9515) {
  const b = BROWSERS[name], p = spawn(b.cmd, b.args(port), { stdio: 'inherit' }), base = 'http://localhost:' + port;
  const call = async (method, path, body) => {
    const r = await fetch(base + path, { method, headers: { 'Content-Type': 'application/json' }, body: body === undefined ? undefined : JSON.stringify(body) }), j = await r.json();
    if (!r.ok) throw new Error(method + ' ' + path + ': ' + j.value.error + ': ' + j.value.message); return j.value;
  };
  for (let i = 0; ; i++) { try { await call('GET', '/status'); break; } catch (e) { if (i > 50) throw e; await wait(200); } }
  const s = await call('POST', '/session', { capabilities: { alwaysMatch: b.caps } }), sp = '/session/' + s.sessionId;
  const act = (type, id, actions, more) => call('POST', sp + '/actions', { actions: [{ type, id, ...more, actions }] });
  const d = {
    version: s.capabilities.browserName + ' ' + s.capabilities.browserVersion + ' (' + s.capabilities.platformName + ')',
    go: url => call('POST', sp + '/url', { url }),
    js: (script, ...args) => call('POST', sp + '/execute/sync', { script, args }),
    size: (width, height) => call('POST', sp + '/window/rect', { width, height }),
    find: async css => (await call('POST', sp + '/element', { using: 'css selector', value: css }))[EL],
    // Safari on a machine without a screen gives an empty window; the picture of an element is drawn anew there
    shot: async () => name === 'safari' ? call('GET', sp + '/element/' + await d.find('body') + '/screenshot') : call('GET', sp + '/screenshot'),
    // the middle of what css names, where it can be seen
    mid: css => d.js('const e=document.querySelector(arguments[0]);if(!e)throw new Error("no "+arguments[0]);const v=e.getBoundingClientRect(),o=document.elementFromPoint(v.x+v.width/2,v.y+v.height/2);if(!o||!e.contains(o))e.scrollIntoView({block:"center"});const r=e.getBoundingClientRect();return [Math.round(r.x+r.width/2),Math.round(r.y+r.height/2)];', css),
    mouse: list => act('pointer', 'mouse', list, { parameters: { pointerType: 'mouse' } }),
    touch: list => act('pointer', 'finger', list, { parameters: { pointerType: 'touch' } }),
    keys: list => act('key', 'keyboard', list),
    move: (p, duration = 0) => ({ type: 'pointerMove', duration, x: p[0], y: p[1], origin: 'viewport' }), down: { type: 'pointerDown', button: 0 }, up: { type: 'pointerUp', button: 0 }, pause: duration => ({ type: 'pause', duration }),
    async click(css) { const p = await d.mid(css); await d.mouse([d.move(p), d.down, d.up]); },
    // press, move there in steps like a hand, stay a moment; hold: do not let go
    async drag(from, to, hold) { const a = await d.mid(from), b = await d.mid(to), step = [.1, .4, .8, 1].map(t => d.move([Math.round(a[0] + (b[0] - a[0]) * t), Math.round(a[1] + (b[1] - a[1]) * t)], 60)); await d.mouse([d.move(a), d.down, ...step, d.pause(60), ...(hold ? [] : [d.up])]); },
    async close() { try { await call('DELETE', sp); } finally { p.kill(); } },
  };
  return d;
}
module.exports = { open, wait };
