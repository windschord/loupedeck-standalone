// REQ-0072: fixed playlists for a knob, by share link, next to the knob and in 連携.
'use strict';
module.exports = (t, assert, wait) => {
  const A = '37i9dQZF1DXcBWIGoYBM5M', B = '5ht7ItJgpBH7W6vJ5BqpPr', uris = ui => ui.js('return cfg.pages[0].knobs.find(k=>k.index===2).dial.modes[0].uris||null');
  const type = async (ui, css, s) => { await ui.click(css); await ui.keys([...s].flatMap(c => [{ type: 'keyDown', value: c }, { type: 'keyUp', value: c }])); };
  t('playlists: add by link, order, take away, save', async ui => {
    await ui.fresh(); await ui.click('.deck [data-cell=n2]'); await type(ui, '#ins .links input', 'https://open.spotify.com/playlist/' + A + '?si=x'); await ui.click('#ins .links .go'); assert.deepStrictEqual(await uris(ui), ['spotify:playlist:' + A]);
    await type(ui, '#ins .links input', 'https://example.com/x'); await ui.click('#ins .links .go'); assert(/共有リンクではない/.test(await ui.text('#ins .links .err'))); assert.strictEqual((await uris(ui)).length, 1);
    await ui.js("document.querySelector('#ins .links input').value='spotify:album:'+arguments[0]", B); await ui.click('#ins .links .go'); await ui.click('#ins .links li:nth-child(2) .ico'); assert.deepStrictEqual(await uris(ui), ['spotify:album:' + B, 'spotify:playlist:' + A]);
    await ui.click('#undo'); assert.deepStrictEqual(await uris(ui), ['spotify:playlist:' + A, 'spotify:album:' + B], 'one step back: the order only'); await ui.click('#undo'); assert.deepStrictEqual(await uris(ui), ['spotify:playlist:' + A], 'and the one that was added last');
    await ui.click('[data-tab=link]'); for (let i = 0; !/連携済み/.test(await ui.text('#sec-sp')); i++) { assert(i < 50, 'Spotify is shown'); await wait(100); }   /* what is above moves the list */
    assert(/左中のノブ/.test(await ui.text('#plKnobs'))); await type(ui, '#plKnobs .links input', 'spotify:playlist:' + B); await ui.click('#plKnobs .links .go'); await ui.shot('playlists');
    await ui.click('#plKnobs li:nth-child(2) .ico'); assert.deepStrictEqual(await uris(ui), ['spotify:playlist:' + B, 'spotify:playlist:' + A]);
    await ui.click('#save'); await ui.until('#saveBar:not(.dirty)'); assert.strictEqual(ui.dev.puts[0].pages[0].knobs.find(k => k.index === 2).dial.modes[0].uris.length, 2);
    await ui.click('[data-tab=cfg]'); await ui.shot('playlists-knob');
    await ui.click('[data-tab=link]'); await ui.click('#plKnobs .links .row button:last-child'); assert.strictEqual(await uris(ui), null, 'back to the own playlists');
  });
};
