// A stand-in for the device: the files of www/ with the headers of webui.c, and an API that keeps the settings in memory. Everything comes from
// this one address over plain http, and a policy makes the browser refuse whatever comes from anywhere else, as if there were no internet.
// By hand: node device.js [port], then open http://localhost:8123/
'use strict';
const http = require('http'), fs = require('fs'), path = require('path');
const www = path.join(__dirname, '../../www'), TYPE = { html: 'text/html; charset=utf-8', js: 'text/javascript; charset=utf-8', woff2: 'font/woff2' };
const spotify = JSON.parse(fs.readFileSync(path.join(__dirname, 'services.json'), 'utf8'));   // from the firmware, see components/spotify/test/describe_cli.c
const sp = (op, more) => ({ type: 'service', service: 'spotify', op, ...more }), key = (index, icon, label, icon_color, action, more) => ({ index, label, icon: 'builtin:' + icon, icon_color, action, ...more });
const dial = (...modes) => ({ type: 'service_dial', service: 'spotify', modes }), mq = topic => ({ type: 'mqtt', topic, payload: 'toggle' });
const G = '#4ade80', B = '#60a5fa', Y = '#fbbf24', W = '#d4d4d8';
const example = () => ({
  format: 1, brightness: 6, active_page: 0, mqtt: { uri: 'mqtt://192.168.1.10:1883' }, haptic: { enabled: true, strength: 'short' }, pages: [
    { name: 'Home', button_color: '#ffffff', keys: [key(0, 'skip-back', 'Prev', G, sp('prev')), key(1, 'play', 'Play', G, sp('play_pause'), { toggle: true }), key(2, 'skip-forward', 'Next', G, sp('next')), key(3, 'shuffle', 'Shuffle', G, sp('shuffle'), { toggle: true }),
      key(4, 'lightbulb', 'Desk', Y, mq('home/desk')), key(5, 'fan', 'Fan', Y, mq('home/fan')), key(6, 'power', 'Wake PC', Y, { type: 'wol', mac: '00:11:22:33:44:55' }), key(8, 'folder-open', 'Music', W, { type: 'page', page: 1 }), key(11, 'terminal', 'Night', W, { type: 'script', fn: 'night_mode' })],
    knobs: [{ index: 1, dial: dial({ mode: 'volume' }), press: sp('play_pause') }, { index: 2, dial: dial({ mode: 'playlist' }) }, { index: 4, label: 'Page', icon: 'builtin:layers', icon_color: W, cw: { type: 'page', delta: 1 }, ccw: { type: 'page', delta: -1 } }] },
    { name: 'Music', button_color: G, keys: [{ index: 0, action: sp('now_playing') }], knobs: [{ index: 1, dial: dial({ mode: 'volume' }, { mode: 'seek', seconds: 5 }) }] }],
});
function start(port, o = {}) {
  const d = { delay: 0, config: o.config || example(), saved: 1798700000, puts: [], tests: [], history: [], icons: {}, linked: o.linked !== false };
  const state = () => ({ authenticated: true, ip: '192.168.1.50', version: '0.1.0', active_page: 0, saved_at: d.saved, loupedeck: { connected: true, model: 'Loupedeck Live', side_screens: o.side !== false, firmware: '0.2.8' }, storage: { mounted: true, degraded: false }, nvs: {} });
  const api = {
    'GET /api/auth/status': () => ({ state: 'set', authenticated: true, api_auth_required: true }), 'GET /api/config': () => d.config, 'GET /api/state': state,
    'PUT /api/config': b => { d.puts.push(b); d.history.unshift({ id: d.puts.length, time: d.saved }); d.config = b; d.saved += 60; return { ok: true, saved_at: d.saved, history: true }; },
    'GET /api/config/history': () => d.history, 'GET /api/icons': () => Object.entries(d.icons).map(([name, b]) => ({ name, size: b.length })), 'GET /api/fonts/label.ttf': () => ({ present: false }), 'GET /api/auth/tokens': () => [{ id: 1, name: 'pc-app', created: 1798600000, last_used: 1798690000 }],
    'GET /api/services': () => [{ ...spotify, redirect_uri: 'http://127.0.0.1:8888/callback', status: { linked: d.linked, client_id_set: true, client_id: '0123456789abcdef' } }],
    'GET /api/pc': () => ({ state: 'unpaired', paired: false, time_synced: true, error: '' }), 'GET /api/scripts': () => [{ name: 'main.be', size: 20 }], 'GET /api/scripts/log': () => ({ next: 0, lines: [] }), 'GET /api/crashes': () => [],
    'POST /api/actions/test': b => { d.tests.push(b); return { ok: true }; },
  };
  const srv = http.createServer((q, r) => {
    const url = q.url.split('?')[0], send = (code, type, body) => { r.writeHead(code, { 'Content-Type': type, 'Cache-Control': 'no-store', 'Content-Security-Policy': "default-src 'self' 'unsafe-inline' data: blob:" }); r.end(body); };
    if (url.startsWith('/api/')) {
      const icon = /^\/api\/icons\/([A-Za-z0-9_-]{1,32}\.rgb565)$/.exec(url), raw = []; let b = ''; q.on('data', c => { raw.push(c); b += c; });
      if (icon) return q.on('end', () => {
        if (q.method === 'GET') return d.icons[icon[1]] ? send(200, 'application/octet-stream', d.icons[icon[1]]) : send(404, 'application/json', '{"error":"not found"}');
        if (q.method === 'DELETE') delete d.icons[icon[1]]; else d.icons[icon[1]] = Buffer.concat(raw); send(200, 'application/json', '{"ok":true}');
      });
      q.on('end', () => { const f = api[q.method + ' ' + url]; if (url === '/api/scripts/main.be') return send(200, 'text/plain', '# main\n'); let j; try { j = b ? JSON.parse(b) : undefined; } catch (e) { return send(400, 'application/json', '{"error":"bad json"}'); }
        if (f && url === '/api/config' && q.method === 'GET' && d.delay) return setTimeout(() => send(200, 'application/json', JSON.stringify(f(j))), d.delay);
        return f ? send(200, 'application/json', JSON.stringify(f(j))) : send(404, 'application/json', '{"error":"not in the stand-in"}'); });
      return;
    }
    const f = path.join(www, path.basename(url === '/' ? 'index.html' : url));
    if (!fs.existsSync(f)) return send(404, 'text/plain', 'not found');
    send(200, TYPE[f.split('.').pop()] || 'application/octet-stream', fs.readFileSync(f));
  });
  return new Promise(res => srv.listen(port, () => res(Object.assign(d, { close: () => { srv.closeAllConnections(); srv.close(); }, url: 'http://localhost:' + port + '/' }))));
}
module.exports = { start, example };
if (require.main === module) start(+process.argv[2] || 8123).then(d => console.log(d.url));
