// Tests for storageMsg() embedded in www/index.html (between the STORAGE-MSG markers): older, broken and too new settings must not be
// mixed up (REQ-0006, REQ-0038, REQ-0039). Usage: node test_storage_msg.js
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const html = fs.readFileSync(path.join(__dirname, '..', 'www', 'index.html'), 'utf8');
const m = html.match(/\/\* ==STORAGE-MSG-BEGIN== \*\/([\s\S]*?)\/\* ==STORAGE-MSG-END== \*\//);
assert(m, 'pure block not found');
const msg = new Function(m[1] + '\nreturn storageMsg;')();
const ok = { mounted: true, degraded: false, config_recovered: false, config_bad_saved: false, config_invalid_kept: false,
  config_newer_format: 0, config_converted_from: 0, config_convert_failed: false, migrated: false, note: '' };
const of = o => msg(Object.assign({}, ok, o));

assert.strictEqual(msg({}), null);
assert.strictEqual(of({}), null);
let r = of({ degraded: true, config_newer_format: 3, note: 'config.json: format 3 is newer' });
assert(r.bad && r.repeat && /新しい形式 \(形式 3\)/.test(r.text) && /壊れておらず/.test(r.text) && /config\.json\.format-3/.test(r.text) && !/\.bad/.test(r.text));
r = of({ degraded: true, config_recovered: true, config_bad_saved: true, note: 'config.json invalid: x' });
assert(r.bad && r.repeat && /壊れているか/.test(r.text) && /config\.json\.bad/.test(r.text) && /invalid: x/.test(r.text) && !/形式/.test(r.text));
r = of({ degraded: true, config_recovered: true, config_invalid_kept: true });
assert(r.bad && r.repeat && /退避を試し/.test(r.text) && !/\(\)/.test(r.text));
r = of({ config_converted_from: 1 });
assert(!r.bad && !r.repeat && /変換しました/.test(r.text) && /config\.json\.format-1/.test(r.text));
r = of({ config_converted_from: 1, config_convert_failed: true });
assert(r.bad && !r.repeat && /書き込めませんでした/.test(r.text) && /残っていて/.test(r.text) && !/変わって/.test(r.text));
r = of({ migrated: true });
assert(!r.bad && !r.repeat && /内蔵フラッシュ/.test(r.text));
assert(of({ config_recovered: true, config_bad_saved: true }).bad);     // after the save that replaced a broken file
console.log('test_storage_msg: OK');
