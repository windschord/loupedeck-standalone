/*
 * Host tests for components/spotify/spotify_core.c: operation / mode tables against the service schema, URI and URL
 * normalisation, volume / seek maths, request bodies and Web API JSON parsing. -Wall -Wextra -Werror (+ ASan/UBSan in CI).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spotify_core.h"
#include "../../config/default_config.h"

static int g_fail, g_checks;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int h_exec(const svc_service_t *s, const char *op, const cJSON *p) { (void)s; (void)op; (void)p; return 0; }
static int h_a(const svc_service_t *s, int k, const svc_mode_t *m, const cJSON *c) { (void)s; (void)k; (void)m; (void)c; return 0; }
static int h_step(const svc_service_t *s, int k, const svc_mode_t *m, const cJSON *c, int n) { (void)s; (void)k; (void)m; (void)c; (void)n; return 0; }
static int h_apply(const svc_service_t *s, int k, const svc_mode_t *m, const cJSON *c, int i) { (void)s; (void)k; (void)m; (void)c; (void)i; return 0; }
static void h_view(const svc_service_t *s, int k, const svc_mode_t *m, const cJSON *c, int cand, int pend, svc_view_t *o)
{
    (void)s; (void)k; (void)m; (void)c; (void)cand; (void)pend; memset(o, 0, sizeof(*o));
}

static svc_service_t sp;

_Static_assert(sizeof(SPOTIFY_OPS) / sizeof(SPOTIFY_OPS[0]) == SPOTIFY_NOPS, "table size");

static void setup(void)
{
    sp = (svc_service_t){ .id = "spotify", .name = "Spotify", .auth = SVC_AUTH_OAUTH_PKCE, .oauth = &SPOTIFY_OAUTH, .setup_help = "x",
                          .ops = SPOTIFY_OPS, .nops = (uint8_t)SPOTIFY_NOPS, .modes = SPOTIFY_MODES, .nmodes = (uint8_t)SPOTIFY_NMODES,
                          .exec = h_exec, .dial_enter = h_a, .dial_step = h_step, .dial_count = h_a, .dial_current = h_a,
                          .dial_apply = h_apply, .dial_view = h_view };
    char err[128] = "";
    svc_registry_reset();
    CHECK(svc_registry_add(&sp, err, sizeof(err)) == 0, "spotify definition is a valid service: %s", err);
}

/* REQ-0043: every Spotify key and dial of the settings the firmware starts with */
static void test_default_config(void)
{
    static const char *const kinds[] = { "keys", "knobs" };
    cJSON *j = cJSON_Parse(DEFAULT_CONFIG);
    const cJSON *p, *e;
    char err[128];
    int n = 0;
    cJSON_ArrayForEach(p, cJSON_GetObjectItem(j, "pages")) {
        for (int k = 0; k < 2; k++) {
            cJSON_ArrayForEach(e, cJSON_GetObjectItem(p, kinds[k])) {
                const cJSON *a = cJSON_GetObjectItem(e, "action"), *d = cJSON_GetObjectItem(e, "dial");
                if (cJSON_GetObjectItem(a, "service")) {
                    n++;
                    CHECK(svc_validate_action(a, err, sizeof(err)), "default key: %s", err);
                }
                if (d) {
                    n++;
                    CHECK(svc_validate_dial(d, err, sizeof(err)), "default dial: %s", err);
                }
            }
        }
    }
    CHECK(n > 15, "found them: %d", n);
    cJSON_Delete(j);
}

static bool act(const char *json, char *err, size_t n)
{
    cJSON *a = cJSON_Parse(json);
    bool ok = svc_validate_action(a, err, n);
    cJSON_Delete(a);
    return ok;
}

static bool dial(const char *json, char *err, size_t n)
{
    cJSON *a = cJSON_Parse(json);
    bool ok = svc_validate_dial(a, err, n);
    cJSON_Delete(a);
    return ok;
}

#define TRK "4uLU6hMCjMI75M1A2tKUQC"
#define PLS "37i9dQZF1DXcBWIGoYBM5M"

static void test_tables(void)
{
    static const char *const ops[] = { "play_pause", "play", "pause", "next", "prev", "volume_up", "volume_down", "volume_set", "shuffle",
                                       "repeat", "play_track", "play_playlist", "transfer_device", "now_playing", "track_list_page" };
    CHECK(SPOTIFY_NOPS == (int)(sizeof(ops) / sizeof(ops[0])), "op count %d", (int)SPOTIFY_NOPS);
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        CHECK(svc_find_op(&sp, ops[i]) != NULL, "op %s exists", ops[i]);
    }
    static const char *const modes[] = { "track", "playlist", "song", "device", "volume", "seek" };
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        CHECK(svc_find_mode(&sp, modes[i]) != NULL, "mode %s exists", modes[i]);
    }
    CHECK(svc_find_mode(&sp, "volume")->kind == SVC_MODE_DELTA && svc_find_mode(&sp, "playlist")->kind == SVC_MODE_SELECT &&
          svc_find_mode(&sp, "device")->kind == SVC_MODE_SELECT && svc_find_mode(&sp, "seek")->kind == SVC_MODE_DELTA, "kinds");
    CHECK(svc_find_mode(&sp, "volume")->flush_ms >= 500 && svc_find_mode(&sp, "seek")->flush_ms >= 500, "a knob that is turned fast does not send a burst of requests");
    CHECK(svc_find_mode(&sp, "playlist")->flush_ms == SVC_DIAL_CANCEL_MS && svc_find_mode(&sp, "song")->flush_ms == SVC_DIAL_CANCEL_MS && svc_find_mode(&sp, "device")->flush_ms == SVC_DIAL_CANCEL_MS,
          "lists drop an unchosen candidate after 5 s (REQ-0046)");
    CHECK(svc_find_mode(&sp, "song")->kind == SVC_MODE_SELECT && svc_find_mode(&sp, "song")->browse == SVC_BROWSE_CHILD &&
          svc_find_mode(&sp, "playlist")->browse == SVC_BROWSE_PARENT && svc_find_mode(&sp, "device")->browse == SVC_BROWSE_NONE, "the song mode browses the playlist mode's candidate (REQ-0047)");

    char err[160];
    static const struct { const char *json; bool ok; } a[] = {
        { "{\"type\":\"service\",\"service\":\"spotify\",\"op\":\"play_pause\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"next\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"volume_up\",\"step\":1}", true },
        { "{\"service\":\"spotify\",\"op\":\"volume_down\",\"step\":100}", true },
        { "{\"service\":\"spotify\",\"op\":\"volume_up\",\"step\":0}", false },
        { "{\"service\":\"spotify\",\"op\":\"volume_up\",\"step\":101}", false },
        { "{\"service\":\"spotify\",\"op\":\"volume_up\",\"step\":2.5}", false },
        { "{\"service\":\"spotify\",\"op\":\"volume_set\",\"value\":0}", true },
        { "{\"service\":\"spotify\",\"op\":\"volume_set\",\"value\":100}", true },
        { "{\"service\":\"spotify\",\"op\":\"volume_set\"}", false },
        { "{\"service\":\"spotify\",\"op\":\"volume_set\",\"value\":101}", false },
        { "{\"service\":\"spotify\",\"op\":\"play_track\",\"uri\":\"spotify:track:" TRK "\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"play_track\",\"uri\":\"https://open.spotify.com/track/" TRK "?si=abc\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"play_track\",\"uri\":\"spotify:playlist:" PLS "\"}", false },
        { "{\"service\":\"spotify\",\"op\":\"play_track\"}", false },
        { "{\"service\":\"spotify\",\"op\":\"play_playlist\",\"uri\":\"spotify:playlist:" PLS "\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"play_playlist\",\"uri\":\"https://open.spotify.com/album/" TRK "\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"play_playlist\",\"uri\":\"spotify:track:" TRK "\"}", false },
        { "{\"service\":\"spotify\",\"op\":\"transfer_device\",\"device\":\"Living Room\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"transfer_device\",\"device\":\"\"}", false },
        { "{\"service\":\"spotify\",\"op\":\"transfer_device\"}", false },
        { "{\"service\":\"spotify\",\"op\":\"now_playing\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"now_playing\",\"caption\":\"title\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"now_playing\",\"caption\":\"artist\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"now_playing\",\"caption\":\"lyrics\"}", false },
        { "{\"service\":\"spotify\",\"op\":\"track_list_page\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"track_list_page\",\"uri\":\"spotify:playlist:" PLS "\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"track_list_page\",\"uri\":\"https://open.spotify.com/album/" TRK "\"}", true },
        { "{\"service\":\"spotify\",\"op\":\"track_list_page\",\"uri\":\"spotify:track:" TRK "\"}", false },
        { "{\"service\":\"spotify\",\"op\":\"track_list_page\",\"page\":2}", false },
        { "{\"service\":\"spotify\",\"op\":\"_link\",\"input\":\"x\"}", false },
        { "{\"service\":\"spotify\",\"op\":\"bogus\"}", false },
        { "{\"type\":\"spotify\",\"op\":\"next\"}", false },
    };
    for (size_t i = 0; i < sizeof(a) / sizeof(a[0]); i++) {
        err[0] = 0;
        bool ok = act(a[i].json, err, sizeof(err));
        CHECK(ok == a[i].ok, "action %s: got %d (%s)", a[i].json, ok, err);
    }
    CHECK(dial("{\"type\":\"service_dial\",\"service\":\"spotify\",\"modes\":[{\"mode\":\"track\"},{\"mode\":\"playlist\"},{\"mode\":\"device\"},"
               "{\"mode\":\"volume\",\"step\":5},{\"mode\":\"seek\",\"seconds\":15}]}", err, sizeof(err)), "full dial: %s", err);
    CHECK(dial("{\"service\":\"spotify\",\"modes\":[{\"mode\":\"playlist\",\"uris\":[\"spotify:playlist:" PLS "\",\"https://open.spotify.com/album/" TRK "\"]}]}",
               err, sizeof(err)), "dial with a fixed list: %s", err);
    CHECK(!dial("{\"service\":\"spotify\",\"modes\":[{\"mode\":\"playlist\",\"uris\":[\"spotify:track:" TRK "\"]}]}", err, sizeof(err)), "track in playlist list");
    CHECK(!dial("{\"service\":\"spotify\",\"modes\":[{\"mode\":\"playlist\",\"uris\":[]}]}", err, sizeof(err)), "empty list");
    CHECK(!dial("{\"service\":\"spotify\",\"modes\":[{\"mode\":\"volume\",\"step\":26}]}", err, sizeof(err)), "volume step range");
    CHECK(!dial("{\"service\":\"spotify\",\"modes\":[{\"mode\":\"seek\",\"seconds\":0}]}", err, sizeof(err)), "seek range");
    cJSON *d = svc_describe(&sp);
    CHECK(d && cJSON_GetArraySize(cJSON_GetObjectItem(d, "ops")) == 15 && cJSON_GetArraySize(cJSON_GetObjectItem(d, "modes")) == 6, "describe");
    cJSON_Delete(d);
}

static void test_uri(void)
{
    char o[SPOTIFY_URI_MAX], err[160];
    static const struct { const char *in; unsigned allowed; unsigned bit; const char *out; } ok[] = {
        { "spotify:track:" TRK, SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "  spotify:track:" TRK " \n", SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "SPOTIFY:track:" TRK, SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "spotify:episode:" TRK, SPOTIFY_T_PLAYABLE, SPOTIFY_T_EPISODE, "spotify:episode:" TRK },
        { "https://open.spotify.com/track/" TRK, SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "https://open.spotify.com/track/" TRK "?si=0123456789abcdef", SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "https://open.spotify.com/track/" TRK "#frag", SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "HTTPS://OPEN.SPOTIFY.COM/track/" TRK, SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "http://open.spotify.com/track/" TRK, SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "open.spotify.com/track/" TRK, SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "https://open.spotify.com/intl-ja/track/" TRK "?si=x", SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "https://open.spotify.com/embed/track/" TRK, SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "https://open.spotify.com/track/" TRK "/", SPOTIFY_T_PLAYABLE, SPOTIFY_T_TRACK, "spotify:track:" TRK },
        { "https://open.spotify.com/playlist/" PLS "?si=x&pt=y", SPOTIFY_T_CONTEXT, SPOTIFY_T_PLAYLIST, "spotify:playlist:" PLS },
        { "spotify:playlist:" PLS, SPOTIFY_T_CONTEXT, SPOTIFY_T_PLAYLIST, "spotify:playlist:" PLS },
        { "spotify:user:someone:playlist:" PLS, SPOTIFY_T_CONTEXT, SPOTIFY_T_PLAYLIST, "spotify:playlist:" PLS },
        { "https://open.spotify.com/user/someone/playlist/" PLS, SPOTIFY_T_CONTEXT, SPOTIFY_T_PLAYLIST, "spotify:playlist:" PLS },
        { "https://open.spotify.com/album/" TRK, SPOTIFY_T_CONTEXT, SPOTIFY_T_ALBUM, "spotify:album:" TRK },
        { "https://open.spotify.com/artist/" TRK, SPOTIFY_T_CONTEXT, SPOTIFY_T_ARTIST, "spotify:artist:" TRK },
        { "spotify:show:" TRK, SPOTIFY_T_CONTEXT, SPOTIFY_T_SHOW, "spotify:show:" TRK },
        { "spotify:track:" TRK, SPOTIFY_T_PLAYABLE | SPOTIFY_T_CONTEXT, SPOTIFY_T_TRACK, "spotify:track:" TRK },
    };
    for (size_t i = 0; i < sizeof(ok) / sizeof(ok[0]); i++) {
        unsigned b = spotify_normalize_uri(ok[i].in, ok[i].allowed, o, sizeof(o), err, sizeof(err));
        CHECK(b == ok[i].bit && !strcmp(o, ok[i].out), "normalize '%s' -> %u '%s' (%s)", ok[i].in, b, o, err);
    }
    static const struct { const char *in; unsigned allowed; const char *errpart; } bad[] = {
        { "", SPOTIFY_T_PLAYABLE, "指定" },
        { "   ", SPOTIFY_T_PLAYABLE, "指定" },
        { "spotify:track:" TRK, SPOTIFY_T_CONTEXT, "プレイリスト" },
        { "spotify:playlist:" PLS, SPOTIFY_T_PLAYABLE, "曲" },
        { "spotify:track:short", SPOTIFY_T_PLAYABLE, "ID" },
        { "spotify:track:" TRK "x", SPOTIFY_T_PLAYABLE, "ID" },
        { "spotify:track:4uLU6hMCjMI75M1A2tKU_C", SPOTIFY_T_PLAYABLE, "ID" },
        { "spotify:bogus:" TRK, SPOTIFY_T_PLAYABLE, "解釈" },
        { "spotify:track", SPOTIFY_T_PLAYABLE, "解釈" },
        { "spotify:track:" TRK ":x", SPOTIFY_T_PLAYABLE, "解釈" },
        { "spotify:user:a:track:" TRK, SPOTIFY_T_PLAYABLE, "解釈" },
        { "https://example.com/track/" TRK, SPOTIFY_T_PLAYABLE, "open.spotify.com" },
        { "https://open.spotify.com.evil.com/track/" TRK, SPOTIFY_T_PLAYABLE, "open.spotify.com" },
        { "https://evil.com/open.spotify.com/track/" TRK, SPOTIFY_T_PLAYABLE, "open.spotify.com" },
        { "https://open.spotify.com/", SPOTIFY_T_PLAYABLE, "解釈" },
        { "https://open.spotify.com/track", SPOTIFY_T_PLAYABLE, "解釈" },
        { "https://open.spotify.com/track/" TRK "/extra", SPOTIFY_T_PLAYABLE, "解釈" },
        { "https://open.spotify.com/search/foo", SPOTIFY_T_PLAYABLE, "解釈" },
        { "just text", SPOTIFY_T_PLAYABLE, "open.spotify.com" },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        err[0] = 0;
        unsigned b = spotify_normalize_uri(bad[i].in, bad[i].allowed, o, sizeof(o), err, sizeof(err));
        CHECK(b == 0 && o[0] == 0 && strstr(err, bad[i].errpart), "reject '%s': %u '%s' err '%s'", bad[i].in, b, o, err);
    }
    char big[400];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    CHECK(spotify_normalize_uri(big, SPOTIFY_T_PLAYABLE, o, sizeof(o), err, sizeof(err)) == 0, "over 300 bytes");
    CHECK(spotify_normalize_uri(NULL, SPOTIFY_T_PLAYABLE, o, sizeof(o), err, sizeof(err)) == 0 &&
          spotify_normalize_uri("spotify:track:" TRK, SPOTIFY_T_PLAYABLE, o, 10, err, sizeof(err)) == 0 &&
          spotify_normalize_uri("spotify:track:" TRK, SPOTIFY_T_PLAYABLE, NULL, 100, NULL, 0) == 0, "bad args");
    CHECK(spotify_normalize_uri("spotify:track:" TRK, SPOTIFY_T_PLAYABLE, o, sizeof(o), NULL, 0) == SPOTIFY_T_TRACK, "NULL err buffer");
    CHECK(spotify_check_playable("spotify:track:" TRK, err, sizeof(err)) && !spotify_check_playable("x", err, sizeof(err)) &&
          spotify_check_context("spotify:album:" TRK, err, sizeof(err)) && !spotify_check_context("spotify:track:" TRK, err, sizeof(err)), "check fns");
    char id[32];
    CHECK(spotify_playlist_id("spotify:playlist:" PLS, id, sizeof(id)) && !strcmp(id, PLS) && !spotify_playlist_id("spotify:album:" PLS, id, sizeof(id)) &&
          !spotify_playlist_id("spotify:playlist:x", id, sizeof(id)) && !spotify_playlist_id(NULL, id, sizeof(id)) &&
          !spotify_playlist_id("spotify:playlist:" PLS, id, 10), "playlist id");
}

static void test_values_and_bodies(void)
{
    CHECK(spotify_clamp_volume(-5) == 0 && spotify_clamp_volume(0) == 0 && spotify_clamp_volume(55) == 55 &&
          spotify_clamp_volume(100) == 100 && spotify_clamp_volume(101) == 100 && spotify_clamp_volume(1 << 30) == 100, "clamp");
    CHECK(spotify_volume_step(50, 5) == 55 && spotify_volume_step(98, 5) == 100 && spotify_volume_step(3, -5) == 0 &&
          spotify_volume_step(0, -100) == 0 && spotify_volume_step(100, 100) == 100 && spotify_volume_step(40, -10) == 30, "step");
    CHECK(spotify_volume_step(2147483647, 100) == 100 && spotify_volume_step(-2147483647 - 1, -100) == 0, "step overflow");
    CHECK(!strcmp(spotify_repeat_next("off"), "context") && !strcmp(spotify_repeat_next("context"), "track") &&
          !strcmp(spotify_repeat_next("track"), "off") && !strcmp(spotify_repeat_next("x"), "context") &&
          !strcmp(spotify_repeat_next(NULL), "context"), "repeat cycle");
    CHECK(spotify_seek_target_ms(30000, 200000, 10) == 40000 && spotify_seek_target_ms(30000, 200000, -10) == 20000 &&
          spotify_seek_target_ms(5000, 200000, -10) == 0 && spotify_seek_target_ms(195000, 200000, 10) == 200000 &&
          spotify_seek_target_ms(-1, 200000, 3) == 3000 && spotify_seek_target_ms(1000, -1, 5) == 6000 &&
          spotify_seek_target_ms(2000000000, 0, 1000000) == 2000000000, "seek target");
    char *b = spotify_body_play_uri("spotify:track:" TRK);
    CHECK(b && !strcmp(b, "{\"uris\":[\"spotify:track:" TRK "\"]}"), "play body: %s", b ? b : "(null)");
    free(b);
    b = spotify_body_play_context("spotify:playlist:" PLS);
    CHECK(b && !strcmp(b, "{\"context_uri\":\"spotify:playlist:" PLS "\"}"), "context body");
    free(b);
    b = spotify_body_transfer("abc\"d");
    CHECK(b && !strcmp(b, "{\"device_ids\":[\"abc\\\"d\"],\"play\":true}"), "transfer body (escaped): %s", b ? b : "(null)");
    free(b);
    CHECK(!spotify_body_play_uri(NULL) && !spotify_body_play_context(NULL) && !spotify_body_transfer(NULL), "NULL bodies");
}

static void test_player_art(void)
{
    spotify_np_t np;
    const char *js = "{\"is_playing\":true,\"context\":{\"uri\":\"spotify:playlist:" PLS "\",\"type\":\"playlist\"},"
                     "\"item\":{\"uri\":\"spotify:track:" TRK "\",\"name\":\"T\",\"album\":{\"images\":["
                     "{\"url\":\"https://i.scdn.co/image/L\",\"width\":640},{\"url\":\"https://i.scdn.co/image/M\",\"width\":300},"
                     "{\"url\":\"https://i.scdn.co/image/S\",\"width\":64}]}}}";
    CHECK(spotify_parse_player(js, &np) && !strcmp(np.art, "https://i.scdn.co/image/M") && !strcmp(np.track_uri, "spotify:track:" TRK) &&
          !strcmp(np.context_uri, "spotify:playlist:" PLS), "art, track uri and context: %s %s %s", np.art, np.track_uri, np.context_uri);
    CHECK(spotify_parse_player("{\"context\":{\"uri\":\"spotify:user:me:collection\"},\"item\":{\"name\":\"x\"}}", &np) &&
          !np.context_uri[0] && !np.art[0] && !np.track_uri[0], "liked songs: no playable context, no art");
    CHECK(spotify_parse_player("{\"context\":null,\"item\":{\"uri\":\"spotify:episode:" TRK "\",\"images\":[{\"url\":\"https://i.scdn.co/image/E\",\"width\":300}]}}", &np) &&
          !strcmp(np.art, "https://i.scdn.co/image/E") && !strcmp(np.track_uri, "spotify:episode:" TRK), "episode images");
    CHECK(spotify_parse_player("{\"item\":{\"show\":{\"images\":[{\"url\":\"https://i.scdn.co/image/Z\",\"width\":300}]}}}", &np) &&
          !strcmp(np.art, "https://i.scdn.co/image/Z"), "show images");
    CHECK(spotify_parse_player("{\"item\":{\"uri\":\"spotify:local:a:b:c:1\",\"album\":{\"images\":3}}}", &np) && !np.track_uri[0] && !np.art[0],
          "local file / bad images");
}

static void test_images(void)
{
    char url[SVC_IMG_URL_MAX];
    cJSON *im = cJSON_Parse("[{\"url\":\"https://i.scdn.co/image/L\",\"width\":640},{\"url\":\"https://i.scdn.co/image/M\",\"width\":300},"
                            "{\"url\":\"https://i.scdn.co/image/S\",\"width\":64}]");
    CHECK(spotify_pick_image(im, 90, url, sizeof(url)) && !strcmp(url, "https://i.scdn.co/image/M"), "smallest >= 90 is the 300 one: %s", url);
    CHECK(spotify_pick_image(im, 300, url, sizeof(url)) && !strcmp(url, "https://i.scdn.co/image/M"), "exactly 300");
    CHECK(spotify_pick_image(im, 301, url, sizeof(url)) && !strcmp(url, "https://i.scdn.co/image/L"), "next size up");
    CHECK(spotify_pick_image(im, 1000, url, sizeof(url)) && !strcmp(url, "https://i.scdn.co/image/L"), "none covers: the largest");
    CHECK(spotify_pick_image(im, 0, url, sizeof(url)) && !strcmp(url, "https://i.scdn.co/image/S"), "min 0: the smallest");
    cJSON_Delete(im);
    im = cJSON_Parse("[{\"url\":\"https://i.scdn.co/image/S\",\"width\":64},{\"url\":\"https://i.scdn.co/image/T\",\"width\":32},"
                     "{\"url\":\"https://i.scdn.co/image/U\",\"width\":null}]");
    CHECK(spotify_pick_image(im, 90, url, sizeof(url)) && !strcmp(url, "https://i.scdn.co/image/S"), "too small: the largest known width");
    cJSON_Delete(im);
    im = cJSON_Parse("[{\"url\":\"https://i.scdn.co/image/A\"},{\"url\":\"https://i.scdn.co/image/B\"}]");
    CHECK(spotify_pick_image(im, 90, url, sizeof(url)) && !strcmp(url, "https://i.scdn.co/image/A"), "no widths: the first");
    cJSON_Delete(im);
    im = cJSON_Parse("[{\"url\":\"http://plain/x\",\"width\":300},{\"width\":300},{\"url\":5},3,{\"url\":\"https://ok/x\",\"width\":-5}]");
    CHECK(spotify_pick_image(im, 90, url, sizeof(url)) && !strcmp(url, "https://ok/x"), "unusable entries skipped, negative width = unknown");
    cJSON_Delete(im);
    im = cJSON_Parse("[{\"url\":\"https://i.scdn.co/image/long\",\"width\":300}]");
    CHECK(!spotify_pick_image(im, 90, url, 10) && url[0] == 0, "does not fit the buffer: never truncated");
    cJSON_Delete(im);
    CHECK(!spotify_pick_image(NULL, 90, url, sizeof(url)) && !url[0], "no array");
    im = cJSON_Parse("{}");
    CHECK(!spotify_pick_image(im, 90, url, sizeof(url)), "object, not array");
    cJSON_Delete(im);
    CHECK(!spotify_pick_image(NULL, 90, NULL, 0), "no buffer");
}

static void test_player_json(void)
{
    spotify_np_t np;
    const char *full =
        "{\"device\":{\"id\":\"abc\",\"name\":\"Living Room\",\"volume_percent\":37},\"shuffle_state\":true,\"repeat_state\":\"track\","
        "\"is_playing\":true,\"item\":{\"name\":\"Song \\u00e9 \\u65e5\\u672c\",\"artists\":[{\"name\":\"A\"},{\"name\":\"B\"},{\"x\":1},{\"name\":\"C\"}],"
        "\"album\":{\"available_markets\":[\"JP\",\"US\"]}}}";
    CHECK(spotify_parse_player(full, &np) && np.active && np.is_playing && np.shuffle && np.volume == 37 && !strcmp(np.repeat, "track") &&
          !strcmp(np.device, "Living Room") && !strcmp(np.title, "Song \xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac") && !strcmp(np.artist, "A, B, C"), "full player state (%s | %s)", np.title, np.artist);
    CHECK(spotify_parse_player("{\"device\":{\"name\":\"X\",\"volume_percent\":null},\"is_playing\":false,\"item\":null}", &np) &&
          np.active && !np.is_playing && np.volume == -1 && !np.title[0] && !np.artist[0] && !strcmp(np.repeat, "off") && !np.shuffle, "null volume / item");
    CHECK(spotify_parse_player("{\"device\":{\"volume_percent\":250},\"item\":{\"name\":\"Ep\",\"show\":{\"name\":\"The Show\"},\"artists\":[]}}", &np) &&
          np.volume == 100 && !strcmp(np.title, "Ep") && !strcmp(np.artist, "The Show"), "episode + clamped volume");
    CHECK(spotify_parse_player("{\"item\":{\"name\":5,\"artists\":3},\"repeat_state\":\"bogus\",\"device\":3}", &np) && !np.title[0] &&
          !strcmp(np.repeat, "off") && np.volume == -1, "wrong types ignored");
    CHECK(spotify_parse_player("{}", &np) && np.active && np.volume == -1 && np.progress_ms == -1 && np.duration_ms == -1, "empty object");
    CHECK(!spotify_parse_player("", &np) && !np.active, "empty text");
    CHECK(!spotify_parse_player("[1]", &np) && !spotify_parse_player("not json", &np) && !spotify_parse_player(NULL, &np) &&
          !spotify_parse_player("{\"a\":", &np), "non objects");
    /* long strings are cut on a character boundary */
    char js[2048];
    char name[400];
    size_t o = 0;
    for (int i = 0; i < 120; i++) {   /* 120 x 3 bytes = 360 bytes */
        memcpy(name + o, "\xe6\x97\xa5", 3);
        o += 3;
    }
    name[o] = 0;
    snprintf(js, sizeof(js), "{\"device\":{\"name\":\"%s\"},\"item\":{\"name\":\"%s\",\"artists\":[{\"name\":\"%s\"},{\"name\":\"%s\"}]}}", name, name, name, name);
    CHECK(spotify_parse_player(js, &np), "long strings parse");
    CHECK(strlen(np.title) == 303 && strlen(np.artist) <= 303 && strlen(np.device) == 126, "cut at char boundary: %zu %zu %zu", strlen(np.title), strlen(np.artist), strlen(np.device));
    CHECK(strlen(np.title) % 3 == 0 && strlen(np.artist) % 3 == 0 && strlen(np.device) % 3 == 0, "no split sequences");
    {   /* the separator is only added when at least one character of the next name fits */
        const size_t max = sizeof(np.artist) - 1;
        char first[SVC_NAME_MAX], js2[SVC_NAME_MAX + 100];
        memset(first, 'a', max - 1);
        first[max - 1] = 0;
        snprintf(js2, sizeof(js2), "{\"item\":{\"name\":\"t\",\"artists\":[{\"name\":\"%s\"},{\"name\":\"B\"}]}}", first);
        CHECK(spotify_parse_player(js2, &np) && !strcmp(np.artist, first), "no dangling separator (%zu)", strlen(np.artist));
        first[max - 3] = 0;   /* + ", " + 1 character = max */
        snprintf(js2, sizeof(js2), "{\"item\":{\"name\":\"t\",\"artists\":[{\"name\":\"%s\"},{\"name\":\"B\"}]}}", first);
        CHECK(spotify_parse_player(js2, &np) && strlen(np.artist) == max && !strcmp(np.artist + max - 3, ", B"), "name that just fits is kept");
    }
    CHECK(strstr(np.artist, ", ") == NULL || strlen(np.artist) < sizeof(np.artist), "artist stays inside the buffer");
}

static void test_lists(void)
{
    spotify_playlist_t pl[4];
    const char *js = "{\"items\":[{\"name\":\"Morning \\u65e5\",\"uri\":\"spotify:playlist:" PLS "\",\"tracks\":{\"total\":3}},null,"
                     "{\"name\":\"\",\"uri\":\"spotify:playlist:" PLS "\"},{\"name\":\"NoUri\"},{\"name\":\"BadUri\",\"uri\":\"spotify:album:" TRK "\"},"
                     "{\"name\":\"Second\",\"uri\":\"spotify:playlist:" TRK "\"},{\"name\":\"Third\",\"uri\":\"spotify:playlist:" PLS "\"},"
                     "{\"name\":\"Fourth\",\"uri\":\"spotify:playlist:" PLS "\"},{\"name\":\"Fifth\",\"uri\":\"spotify:playlist:" PLS "\"}],\"total\":9}";
    int n = spotify_parse_playlists(js, pl, 3);
    CHECK(n == 3 && !strcmp(pl[0].name, "Morning \xe6\x97\xa5") && !strcmp(pl[0].uri, "spotify:playlist:" PLS) && !strcmp(pl[1].name, "Second") &&
          !strcmp(pl[2].name, "Third"), "playlists: %d", n);
    CHECK(spotify_parse_playlists("{\"items\":[{\"name\":\"A\",\"uri\":\"spotify:playlist:37i9dQZF1DXcBWIGoYBM5M\",\"images\":null},"
                                  "{\"name\":\"B\",\"uri\":\"spotify:playlist:37i9dQZF1DXcBWIGoYBM5N\",\"images\":[{\"url\":\"https://x/640\",\"width\":640},"
                                  "{\"url\":\"https://x/300\",\"width\":300},{\"url\":\"https://x/60\",\"width\":60}]},"
                                  "{\"name\":\"C\",\"uri\":\"spotify:playlist:37i9dQZF1DXcBWIGoYBM5P\",\"images\":[{\"url\":\"https://x/own\",\"width\":null}]}]}",
                                  pl, 3) == 3 && !pl[0].art[0] && !strcmp(pl[1].art, "https://x/300") && !strcmp(pl[2].art, "https://x/own"), "playlist pictures");
    CHECK(spotify_parse_playlists("{\"items\":[]}", pl, 3) == 0 && spotify_parse_playlists("{}", pl, 3) == 0, "empty playlists");
    CHECK(spotify_parse_playlists("x", pl, 3) == -1 && spotify_parse_playlists(NULL, pl, 3) == -1 && spotify_parse_playlists("[]", pl, 3) == -1, "bad playlists json");
    CHECK(spotify_playlists_more("{\"items\":[],\"next\":\"https://api.spotify.com/v1/me/playlists?offset=20&limit=20\"}"), "more: next url");
    CHECK(!spotify_playlists_more("{\"items\":[],\"next\":null}") && !spotify_playlists_more("{\"items\":[]}") &&
          !spotify_playlists_more("{\"next\":\"\"}") && !spotify_playlists_more("x") && !spotify_playlists_more(NULL), "no more");
    char longname[400];
    memset(longname, 'a', 350);
    longname[350] = 0;
    char buf[600];
    snprintf(buf, sizeof(buf), "{\"items\":[{\"name\":\"%s\",\"uri\":\"spotify:playlist:" PLS "\"}]}", longname);
    CHECK(spotify_parse_playlists(buf, pl, 3) == 1 && strlen(pl[0].name) == SVC_NAME_MAX - 1, "long name cut");

    spotify_device_t dv[4];
    const char *dj = "{\"devices\":[{\"id\":\"d1\",\"name\":\"Living Room\",\"is_active\":false,\"is_restricted\":false,\"volume_percent\":30},"
                     "{\"id\":null,\"name\":\"Web\",\"is_active\":false},{\"id\":\"d2\",\"name\":\"Kitchen\",\"is_active\":true,\"volume_percent\":null},"
                     "{\"id\":\"d3\",\"name\":\"Locked\",\"is_restricted\":true},{\"id\":\"d4\",\"name\":\"Phone\",\"volume_percent\":250},{\"id\":\"d5\"}]}";
    n = spotify_parse_devices(dj, dv, 4);
    CHECK(n == 3 && !strcmp(dv[0].id, "d1") && dv[0].volume == 30 && !dv[0].active && dv[1].active && dv[1].volume == -1 && dv[2].volume == 100, "devices: %d", n);
    CHECK(spotify_parse_devices(dj, dv, 2) == 2, "device cap");
    CHECK(spotify_parse_devices("{\"devices\":[]}", dv, 4) == 0 && spotify_parse_devices("x", dv, 4) == -1 && spotify_parse_devices(NULL, dv, 4) == -1, "device edge");
    CHECK(spotify_active_device(dv, 3) == 1 && spotify_active_device(dv, 1) == -1 && spotify_active_device(NULL, 0) == -1, "active device");
    n = 3;
    CHECK(spotify_find_device(dv, n, "d2") == 1 && spotify_find_device(dv, n, "living room") == 0 && spotify_find_device(dv, n, "KITCHEN") == 1 &&
          spotify_find_device(dv, n, "pho") == 2 && spotify_find_device(dv, n, "nope") == -1 && spotify_find_device(dv, n, "") == -1 &&
          spotify_find_device(NULL, n, "x") == -1 && spotify_find_device(dv, n, NULL) == -1, "find device");
    CHECK(spotify_find_device(dv, n, "Kitchen") == 1, "exact name wins over substring");
    char nm[16];
    CHECK(spotify_parse_name("{\"name\":\"My List\",\"x\":1}", nm, sizeof(nm)) && !strcmp(nm, "My List") && !spotify_parse_name("{}", nm, sizeof(nm)) &&
          !spotify_parse_name("x", nm, sizeof(nm)) && !spotify_parse_name(NULL, nm, sizeof(nm)) && !spotify_parse_name("{\"name\":\"a\"}", nm, 0) &&
          !spotify_parse_name("{\"name\":\"\"}", nm, sizeof(nm)), "playlist name");
}

#define NKEYS 128
static void test_cand(void)
{
    static spotify_cand_t tab[NKEYS];
    memset(tab, 0, sizeof(tab));
    spotify_playlist_t pl[3] = { { "A", "spotify:playlist:aaa", "" }, { "B", "spotify:playlist:bbb", "" }, { "C", "spotify:playlist:ccc", "" } };
    spotify_device_t dv[2] = { { "dev1", "Phone", false, 10 }, { "dev2", "PC", true, 20 } };
    int k0 = SVC_DIAL_KEY(0, 3), k1 = SVC_DIAL_KEY(1, 3), k2 = SVC_DIAL_KEY(2, 3);
    CHECK(k0 != k1 && k1 != k2 && k0 != SVC_DIAL_KEY(0, 4), "keys are unique per page and knob");
    CHECK(SVC_DIAL_KEY(15, 6) < NKEYS && SVC_DIAL_KEYS == NKEYS, "key range");

    CHECK(spotify_cand_find_playlist(tab, NKEYS, k0, pl, 3) == SPOTIFY_CAND_NONE, "nothing recorded: abort marker, never an index");
    spotify_cand_set(tab, NKEYS, k0, "spotify:playlist:bbb");
    CHECK(spotify_cand_find_playlist(tab, NKEYS, k0, pl, 3) == 1, "playlist found by identity");
    /* the list is re-fetched and reordered: the identity still names the same playlist */
    spotify_playlist_t re[3] = { { "C", "spotify:playlist:ccc", "" }, { "A", "spotify:playlist:aaa", "" }, { "B", "spotify:playlist:bbb", "" } };
    CHECK(spotify_cand_find_playlist(tab, NKEYS, k0, re, 3) == 2, "list reorder: identity, not index");
    spotify_playlist_t gone[2] = { { "A", "spotify:playlist:aaa", "" }, { "C", "spotify:playlist:ccc", "" } };
    CHECK(spotify_cand_find_playlist(tab, NKEYS, k0, gone, 2) == -1, "removed from the list: -1");
    CHECK(spotify_cand_find_playlist(tab, NKEYS, k0, NULL, 0) == -1, "empty list: -1");

    /* page switch: the same hardware knob on another page redraws; it must not touch this page's candidate */
    spotify_cand_set(tab, NKEYS, k1, NULL);   /* page 1 redraw with no candidate */
    spotify_cand_set(tab, NKEYS, k2, "spotify:playlist:aaa");
    CHECK(spotify_cand_find_playlist(tab, NKEYS, k0, pl, 3) == 1, "page switch redraw keeps page 0's candidate");
    CHECK(spotify_cand_find_playlist(tab, NKEYS, k1, pl, 3) == SPOTIFY_CAND_NONE, "page 1 has none");
    CHECK(spotify_cand_find_playlist(tab, NKEYS, k2, pl, 3) == 0, "page 2 has its own");
    spotify_cand_set(tab, NKEYS, k0, NULL);
    CHECK(spotify_cand_find_playlist(tab, NKEYS, k0, pl, 3) == SPOTIFY_CAND_NONE, "forgotten after apply / redraw");

    spotify_cand_set(tab, NKEYS, k0, "dev2");
    CHECK(spotify_cand_find_device(tab, NKEYS, k0, dv, 2) == 1, "device by id");
    spotify_device_t dv2[2] = { { "dev2", "PC", true, 20 }, { "dev1", "Phone", false, 10 } };
    CHECK(spotify_cand_find_device(tab, NKEYS, k0, dv2, 2) == 0, "device list reorder");
    spotify_cand_set(tab, NKEYS, k0, NULL);
    CHECK(spotify_cand_find_device(tab, NKEYS, k0, dv2, 2) == SPOTIFY_CAND_NONE, "no device identity: abort marker");
    spotify_cand_set(tab, NKEYS, -1, "x");
    spotify_cand_set(tab, NKEYS, NKEYS, "x");
    spotify_cand_set(NULL, NKEYS, 0, "x");
    CHECK(spotify_cand_find_device(tab, NKEYS, -1, dv, 2) == SPOTIFY_CAND_NONE && spotify_cand_find_playlist(tab, NKEYS, NKEYS, pl, 3) == SPOTIFY_CAND_NONE,
          "out-of-range keys are ignored");
    char longid[SPOTIFY_URI_MAX + 20];
    memset(longid, 'z', sizeof(longid) - 1);
    longid[sizeof(longid) - 1] = 0;
    spotify_cand_set(tab, NKEYS, k0, longid);   /* truncated, NUL-terminated */
    CHECK(strlen(tab[k0].id) == SPOTIFY_URI_MAX - 1, "over-long identity is truncated");
}

int main(void)
{
    setup();
    test_default_config();
    for (int i = 0; i < SPOTIFY_NMODES; i++) {   /* side screen head line: a symbol (U+E000..F8FF, 3 UTF-8 bytes), never Japanese */
        const unsigned char *ic = (const unsigned char *)SPOTIFY_MODES[i].icon;
        CHECK(ic && strlen((const char *)ic) == 3 && ic[0] == 0xEF, "mode %s has a symbol icon", SPOTIFY_MODES[i].id);
    }
    test_tables();
    test_uri();
    test_values_and_bodies();
    test_images();
    test_player_json();
    test_player_art();
    test_lists();
    test_cand();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
