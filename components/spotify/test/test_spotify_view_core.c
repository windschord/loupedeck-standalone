/*
 * Host tests for components/spotify/spotify_view_core.c: key icons, now-playing captions, track list layout / paging / JSON,
 * request URLs and bodies, poll schedule. -Wall -Wextra -Werror (+ ASan/UBSan in CI).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spotify_view_core.h"
#include "builtin_icons.h"

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define TRK "4uLU6hMCjMI75M1A2tKUQC"
#define PLS "37i9dQZF1DXcBWIGoYBM5M"

static spotify_np_t mk(bool playing, bool shuffle, const char *repeat)
{
    spotify_np_t np;
    memset(&np, 0, sizeof(np));
    np.active = true;
    np.is_playing = playing;
    np.shuffle = shuffle;
    snprintf(np.repeat, sizeof(np.repeat), "%s", repeat);
    np.volume = -1;
    return np;
}

/* REQ-0063 */
static void test_icons(void)
{
    spotify_icon_t ic;
    spotify_np_t pl = mk(true, false, "off"), pa = mk(false, true, "context"), one = mk(true, true, "track"), none;
    memset(&none, 0, sizeof(none));
    CHECK(spotify_op_icon("play_pause", true, &pl, &ic) && !strcmp(ic.icon, "pause") && ic.state == 0, "play_pause while playing = pause");
    CHECK(spotify_op_icon("play_pause", true, &pa, &ic) && !strcmp(ic.icon, "play"), "play_pause while paused = play");
    CHECK(spotify_op_icon("play_pause", false, &pl, &ic) && !strcmp(ic.icon, "play"), "unknown state = play");
    CHECK(spotify_op_icon("play_pause", true, &none, &ic) && !strcmp(ic.icon, "play"), "inactive player = play");
    CHECK(spotify_op_icon("play_pause", true, NULL, &ic) && !strcmp(ic.icon, "play"), "no state pointer");
    CHECK(spotify_op_icon("play", true, &pl, &ic) && !strcmp(ic.icon, "play"), "play");
    CHECK(spotify_op_icon("pause", true, &pl, &ic) && !strcmp(ic.icon, "pause"), "pause");
    CHECK(spotify_op_icon("next", false, NULL, &ic) && !strcmp(ic.icon, "skip-forward"), "next");
    CHECK(spotify_op_icon("prev", false, NULL, &ic) && !strcmp(ic.icon, "skip-back"), "prev");
    CHECK(spotify_op_icon("shuffle", true, &pa, &ic) && !strcmp(ic.icon, "shuffle") && ic.state == 1, "shuffle on");
    CHECK(spotify_op_icon("shuffle", true, &pl, &ic) && ic.state == -1, "shuffle off");
    CHECK(spotify_op_icon("shuffle", false, &pl, &ic) && ic.state == 0, "shuffle unknown");
    CHECK(spotify_op_icon("repeat", true, &pl, &ic) && !strcmp(ic.icon, "repeat") && ic.state == -1 && !ic.mark[0], "repeat off");
    CHECK(spotify_op_icon("repeat", true, &pa, &ic) && ic.state == 1 && !ic.mark[0], "repeat context");
    CHECK(spotify_op_icon("repeat", true, &one, &ic) && ic.state == 1 && !strcmp(ic.mark, "1"), "repeat track = 1");
    CHECK(spotify_op_icon("repeat", false, &one, &ic) && ic.state == 0, "repeat unknown");
    CHECK(spotify_op_icon("volume_up", false, NULL, &ic) && !strcmp(ic.icon, "volume-2"), "volume up");
    CHECK(spotify_op_icon("volume_down", false, NULL, &ic) && !strcmp(ic.icon, "volume-1"), "volume down");
    CHECK(spotify_op_icon("volume_set", false, NULL, &ic) && !strcmp(ic.icon, "volume-1"), "volume set");
    CHECK(spotify_op_icon("play_track", false, NULL, &ic) && !strcmp(ic.icon, "music"), "play track");
    CHECK(spotify_op_icon("play_playlist", false, NULL, &ic) && !strcmp(ic.icon, "list-music"), "play playlist");
    CHECK(spotify_op_icon("track_list_page", false, NULL, &ic) && !strcmp(ic.icon, "list-music"), "track list page");
    CHECK(spotify_op_icon("transfer_device", false, NULL, &ic) && !strcmp(ic.icon, "monitor-speaker"), "device");
    CHECK(!spotify_op_icon("now_playing", true, &pl, &ic), "now_playing has its own face");
    CHECK(!spotify_op_icon("bogus", true, &pl, &ic) && !spotify_op_icon(NULL, true, &pl, &ic) && !spotify_op_icon("next", true, &pl, NULL), "bad arguments");
    /* every op of the table either has an icon or is now_playing */
    for (int i = 0; i < SPOTIFY_NOPS; i++) {
        bool has = spotify_op_icon(SPOTIFY_OPS[i].id, true, &pl, &ic);
        CHECK(has || !strcmp(SPOTIFY_OPS[i].id, "now_playing"), "op %s has an icon", SPOTIFY_OPS[i].id);
        CHECK(!has || builtin_icon_find(ic.icon), "op %s: this firmware has the icon '%s'", SPOTIFY_OPS[i].id, has ? ic.icon : "");
    }
    for (int i = 0; i < SPOTIFY_NMODES; i++) {
        CHECK(SPOTIFY_MODES[i].builtin && builtin_icon_find(SPOTIFY_MODES[i].builtin), "mode %s has an icon", SPOTIFY_MODES[i].id);
    }
    CHECK(spotify_op_needs_state("play_pause") && spotify_op_needs_state("shuffle") && spotify_op_needs_state("repeat") &&
          spotify_op_needs_state("now_playing"), "state ops");
    CHECK(spotify_op_needs_state("next") && spotify_op_needs_state("volume_up"), "ops that need a player");
    CHECK(!spotify_op_needs_state("transfer_device") && !spotify_op_needs_state(NULL), "stateless ops");
}

/* REQ-0062 */
static void test_needs_device(void)
{
    int without = 0;
    for (int i = 0; i < SPOTIFY_NOPS; i++) {
        without += !spotify_op_needs_device(SPOTIFY_OPS[i].id, false);
    }
    CHECK(without == 2 && !spotify_op_needs_device("transfer_device", false) && !spotify_op_needs_device("now_playing", false), "%d ops work without a player", without);
    CHECK(!spotify_op_needs_device("track_list_page", true) && spotify_op_needs_device("play_playlist", true) && !spotify_op_needs_device(NULL, false),
          "the page of a given list opens without a player");
    static const struct { const char *id; bool idle, failed; } modes[] = {
        { "track", true, true }, { "volume", true, true }, { "seek", true, true }, { "playlist", false, true }, { "song", false, true }, { "device", false, false },
    };
    CHECK(sizeof(modes) / sizeof(modes[0]) == SPOTIFY_NMODES, "every mode");
    for (int i = 0; i < SPOTIFY_NMODES; i++) {
        CHECK(spotify_mode_needs_device(modes[i].id, false) == modes[i].idle && spotify_mode_needs_device(modes[i].id, true) == modes[i].failed, "mode %s", modes[i].id);
    }
}

/* REQ-0042 */
static void test_op_state(void)
{
    char t[16] = "x";
    spotify_np_t pl = mk(true, false, "off"), pa = mk(false, true, "context"), one = mk(true, true, "track"), none;
    memset(&none, 0, sizeof(none));
    CHECK(spotify_op_state("play_pause", true, &pl, t, sizeof(t)) == 1 && !t[0], "playing");
    CHECK(spotify_op_state("play_pause", true, &pa, t, sizeof(t)) == 0 && !t[0], "paused");
    CHECK(spotify_op_state("shuffle", true, &pa, t, sizeof(t)) == 1 && !t[0], "shuffle on");
    CHECK(spotify_op_state("shuffle", true, &pl, t, sizeof(t)) == 0 && !t[0], "shuffle off");
    CHECK(spotify_op_state("repeat", true, &pl, t, sizeof(t)) == 0 && !t[0], "repeat off");
    CHECK(spotify_op_state("repeat", true, &pa, t, sizeof(t)) == 1 && !t[0], "repeat context");
    CHECK(spotify_op_state("repeat", true, &one, t, sizeof(t)) == 1 && !strcmp(t, "1"), "repeat track: marked");
    static const char *const ops[] = { "play_pause", "shuffle", "repeat" };
    for (int i = 0; i < 3; i++) {
        CHECK(spotify_op_state(ops[i], false, &pl, t, sizeof(t)) == -1 && !t[0], "%s: no state yet", ops[i]);
        CHECK(spotify_op_state(ops[i], true, &none, t, sizeof(t)) == -1 && !t[0], "%s: no active player", ops[i]);
        CHECK(spotify_op_state(ops[i], true, NULL, t, sizeof(t)) == -1, "%s: no state pointer", ops[i]);
    }
    CHECK(spotify_op_state("next", true, &pl, t, sizeof(t)) == -1 && spotify_op_state(NULL, true, &pl, t, sizeof(t)) == -1, "nothing to switch");
}

static void test_caption(void)
{
    spotify_np_t np = mk(true, false, "off");
    snprintf(np.title, sizeof(np.title), "Song");
    snprintf(np.artist, sizeof(np.artist), "Band");
    char c[16];
    spotify_np_caption(&np, true, "title", c, sizeof(c));
    CHECK(!strcmp(c, "Song"), "title");
    spotify_np_caption(&np, true, "artist", c, sizeof(c));
    CHECK(!strcmp(c, "Band"), "artist");
    spotify_np_caption(&np, true, "none", c, sizeof(c));
    CHECK(!c[0], "none");
    spotify_np_caption(&np, true, NULL, c, sizeof(c));
    CHECK(!c[0], "absent = none");
    spotify_np_caption(&np, false, "title", c, sizeof(c));
    CHECK(!c[0], "state unknown");
    np.active = false;
    spotify_np_caption(&np, true, "title", c, sizeof(c));
    CHECK(!c[0], "inactive");
    np.active = true;
    snprintf(np.title, sizeof(np.title), "%s", "日本語のとても長い曲名");
    spotify_np_caption(&np, true, "title", c, 8);
    CHECK(strlen(c) <= 7 && strlen(c) % 3 == 0, "cut on a character boundary (%zu)", strlen(c));
    spotify_np_caption(&np, true, "title", NULL, 0);
}

static void test_layout(void)
{
    int idx = -1;
    CHECK(spotify_tl_key_role(0, 11, &idx) == SPOTIFY_KEY_TRACK && idx == 0, "key 0 = track 0");
    CHECK(spotify_tl_key_role(10, 11, &idx) == SPOTIFY_KEY_TRACK && idx == 10, "key 10 = track 10");
    CHECK(spotify_tl_key_role(10, 10, &idx) == SPOTIFY_KEY_BLANK, "short last page leaves blanks");
    CHECK(spotify_tl_key_role(11, 11, &idx) == SPOTIFY_KEY_BACK && spotify_tl_key_role(11, 0, NULL) == SPOTIFY_KEY_BACK, "key 11 = back");
    CHECK(spotify_tl_key_role(12, 11, &idx) == SPOTIFY_KEY_BLANK && spotify_tl_key_role(-1, 11, &idx) == SPOTIFY_KEY_BLANK, "outside");
    CHECK(spotify_tl_key_role(3, 11, NULL) == SPOTIFY_KEY_TRACK, "null index pointer");
    CHECK(spotify_tl_pages(0) == 1 && spotify_tl_pages(-4) == 1 && spotify_tl_pages(1) == 1 && spotify_tl_pages(11) == 1 &&
          spotify_tl_pages(12) == 2 && spotify_tl_pages(22) == 2 && spotify_tl_pages(23) == 3 && spotify_tl_pages(100) == 10, "pages");
    CHECK(spotify_tl_wrap(0, 1, 5) == 1 && spotify_tl_wrap(4, 1, 5) == 0 && spotify_tl_wrap(0, -1, 5) == 4 && spotify_tl_wrap(2, -7, 5) == 0 &&
          spotify_tl_wrap(0, 12, 5) == 2 && spotify_tl_wrap(3, 5, 1) == 0 && spotify_tl_wrap(3, 5, 0) == 0, "wrap");
    CHECK(spotify_tl_wrap(0, -2147483647 - 1, 7) >= 0 && spotify_tl_wrap(0, -2147483647 - 1, 7) < 7, "extreme delta");
    CHECK(spotify_tl_offset(0) == 0 && spotify_tl_offset(3) == 33 && spotify_tl_offset(-1) == 0, "offset");
    char t[16];
    spotify_tl_page_text(1, 5, t, sizeof(t));
    CHECK(!strcmp(t, "2/5"), "page text %s", t);
    spotify_tl_page_text(0, 0, t, sizeof(t));
    CHECK(!strcmp(t, "1/1"), "page text of an empty list");
    spotify_tl_page_text(0, 1, NULL, 0);
}

static void test_urls(void)
{
    char id[32], url[300];
    CHECK(spotify_context_kind("spotify:playlist:" PLS, id, sizeof(id)) == SPOTIFY_CTX_PLAYLIST && !strcmp(id, PLS), "playlist");
    CHECK(spotify_context_kind("spotify:album:" TRK, id, sizeof(id)) == SPOTIFY_CTX_ALBUM && !strcmp(id, TRK), "album");
    CHECK(spotify_context_kind("spotify:artist:" TRK, id, sizeof(id)) == SPOTIFY_CTX_NONE && !id[0], "artist: no list");
    CHECK(spotify_context_kind("spotify:playlist:short", id, sizeof(id)) == SPOTIFY_CTX_NONE, "bad id");
    CHECK(spotify_context_kind("spotify:playlist:" PLS, id, 5) == SPOTIFY_CTX_NONE, "id does not fit");
    CHECK(spotify_context_kind(NULL, id, sizeof(id)) == SPOTIFY_CTX_NONE && spotify_context_kind("x", NULL, 0) == SPOTIFY_CTX_NONE, "bad args");
    CHECK(spotify_context_kind("", id, sizeof(id)) == SPOTIFY_CTX_NONE, "empty");

    CHECK(spotify_tracks_url(SPOTIFY_CTX_PLAYLIST, PLS, 22, 11, 0, url, sizeof(url)) &&
          !strcmp(url, "https://api.spotify.com/v1/playlists/" PLS "/tracks?limit=11&offset=22&fields=total,items(track(uri,name,artists(name),album(images(url,width))))"),
          "playlist url: %s", url);
    CHECK(spotify_tracks_url(SPOTIFY_CTX_PLAYLIST, PLS, 0, 11, 1, url, sizeof(url)) &&
          strstr(url, "/playlists/" PLS "/items?limit=11&offset=0&fields=total,items(item(uri"), "items variant: %s", url);
    CHECK(spotify_tracks_url(SPOTIFY_CTX_ALBUM, TRK, 11, 11, 1, url, sizeof(url)) &&
          !strcmp(url, "https://api.spotify.com/v1/albums/" TRK "/tracks?limit=11&offset=11"), "album url: %s", url);
    CHECK(!spotify_tracks_url(SPOTIFY_CTX_NONE, PLS, 0, 11, 0, url, sizeof(url)), "no kind");
    CHECK(!spotify_tracks_url(SPOTIFY_CTX_ALBUM, TRK, -1, 11, 0, url, sizeof(url)), "negative offset");
    CHECK(!spotify_tracks_url(SPOTIFY_CTX_ALBUM, TRK, 0, 0, 0, url, sizeof(url)) && !spotify_tracks_url(SPOTIFY_CTX_ALBUM, TRK, 0, 51, 0, url, sizeof(url)), "limit range");
    CHECK(!spotify_tracks_url(SPOTIFY_CTX_ALBUM, TRK, 0, 11, 0, url, 20), "does not fit");
    CHECK(!spotify_tracks_url(SPOTIFY_CTX_ALBUM, NULL, 0, 11, 0, url, sizeof(url)) && !spotify_tracks_url(SPOTIFY_CTX_ALBUM, TRK, 0, 11, 0, NULL, 0), "null");
    CHECK(spotify_album_art_url(TRK, url, sizeof(url)) && !strcmp(url, "https://api.spotify.com/v1/albums/" TRK "?fields=images(url,width)"), "album art url");
    CHECK(!spotify_album_art_url(TRK, url, 10) && !spotify_album_art_url(NULL, url, sizeof(url)) && !spotify_album_art_url(TRK, NULL, 0), "album art url limits");

    char *b = spotify_body_play_offset("spotify:playlist:" PLS, "spotify:track:" TRK);
    CHECK(b && !strcmp(b, "{\"context_uri\":\"spotify:playlist:" PLS "\",\"offset\":{\"uri\":\"spotify:track:" TRK "\"}}"), "play offset body: %s", b ? b : "(null)");
    free(b);
    CHECK(!spotify_body_play_offset(NULL, "x") && !spotify_body_play_offset("x", NULL), "body needs both");
}

#define ITEM(name, art) "{\"track\":{\"uri\":\"spotify:track:" TRK "\",\"name\":\"" name "\",\"artists\":[{\"name\":\"A\"},{\"name\":\"B\"}]," \
                        "\"album\":{\"images\":[{\"url\":\"https://i.scdn.co/image/" art "\",\"width\":300}]}}}"

static void test_tracks(void)
{
    spotify_track_t t[SPOTIFY_TL_PER_PAGE];
    int total = 0;
    const char *js = "{\"total\":57,\"items\":[" ITEM("One", "a1") "," ITEM("Two", "a2") ",{\"track\":null},"
                     "{\"track\":{\"uri\":\"spotify:local:x:y:z:1\",\"name\":\"Local\"}},"
                     "{\"item\":{\"uri\":\"spotify:episode:" TRK "\",\"name\":\"Ep\",\"show\":{\"name\":\"Show\"},\"images\":[{\"url\":\"https://i.scdn.co/image/e\",\"width\":300}]}},"
                     "{\"track\":{\"uri\":\"spotify:track:" TRK "\"}}, 5, null]}";
    int n = spotify_parse_tracklist(js, false, t, SPOTIFY_TL_PER_PAGE, &total);
    CHECK(n == 4 && total == 57, "playlist page: n=%d total=%d", n, total);
    CHECK(!strcmp(t[0].title, "One") && !strcmp(t[0].artist, "A, B") && !strcmp(t[0].art, "https://i.scdn.co/image/a1") &&
          !strcmp(t[0].uri, "spotify:track:" TRK), "first track");
    CHECK(!strcmp(t[2].title, "Ep") && !strcmp(t[2].artist, "Show") && !strcmp(t[2].art, "https://i.scdn.co/image/e") &&
          !strcmp(t[2].uri, "spotify:episode:" TRK), "'item' key + episode: %s / %s", t[2].title, t[2].artist);
    CHECK(!strcmp(t[3].title, "?") && !t[3].artist[0] && !t[3].art[0], "track without a name");
    n = spotify_parse_tracklist(js, false, t, 2, &total);
    CHECK(n == 2, "max respected (%d)", n);

    const char *alb = "{\"total\":3,\"items\":[{\"uri\":\"spotify:track:" TRK "\",\"name\":\"Alb\",\"artists\":[{\"name\":\"X\"}]},{\"name\":\"nouri\"},3]}";
    n = spotify_parse_tracklist(alb, true, t, SPOTIFY_TL_PER_PAGE, &total);
    CHECK(n == 1 && total == 3 && !strcmp(t[0].title, "Alb") && !t[0].art[0], "album page");
    n = spotify_parse_tracklist("{\"items\":[]}", true, t, SPOTIFY_TL_PER_PAGE, &total);
    CHECK(n == 0 && total == -1, "no total");
    n = spotify_parse_tracklist("{\"total\":-4,\"items\":[]}", false, t, SPOTIFY_TL_PER_PAGE, &total);
    CHECK(n == 0 && total == -1, "negative total ignored");
    CHECK(spotify_parse_tracklist("nope", false, t, 11, &total) == -1 && total == -1, "bad json");
    CHECK(spotify_parse_tracklist(NULL, false, t, 11, NULL) == -1 && spotify_parse_tracklist("[1]", false, t, 11, NULL) == -1, "non object");

    /* many artists: the joined text is cut on a character boundary and never ends with a separator */
    char big[1200] = "{\"items\":[{\"track\":{\"uri\":\"spotify:track:" TRK "\",\"name\":\"N\",\"artists\":[";
    for (int i = 0; i < 12; i++) {
        strcat(big, i ? ",{\"name\":\"アーティスト名前\"}" : "{\"name\":\"アーティスト名前\"}");
    }
    strcat(big, "]}}]}");
    n = spotify_parse_tracklist(big, false, t, 11, NULL);
    size_t al = strlen(t[0].artist);
    CHECK(n == 1 && al < sizeof(t[0].artist) && (al < 2 || strcmp(t[0].artist + al - 2, ", ") != 0), "long artist list (%zu)", al);
    CHECK(al % 3 == 0 || strstr(t[0].artist, ", "), "multi-byte cut stays valid");
    /* the separator is dropped when not even one character of the next name fits */
    const size_t max = sizeof(t[0].artist) - 1;
    char first[sizeof(t[0].artist)], b2[600];
    memset(first, 'a', max - 1);
    first[max - 1] = 0;
    const char *fmt = "{\"items\":[{\"track\":{\"uri\":\"spotify:track:" TRK "\",\"name\":\"N\",\"artists\":[{\"name\":\"%s\"},{\"name\":\"ZZZ\"},{\"name\":\"QQQ\"}]}}]}";
    snprintf(b2, sizeof(b2), fmt, first);
    n = spotify_parse_tracklist(b2, false, t, 11, NULL);
    CHECK(n == 1 && !strcmp(t[0].artist, first), "separator dropped when the name does not fit: '%s'", t[0].artist);
    first[max - 3] = 0;
    snprintf(b2, sizeof(b2), fmt, first);
    n = spotify_parse_tracklist(b2, false, t, 11, NULL);
    CHECK(n == 1 && strlen(t[0].artist) >= 2 && strcmp(t[0].artist + strlen(t[0].artist) - 2, ", ") != 0, "never ends with a separator: '%s'", t[0].artist);

    char art[SVC_IMG_URL_MAX];
    CHECK(spotify_parse_album_art("{\"images\":[{\"url\":\"https://i.scdn.co/image/m\",\"width\":300},{\"url\":\"https://i.scdn.co/image/l\",\"width\":640}]}", art, sizeof(art)) &&
          !strcmp(art, "https://i.scdn.co/image/m"), "album art");
    CHECK(!spotify_parse_album_art("{\"images\":[]}", art, sizeof(art)) && !art[0], "no images");
    CHECK(!spotify_parse_album_art("bad", art, sizeof(art)) && !spotify_parse_album_art(NULL, art, sizeof(art)) && !spotify_parse_album_art("{}", NULL, 0), "bad album art json");
}

/* REQ-0047 */
static void test_songs(void)
{
    static spotify_track_t buf[SPOTIFY_SONGS_MAX], page[SPOTIFY_SONGS_PAGE];
    for (int i = 0; i < SPOTIFY_SONGS_PAGE; i++) {
        snprintf(page[i].uri, sizeof(page[i].uri), "spotify:track:%d", i);
    }
    spotify_songs_t l = { .t = buf };
    CHECK(spotify_songs_count(&l) == 0 && !spotify_songs_match(&l, "", 0), "nothing loaded matches nothing");
    spotify_songs_reset(&l, "spotify:playlist:" PLS, "朝", 7);
    CHECK(l.t == buf && l.more && spotify_songs_match(&l, "spotify:playlist:" PLS, 7) && !strcmp(l.name, "朝"), "reset");
    CHECK(!spotify_songs_match(&l, "spotify:playlist:" PLS, 8) && !spotify_songs_match(&l, "spotify:album:" PLS, 7), "another link / another list");
    spotify_songs_add(&l, page, 17, SPOTIFY_SONGS_PAGE, 45);   /* 3 local files left out */
    CHECK(l.n == 17 && l.next_offset == 20 && l.more, "the next page starts after the places read, not after the songs kept");
    CHECK(!spotify_songs_near_end(&l, 6, false) && !l.want && spotify_songs_near_end(&l, 7, false) && l.want, "read on 10 before the end");
    CHECK(!spotify_songs_near_end(&l, 16, true) && !l.want, "not right after a failure");
    CHECK(spotify_retry_ms(0) == 3000 && spotify_retry_ms(-1) == 30000 && spotify_retry_ms(1) == 3000 && spotify_retry_ms(45) == 45000 && spotify_retry_ms(7200) == 7200000 && spotify_retry_ms(100000) == 86400000, "pause after a failure");
    CHECK(spotify_songs_find(&l, "spotify:track:16") == 16 && spotify_songs_find(&l, "spotify:track:17") == -1 && spotify_songs_find(&l, "") == -1 &&
          spotify_songs_find(&l, NULL) == -1, "find");
    spotify_songs_add(&l, page, 20, SPOTIFY_SONGS_PAGE, 45);
    CHECK(l.n == 37 && l.more && !l.want && !strcmp(l.t[17].uri, "spotify:track:0") && !strcmp(l.t[3].uri, "spotify:track:3"), "appended, old places unchanged");
    spotify_songs_add(&l, page, 5, SPOTIFY_SONGS_PAGE, 45);
    CHECK(l.n == 42 && !l.more && !spotify_songs_near_end(&l, 41, false), "complete");
    /* unknown length: until a page without songs; at most SPOTIFY_SONGS_MAX */
    spotify_songs_reset(&l, "x", NULL, 1);
    for (int i = 0; i < 15; i++) {
        spotify_songs_add(&l, page, 20, SPOTIFY_SONGS_PAGE, -1);
    }
    CHECK(l.n == SPOTIFY_SONGS_MAX && !l.more, "limit");
    spotify_songs_reset(&l, "x", NULL, 1);
    spotify_songs_add(&l, page, 0, SPOTIFY_SONGS_PAGE, -1);
    CHECK(spotify_songs_count(&l) == 0 && !l.more, "empty");
    spotify_songs_reset(&l, "x", NULL, 1);
    l.unavailable = true;
    CHECK(spotify_songs_count(&l) == 1 && !spotify_songs_near_end(&l, 0, false), "only as a whole");
    CHECK(spotify_songs_missing("{\"total\":3}") && !spotify_songs_missing("{\"items\":[]}") && !spotify_songs_missing("x") && !spotify_songs_missing(NULL), "no items field");
}

/* REQ-0060: what a key shows while its operation still runs */
static void test_op_expect(void)
{
    spotify_np_t np = { .active = true, .is_playing = true, .volume = 40, .repeat = "off" };
    spotify_np_t was = np;
    CHECK(spotify_op_expect("pause", &np) && !np.is_playing && spotify_op_expect("play", &np) && np.is_playing, "play, pause");
    CHECK(spotify_op_expect("play_pause", &np) && !np.is_playing && spotify_op_expect("play_pause", &np) && np.is_playing, "toggled");
    CHECK(spotify_op_expect("shuffle", &np) && np.shuffle && spotify_op_expect("shuffle", &np) && !np.shuffle, "shuffle");
    CHECK(spotify_op_expect("repeat", &np) && !strcmp(np.repeat, spotify_repeat_next("off")) && np.is_playing && !np.shuffle, "repeat: %s", np.repeat);
    was = np;
    CHECK(!spotify_op_expect("next", &np) && !spotify_op_expect("volume_up", &np) && !spotify_op_expect("", &np) && !spotify_op_expect(NULL, &np) &&
          !memcmp(&np, &was, sizeof(np)), "nothing to switch: unchanged");
    np.active = false;
    CHECK(!spotify_op_expect("play_pause", &np) && np.is_playing, "no player: nothing is promised");
}

/* REQ-0060: keys that are pressed before Spotify answered to the last one */
static void test_asked(void)
{
    static spotify_asked_t q;
    spotify_np_t np = { .active = true, .is_playing = true, .volume = 40, .repeat = "off" }, v = np;
    CHECK(!spotify_asked(&q, "next", true) && !spotify_asked(&q, NULL, true) && q.n == 0, "nothing to show for a skip");
    CHECK(spotify_asked(&q, "shuffle", true) && spotify_asked(&q, "play_pause", true) && spotify_asked(&q, "shuffle", true) && q.n == 3, "three keys");
    spotify_asked_apply(&q, &v);
    CHECK(!v.shuffle && !v.is_playing, "all of them at once: twice shuffle is none");
    spotify_asked_done(&q, "shuffle");   /* Spotify did the first: np shows it */
    np.shuffle = true;
    v = np;
    spotify_asked_apply(&q, &v);
    CHECK(!v.shuffle && !v.is_playing, "the same picture as before");
    CHECK(spotify_asked(&q, "shuffle", false) && q.n == 2 && !q.a[0].done, "over");
    v = np;
    spotify_asked_apply(&q, &v);
    CHECK(!v.shuffle && !v.is_playing, "still the same");
    CHECK(spotify_asked(&q, "play_pause", false) && q.n == 1, "failed");
    v = np;
    spotify_asked_apply(&q, &v);
    CHECK(!v.shuffle && v.is_playing, "the old state is back");
    CHECK(spotify_asked(&q, "shuffle", false) && !spotify_asked(&q, "shuffle", false) && q.n == 0, "all over");
    spotify_asked_done(&q, "shuffle");
    for (int i = 0; i < SPOTIFY_ASKED_MAX; i++) {
        CHECK(spotify_asked(&q, "play_pause", true), "room for %d", i);
    }
    CHECK(!spotify_asked(&q, "play_pause", true) && q.n == SPOTIFY_ASKED_MAX, "full: only not shown");
    for (int i = 0; i < SPOTIFY_ASKED_MAX; i++) {
        CHECK(spotify_asked(&q, "play_pause", false), "over %d", i);
    }
    CHECK(q.n == 0, "empty");
    spotify_asked(&q, "shuffle", true);
    spotify_asked(&q, "shuffle", true);
    spotify_asked_done(&q, "shuffle");
    spotify_asked_done(&q, "shuffle");   /* a script was faster than the end of the first */
    CHECK(q.a[0].done && q.a[1].done, "each of them once");
}

static void test_poll(void)
{
    spotify_poll_t p;
    memset(&p, 0, sizeof(p));
    CHECK(!spotify_poll_due(&p, 1000, false), "not needed: never");
    CHECK(spotify_poll_due(&p, 1000, true), "never polled: now");
    CHECK(!spotify_poll_due(NULL, 1000, true), "null");
    spotify_poll_done(&p, 1000, true, -1);
    CHECK(!spotify_poll_due(&p, 1000 + SPOTIFY_POLL_MS - 1, true) && spotify_poll_due(&p, 1000 + SPOTIFY_POLL_MS, true), "5 s interval");
    CHECK(spotify_poll_wait_ms(&p, 1000, true) == 1000 && spotify_poll_wait_ms(&p, 1000 + SPOTIFY_POLL_MS - 300, true) == 300 &&
          spotify_poll_wait_ms(&p, 1000 + SPOTIFY_POLL_MS, true) == 0, "wait");
    CHECK(spotify_poll_wait_ms(&p, 1000, false) == 1000 && spotify_poll_wait_ms(NULL, 0, true) == 1000, "idle wake-up every second");
    /* a command: the next poll comes after the kick delay, then the normal cadence resumes */
    spotify_poll_kick(&p, 2000, SPOTIFY_POLL_KICK_MS);
    CHECK(!spotify_poll_due(&p, 2000 + SPOTIFY_POLL_KICK_MS - 1, true) && spotify_poll_due(&p, 2000 + SPOTIFY_POLL_KICK_MS, true), "kick");
    spotify_poll_kick(&p, 2100, 10);   /* sooner kick wins */
    CHECK(spotify_poll_due(&p, 2110, true), "earlier kick wins");
    spotify_poll_kick(&p, 2100, 5000);   /* a later one does not postpone it */
    CHECK(spotify_poll_due(&p, 2110, true), "later kick does not postpone");
    spotify_poll_kick(&p, 5, -3);        /* negative delay = now */
    spotify_poll_kick(NULL, 0, 0);
    spotify_poll_done(&p, 2200, true, -1);
    CHECK(!spotify_poll_due(&p, 2300, true) && spotify_poll_due(&p, 2200 + SPOTIFY_POLL_MS, true), "force cleared by a finished poll");
    /* a kick that arrives while a poll runs survives its completion; one made before it began is consumed */
    memset(&p, 0, sizeof(p));
    spotify_poll_kick(&p, 100, 0);
    spotify_poll_begin(&p);
    spotify_poll_done(&p, 150, true, -1);
    CHECK(!spotify_poll_due(&p, 200, true), "kick before begin consumed");
    spotify_poll_begin(&p);
    spotify_poll_kick(&p, 300, SPOTIFY_POLL_KICK_MS);
    spotify_poll_done(&p, 310, true, -1);
    CHECK(spotify_poll_due(&p, 300 + SPOTIFY_POLL_KICK_MS, true), "kick during the poll kept");
    spotify_poll_begin(NULL);
    /* failures back off exponentially up to the ceiling and a success resets */
    memset(&p, 0, sizeof(p));
    int64_t now = 10000, expect = SPOTIFY_POLL_MS;
    for (int i = 1; i <= 8; i++) {
        spotify_poll_done(&p, now, false, -1);
        expect = expect * 2 > SPOTIFY_POLL_MAX_MS ? SPOTIFY_POLL_MAX_MS : expect * 2;
        CHECK(p.fails == i, "fail count %d", p.fails);
        CHECK(!spotify_poll_due(&p, now + expect - 1, true) && spotify_poll_due(&p, now + expect, true), "interval after %d failures = %lld", i, (long long)expect);
        now += expect;
    }
    spotify_poll_done(&p, now, true, -1);
    CHECK(p.fails == 0 && spotify_poll_due(&p, now + SPOTIFY_POLL_MS, true), "success resets");
    for (int i = 0; i < 100; i++) {
        spotify_poll_done(&p, now, false, 0);
    }
    CHECK(p.fails == 30, "fail counter is capped");
    /* nothing plays: asked much less often, but not right after a command, and at once when it plays again */
    memset(&p, 0, sizeof(p));
    p.idle = true;
    spotify_poll_done(&p, 100000, true, -1);
    CHECK(!spotify_poll_due(&p, 100000 + SPOTIFY_POLL_IDLE_MS - 1, true) && spotify_poll_due(&p, 100000 + SPOTIFY_POLL_IDLE_MS, true), "30 s while nothing plays");
    CHECK(SPOTIFY_POLL_IDLE_MS <= SPOTIFY_STATE_MAX_AGE_MS, "the state on the keys does not get too old in between");
    spotify_poll_awake(&p, 110000);
    CHECK(spotify_poll_due(&p, 110000, true), "a page that shows the state appears: the long interval is over");
    spotify_poll_kick(&p, 200000, SPOTIFY_POLL_KICK_MS);
    CHECK(!spotify_poll_due(&p, 200000 + SPOTIFY_POLL_KICK_MS - 1, true) && spotify_poll_due(&p, 200000 + SPOTIFY_POLL_KICK_MS, true), "after a command as fast as ever");
    spotify_poll_begin(&p);
    p.idle = true;
    spotify_poll_done(&p, 201000, true, -1);
    CHECK(!spotify_poll_due(&p, 201000 + SPOTIFY_POLL_MS - 1, true) && spotify_poll_due(&p, 201000 + SPOTIFY_POLL_MS, true), "and every 5 s for a while after it");
    p.idle = true;
    spotify_poll_done(&p, 200000 + SPOTIFY_POLL_AWAKE_MS, true, -1);
    CHECK(!spotify_poll_due(&p, 200000 + SPOTIFY_POLL_AWAKE_MS + SPOTIFY_POLL_IDLE_MS - 1, true), "then the long interval again");
    p.idle = false;
    spotify_poll_done(&p, 300000, true, -1);
    CHECK(spotify_poll_due(&p, 300000 + SPOTIFY_POLL_MS, true), "it plays: 5 s");
    p.idle = true;
    spotify_poll_done(&p, 400000, false, -1);
    CHECK(spotify_poll_due(&p, 400000 + 2 * SPOTIFY_POLL_MS, true), "a failure is not the answer that nothing plays");
    /* 429: Retry-After wins over the normal interval, is capped, and a kick cannot break it */
    memset(&p, 0, sizeof(p));
    spotify_poll_done(&p, 50000, false, 20);
    CHECK(p.backoff_until_ms == 70000 && !spotify_poll_due(&p, 69999, true) && spotify_poll_due(&p, 70000, true), "retry-after 20 s");
    spotify_poll_kick(&p, 50100, 700);
    CHECK(!spotify_poll_due(&p, 51000, true) && spotify_poll_due(&p, 70000, true), "kick during back-off");
    CHECK(spotify_poll_wait_ms(&p, 51000, true) == 1000 && spotify_poll_wait_ms(&p, 69500, true) == 500, "wait during back-off");
    spotify_poll_done(&p, 80000, false, 100000);
    CHECK(p.backoff_until_ms == 80000 + (int64_t)SPOTIFY_RETRY_AFTER_MAX_S * 1000, "retry-after capped");
    spotify_poll_done(&p, 90000, true, 5);   /* a success ends any back-off */
    CHECK(p.backoff_until_ms == 0, "success clears back-off");
    /* the pause that another request was told of: what is shown gets too old meanwhile, although no poll failed */
    memset(&p, 0, sizeof(p));
    spotify_poll_done(&p, 100000, true, -1);
    CHECK(!spotify_poll_lost(&p, 101000), "all is well");
    spotify_poll_back_off(&p, 101000, 10);
    CHECK(p.backoff_until_ms == 111000 && !spotify_poll_due(&p, 110999, true) && !spotify_poll_lost(&p, 101000), "a short pause");
    spotify_poll_back_off(&p, 102000, 3600);
    CHECK(spotify_poll_lost(&p, 102000) && !spotify_poll_due(&p, 200000, true), "a long one: the state is not known any more");
    spotify_poll_back_off(&p, 103000, -1);
    CHECK(p.backoff_until_ms == 102000 + 3600000, "never shorter");
    memset(&p, 0, sizeof(p));
    p.idle = true;
    spotify_poll_done(&p, 100000, true, -1);
    spotify_poll_back_off(&p, 110000, 3);
    CHECK(!spotify_poll_lost(&p, 110000) && !spotify_poll_lost(&p, 120000) && !spotify_poll_lost(&p, 129999), "paused music and a pause that is over before the next poll");
    spotify_poll_back_off(&p, 120000, 60);
    CHECK(spotify_poll_lost(&p, 120000), "one that is not");
    spotify_poll_kick(&p, 200000, SPOTIFY_POLL_KICK_MS);
    CHECK(!spotify_poll_due(&p, 200100, true), "a command ended: not at once, when Spotify still reports the old state");
    p.idle = true;
    spotify_poll_reset(&p);
    CHECK(spotify_poll_due(&p, 105000, true) && !spotify_poll_lost(&p, 105000) && !p.idle, "a new account does not wait for the old one");
    memset(&p, 0, sizeof(p));
    spotify_poll_done(&p, 0, false, 0);
    CHECK(p.last_ms == 1, "time 0 never means never");
    spotify_poll_done(NULL, 0, true, 0);

    /* REQ-0042: when the state counts as unknown again */
    memset(&p, 0, sizeof(p));
    CHECK(!spotify_poll_lost(&p, 0) && !spotify_poll_lost(NULL, 0), "nothing failed");
    spotify_poll_done(&p, 100000, true, 0);
    CHECK(!spotify_poll_lost(&p, 200000), "an answer (nothing asked since)");
    spotify_poll_done(&p, 105000, false, 0);   /* next one at 115 s */
    CHECK(!spotify_poll_lost(&p, 105000), "a hiccup");
    spotify_poll_done(&p, 115000, false, 0);   /* next one at 135 s: the answer would be 35 s old */
    CHECK(spotify_poll_lost(&p, 115000), "no answer within 30 s");
    spotify_poll_done(&p, 135000, true, 0);
    CHECK(!spotify_poll_lost(&p, 135000), "an answer");
    spotify_poll_done(&p, 140000, false, 10);
    CHECK(!spotify_poll_lost(&p, 140000), "429 with a short wait");
    spotify_poll_done(&p, 150000, false, 300);
    CHECK(spotify_poll_lost(&p, 150000), "429 with a long wait: not known from the start of the wait");
    memset(&p, 0, sizeof(p));
    spotify_poll_done(&p, 1000, true, 0);
    spotify_poll_done(&p, 32000, false, 0);
    CHECK(spotify_poll_lost(&p, 32000), "a request that took too long");
}

/* REQ-0053 */
static void test_covers(void)
{
    char url[200], name[48], art[SVC_IMG_URL_MAX];
    CHECK(spotify_oembed_url("spotify:playlist:37i9dQZF1DXcBWIGoYBM5M", url, sizeof(url)) &&
              !strcmp(url, "https://open.spotify.com/oembed?url=https%3A%2F%2Fopen.spotify.com%2Fplaylist%2F37i9dQZF1DXcBWIGoYBM5M"), "%s", url);
    CHECK(!spotify_oembed_url("spotify:playlist:", url, sizeof(url)) && !spotify_oembed_url("spotify::x", url, sizeof(url)) &&
              !spotify_oembed_url("spotify:playlist:a&b", url, sizeof(url)) && !spotify_oembed_url("spotify:a:b:c", url, sizeof(url)) &&
              !spotify_oembed_url(NULL, url, sizeof(url)) && !spotify_oembed_url("spotify:playlist:37i9dQZF1DXcBWIGoYBM5M", url, 80), "not such a URI");
    CHECK(spotify_parse_oembed("{\"title\":\"Jazz\",\"thumbnail_url\":\"https://i.scdn.co/image/a\"}", name, sizeof(name), art, sizeof(art)) &&
              !strcmp(name, "Jazz") && !strcmp(art, "https://i.scdn.co/image/a"), "oembed");
    CHECK(!spotify_parse_oembed("{\"title\":\"Jazz\",\"thumbnail_url\":null}", name, sizeof(name), art, sizeof(art)) && !strcmp(name, "Jazz") && !art[0],
          "no picture");
    CHECK(!spotify_parse_oembed("{\"thumbnail_url\":\"http://x/a\"}", name, sizeof(name), art, sizeof(art)) && !art[0], "only https");
    CHECK(!spotify_parse_oembed("<html>", name, sizeof(name), art, sizeof(art)) && !spotify_parse_oembed(NULL, name, sizeof(name), art, sizeof(art)), "not JSON");

    static spotify_cover_t c[3];
    bool ask = false;
    const spotify_cover_t *g = spotify_cover_get(c, 3, "a", 1000, 1, &ask);
    CHECK(g && !g->art[0] && !g->name[0] && ask && spotify_cover_due(c, 3) == 0, "a new one is looked up");
    CHECK(!spotify_cover_expired(c, 3, 1000), "already wanted: no redraw for it");
    CHECK(spotify_cover_set(c, 3, "a", "Jazz", "https://1", 2000) && spotify_cover_due(c, 3) == -1, "found");
    ask = false;
    CHECK(!strcmp(spotify_cover_get(c, 3, "a", 3000, 2, &ask)->art, "https://1") && !strcmp(g->name, "Jazz") && !ask, "known: nobody is asked");
    CHECK(!spotify_cover_set(c, 3, "a", "Jazz", "https://1", 4000), "the same: no redraw");
    CHECK(spotify_cover_set(c, 3, "a", "Cool Jazz", "https://1", 4000) && !strcmp(g->name, "Cool Jazz"), "renamed");
    const int64_t later = 4000 + SPOTIFY_COVER_FRESH_MS;
    CHECK(!spotify_cover_expired(c, 3, later - 1) && spotify_cover_expired(c, 3, later) && !spotify_cover_expired(c, 3, later + 1), "one redraw when it is time");
    CHECK(spotify_cover_due(c, 3) == -1, "not looked up while nothing on the screen asks for it");
    CHECK(!strcmp(spotify_cover_get(c, 3, "a", later, 3, &ask)->art, "https://1") && ask, "read again before the address expires, shown meanwhile");
    CHECK(!spotify_cover_set(c, 3, "a", "", "", later) && !strcmp(g->name, "Cool Jazz"), "failed");
    ask = false;
    CHECK(!strcmp(spotify_cover_get(c, 3, "a", later + SPOTIFY_COVER_RETRY_MS - 1, 4, &ask)->art, "https://1") && !ask, "what is known stays after a failure, with a pause");
    CHECK(!spotify_cover_expired(c, 3, later + SPOTIFY_COVER_RETRY_MS - 1) && spotify_cover_expired(c, 3, later + SPOTIFY_COVER_RETRY_MS), "a redraw to try again");
    spotify_cover_get(c, 3, "a", later + SPOTIFY_COVER_RETRY_MS, 5, &ask);
    CHECK(ask, "tried again");
    spotify_cover_set(c, 3, "a", NULL, NULL, 0);
    spotify_cover_get(c, 3, "b", 0, 7, NULL);
    CHECK(spotify_cover_set(c, 3, "b", "Name", "", 0) && !strcmp(c[1].name, "Name") && c[1].next_ms == SPOTIFY_COVER_RETRY_MS, "a name without a picture");
    spotify_cover_get(c, 3, "c", 0, 8, NULL);
    CHECK(!strcmp(c[0].uri, "a") && !strcmp(c[1].uri, "b") && !strcmp(c[2].uri, "c"), "free places first");
    spotify_cover_get(c, 3, "a", 0, 9, NULL);
    spotify_cover_get(c, 3, "d", 0, 10, NULL);
    CHECK(!strcmp(c[1].uri, "d") && !c[1].name[0] && !c[1].art[0], "the longest unused one goes");
    CHECK(!spotify_cover_set(c, 3, "b", "x", "https://2", 0), "an answer for one that is gone");
    static spotify_cover_t p[2];
    spotify_cover_get(p, 2, "slow", 0, 1, NULL);
    spotify_cover_get(p, 2, "next", 0, 2, NULL);
    spotify_cover_put_off(p, 2, "slow", 90000);
    CHECK(spotify_cover_due(p, 2) == 1, "one that is put off lets the others go first");
    spotify_cover_get(p, 2, "slow", 89999, 3, NULL);
    CHECK(!p[0].want && !spotify_cover_expired(p, 2, 89999) && spotify_cover_expired(p, 2, 90000), "and comes back later");
    spotify_cover_put_off(NULL, 2, "slow", 0);
    CHECK(!spotify_cover_get(NULL, 3, "a", 0, 0, NULL) && !spotify_cover_get(c, 3, "", 0, 0, NULL) && spotify_cover_due(NULL, 3) == -1 &&
              !spotify_cover_expired(NULL, 3, 0), "nothing");
}

/* REQ-0050: which playlist a knob shows while nobody chooses */
static void test_idle_list(void)
{
    static const char P[] = "spotify:playlist:37i9dQZF1DXcBWIGoYBM5M", A[] = "spotify:album:4aawyAB9vmqN3uQ7FjRGTy", C[] = "chosen", F[] = "first";
    CHECK(spotify_idle_list(P, false, C, F) == P, "the playlist that plays, also when it is in no list");
    CHECK(spotify_idle_list(A, false, C, F) == C && spotify_idle_list(A, true, C, F) == A, "an album only when the knob has it in its list");
    CHECK(spotify_idle_list("", true, C, F) == C && spotify_idle_list(NULL, false, C, F) == C, "nothing plays: the one chosen last");
    CHECK(spotify_idle_list("", false, "", F) == F && spotify_idle_list("", false, NULL, F) == F, "nothing chosen yet: the first");
    CHECK(!spotify_idle_list("", false, "", "")[0] && !spotify_idle_list(NULL, false, NULL, NULL)[0], "no list");
}

int main(void)
{
    test_covers();
    test_idle_list();
    test_icons();
    test_op_state();
    test_needs_device();
    test_caption();
    test_layout();
    test_urls();
    test_tracks();
    test_songs();
    test_op_expect();
    test_asked();
    test_poll();
    printf("spotify_view_core: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
