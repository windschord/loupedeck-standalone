/* What the owner is told when the password, a token or the physical reset cannot be saved in NVS (REQ-0055), and what is then
 * in use now and after a restart: auth_service.c with NVS in RAM, and the texts on the device (auth_screen.c). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
static int g_no_mem;    /* the next malloc() of auth_service.c fails */
static void *test_malloc(size_t n) { return g_no_mem-- > 0 ? NULL : (g_no_mem = 0, malloc(n)); }
#define malloc test_malloc
#include "../auth_service.c"
#undef malloc
#include "auth_screen.h"

static int g_checks, g_fail;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#undef auth_pbkdf2_sha256
int auth_pbkdf2_sha256(const uint8_t *pw, size_t pl, const uint8_t *salt, size_t sl, uint32_t iter, uint8_t *out, size_t outlen);
int test_pbkdf2(const uint8_t *pw, size_t pl, const uint8_t *salt, size_t sl, uint32_t iter, uint8_t *out, size_t outlen)
{
    return auth_pbkdf2_sha256(pw, pl, salt, sl, iter > 1000 ? iter / 1000 : iter, out, outlen);
}

/* ---- NVS: the two keys of the namespace */
static struct { char rec[4096]; size_t n; bool ops; } g_nvs;
static bool g_read_only, g_rec_fails, g_commit_fails, g_ops_fails;
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    CHECK(strcmp(ns, "auth") == 0);
    *h = 1;
    return mode == NVS_READWRITE && g_read_only ? ESP_ERR_NVS_READ_ONLY : ESP_OK;
}
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return g_commit_fails ? ESP_FAIL : ESP_OK; }
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    (void)h;
    if (strcmp(key, NVS_KEY) != 0 || !g_nvs.n) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    memcpy(out, g_nvs.rec, g_nvs.n);
    *len = g_nvs.n;
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *v, size_t len)
{
    (void)h;
    if (g_rec_fails || strcmp(key, NVS_KEY) != 0 || len > sizeof(g_nvs.rec)) {
        return ESP_FAIL;
    }
    memcpy(g_nvs.rec, v, len);
    g_nvs.n = len;
    return ESP_OK;
}
esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out)
{
    (void)h;
    *out = 1;
    return strcmp(key, NVS_KEY_OPS) == 0 && g_nvs.ops ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t v)
{
    (void)h;
    g_nvs.ops = strcmp(key, NVS_KEY_OPS) == 0 && v;
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    (void)h;
    if (g_ops_fails) {
        return ESP_FAIL;
    }
    if (strcmp(key, NVS_KEY) == 0) {
        g_nvs.n = 0;
    } else {
        g_nvs.ops = false;
    }
    return ESP_OK;
}

/* ---- the device */
static int64_t g_us;
static int g_notified;
int64_t esp_timer_get_time(void) { return g_us; }
esp_err_t esp_timer_create(const esp_timer_create_args_t *a, esp_timer_handle_t *out) { (void)a; *out = NULL; return ESP_OK; }
static void notified(void) { g_notified++; }

static void boot(void)
{
    free(s_lock);
    free(s_rlock);
    memset(&s_auth, 0, sizeof(s_auth));
    s_done_ms = 0;
    s_reset_ok = s_ops_unsaved = false;
    s_last_view_key = 0;
    g_us = 1000000;
    CHECK(auth_service_init(false) == ESP_OK);
    auth_service_set_ui_notify(notified);
}

static void pass_ms(int ms)
{
    for (; ms > 0; ms -= 200) {
        g_us += 200000;
        timer_cb(NULL);
    }
}

static void press_reset(void)
{
    auth_service_ld_connected(true);    /* only then, or after the start, a reset is possible */
    auth_service_button(AUTH_RESET_BUTTON_ID, true);
    pass_ms(AUTH_RESET_HOLD_MS + 400);
    auth_service_button(AUTH_RESET_BUTTON_ID, false);
    pass_ms(400);
    auth_service_button(AUTH_RESET_BUTTON_ID, true);
    auth_service_button(AUTH_RESET_BUTTON_ID, false);
}

/* The four labels, "|" between them; "" if nothing is shown. */
static const char *screen(auth_screen_kind_t *kind)
{
    static char out[100];
    auth_reset_view_t v;
    auth_screen_t s;
    auth_service_reset_view(&v);
    out[0] = 0;
    if (auth_screen(&v, &s)) {
        CHECK(s.large == (s.kind == AUTH_SCREEN_SETUP ? 1 : -1));
        snprintf(out, sizeof(out), "%s|%s|%s|%s", s.label[0], s.label[1], s.label[2], s.label[3]);
        *kind = s.kind;
    }
    return out;
}

static bool shows(auth_screen_kind_t kind, const char *text)
{
    auth_screen_kind_t k = AUTH_SCREEN_PROGRESS;
    const char *s = screen(&k);
    const bool ok = strcmp(s, text) == 0 && (!*s || k == kind);
    if (!ok) {
        printf("on the screen (%d): %s\n", (int)k, s);
    }
    return ok;
}

static bool setup_screen(const char *head)
{
    char t[100];
    snprintf(t, sizeof(t), "%s|%s|ENTER IT IN|THE WEB UI", head, s_auth.setup_code);
    return strlen(s_auth.setup_code) == AUTH_SETUP_CODE_LEN && shows(AUTH_SCREEN_SETUP, t);
}

#define PW1 "correct-horse-1"
#define PW2 "correct-horse-2"
static uint32_t g_wait;
static char g_sid[AUTH_SESSION_ID_LEN + 1];
static auth_err_t setup(const char *pw)
{
    char code[AUTH_SETUP_CODE_LEN + 1];
    strcpy(code, s_auth.setup_code);
    return auth_service_setup(pw, strlen(pw), code, strlen(code), 1, g_sid, &g_wait);
}
static bool login(const char *pw) { return auth_service_login(pw, strlen(pw), 1, g_sid, &g_wait) == AUTH_OK; }

static void new_device(void)
{
    memset(&g_nvs, 0, sizeof(g_nvs));
    g_read_only = g_rec_fails = g_commit_fails = false;
    boot();
    CHECK(setup_screen("SETUP CODE") && setup(PW1) == AUTH_OK && shows(0, ""));
}

/* ---- tests */
static void test_reset_saved(void)
{
    new_device();
    CHECK(auth_service_set_ops_open(true) == AUTH_OK);
    press_reset();
    CHECK(shows(AUTH_SCREEN_DONE, "PASSWORD|CLEARED|SET A NEW ONE|IN THE WEB UI") && !g_nvs.ops);
    pass_ms(DONE_SHOW_MS);
    CHECK(setup_screen("SETUP CODE"));
    boot();
    CHECK(auth_service_kind() == AUTH_UNSET && setup(PW2) == AUTH_OK && login(PW2) && !auth_service_ops_open());
}

#define FAILED "RESET FAILED|NOTHING CHANGED|RESTART AND|TRY AGAIN"
/* Refused, and that is said: the old password works, now and after a restart. Nobody is locked out, as they would be without the
 * old password and without a way to save a new one. */
static void test_reset_not_saved(void)
{
    for (int how = 0; how < 3; how++) {
        new_device();
        CHECK(auth_service_set_ops_open(true) == AUTH_OK);
        *(how == 0 ? &g_read_only : how == 1 ? &g_rec_fails : &g_commit_fails) = true;
        const size_t before = g_nvs.n;
        g_notified = 0;
        press_reset();
        CHECK(shows(AUTH_SCREEN_ALERT, FAILED) && g_notified > 0);
        CHECK(auth_service_kind() == AUTH_SET && login(PW1) && auth_service_ops_open());
        g_notified = 0;
        pass_ms(DONE_SHOW_MS);
        CHECK(shows(0, "") && g_notified > 0);
        if (how == 2) {
            continue;       /* a commit that fails says nothing about what is stored */
        }
        CHECK(g_nvs.n == before);
        boot();
        CHECK(shows(0, "") && login(PW1) && auth_service_ops_open());
        g_read_only = g_rec_fails = false;      /* "try again": it works now */
        press_reset();
        CHECK(shows(AUTH_SCREEN_DONE, "PASSWORD|CLEARED|SET A NEW ONE|IN THE WEB UI"));
        boot();
        CHECK(auth_service_kind() == AUTH_UNSET && setup(PW2) == AUTH_OK && login(PW2) && !login(PW1));
    }
}

/* "Credentials are needed" works at once, but a restart undoes it: said as long as it is so */
static void test_ops_not_saved(void)
{
    new_device();
    CHECK(auth_service_set_ops_open(true) == AUTH_OK && !auth_service_ops_unsaved());
    g_read_only = true;
    CHECK(auth_service_set_ops_open(false) == AUTH_E_IO && !auth_service_ops_open() && auth_service_ops_unsaved());
    boot();
    CHECK(auth_service_ops_open() && !auth_service_ops_unsaved());      /* as it was said */
    CHECK(auth_service_set_ops_open(false) == AUTH_E_IO && auth_service_ops_unsaved());
    g_read_only = false;
    CHECK(auth_service_set_ops_open(false) == AUTH_OK && !auth_service_ops_unsaved());
    boot();
    CHECK(!auth_service_ops_open());
    g_read_only = true;     /* off could not be saved: it stays on, also after a restart */
    CHECK(auth_service_set_ops_open(true) == AUTH_E_IO && !auth_service_ops_open() && !auth_service_ops_unsaved());
    CHECK(auth_service_set_ops_open(false) == AUTH_OK);     /* needed already, in NVS as well */
    g_read_only = false;    /* reset, but the mark stays: without a password it says nothing, and the next password removes it */
    CHECK(auth_service_set_ops_open(true) == AUTH_OK);
    g_ops_fails = true;
    press_reset();
    CHECK(auth_service_kind() == AUTH_UNSET && g_nvs.ops && !auth_service_ops_unsaved() && setup(PW2) == AUTH_E_IO);
    g_ops_fails = false;
    CHECK(setup(PW2) == AUTH_OK && !g_nvs.ops && !auth_service_ops_unsaved());
}

/* NVS was erased at boot: a reset that fails does not hide that */
static void test_creds_lost(void)
{
    char want[100];
    memset(&g_nvs, 0, sizeof(g_nvs));
    boot();
    s_creds_lost = true;
    g_read_only = true;
    press_reset();
    CHECK(shows(AUTH_SCREEN_ALERT, FAILED));
    pass_ms(DONE_SHOW_MS);
    snprintf(want, sizeof(want), "CREDENTIALS LOST|%s|ENTER IT IN|THE WEB UI", s_auth.setup_code);
    CHECK(shows(AUTH_SCREEN_SETUP, want));
    g_read_only = false;
    press_reset();
    pass_ms(DONE_SHOW_MS);
    CHECK(setup_screen("SETUP CODE"));
}

static void test_reset_failed(void)
{
    new_device();
    auth_service_button(AUTH_RESET_BUTTON_ID, true);
    pass_ms(AUTH_RESET_HOLD_MS + 400);
    auth_service_button(AUTH_RESET_BUTTON_ID, false);
    CHECK(shows(AUTH_SCREEN_ALERT, "RESET PW?|PRESS BTN 8|TO CONFIRM|15 s LEFT"));
    g_no_mem = 1;
    auth_service_button(AUTH_RESET_BUTTON_ID, true);
    CHECK(shows(AUTH_SCREEN_ALERT, FAILED));
    CHECK(login(PW1));
    pass_ms(DONE_SHOW_MS);
    CHECK(shows(0, ""));
    s_crypto_ok = false;
    press_reset();
    CHECK(shows(AUTH_SCREEN_ALERT, FAILED));
}

/* What the Web UI changes is refused and stays as it was, now and after a restart */
static void test_refused(void)
{
    char tok[AUTH_TOKEN_STR_LEN + 1], tok2[AUTH_TOKEN_STR_LEN + 1];
    uint32_t id, id2;
    auth_token_info_t l[AUTH_MAX_TOKENS];
    new_device();
    CHECK(auth_service_token_create("a", 1, tok, &id) == AUTH_OK);
    g_read_only = true;
    CHECK(auth_service_change_password(PW1, strlen(PW1), PW2, strlen(PW2), 1, &g_wait) == AUTH_E_IO);
    CHECK(auth_service_token_create("b", 1, tok2, &id2) == AUTH_E_IO && auth_service_token_revoke(id) == AUTH_E_IO);
    CHECK(auth_service_set_ops_open(true) == AUTH_E_IO && !auth_service_ops_open());
    for (int i = 0; i < 2; i++) {
        CHECK(login(PW1) && !login(PW2) && auth_service_token_list(l, AUTH_MAX_TOKENS) == 1 && l[0].id == id);
        boot();
    }
}

static void test_screen(void)
{
    auth_screen_t s;
    auth_reset_view_t v = { .state = AUTH_RST_HOLDING, .held_ms = 3900, .setup_active = true };
    CHECK(auth_screen(&v, &s) && s.kind == AUTH_SCREEN_PROGRESS && strcmp(s.label[0], "RESET PW") == 0 && strcmp(s.label[2], "3 / 10 s") == 0);
    v = (auth_reset_view_t){ .setup_locked = true };
    CHECK(auth_screen(&v, &s) && s.kind == AUTH_SCREEN_ALERT && strcmp(s.label[0], "SETUP LOCKED") == 0);
    v = (auth_reset_view_t){ .setup_active = true, .creds_lost = true, .setup_code = "123456" };
    CHECK(auth_screen(&v, &s) && s.kind == AUTH_SCREEN_SETUP && strcmp(s.label[0], "CREDENTIALS LOST") == 0 && strcmp(s.label[1], "123456") == 0);
}

int main(void)
{
    test_reset_saved();
    test_reset_not_saved();
    test_ops_not_saved();
    test_creds_lost();
    test_reset_failed();
    test_refused();
    test_screen();
    printf("test_auth_service: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
