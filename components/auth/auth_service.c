#include "auth_service.h"
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "auth_store.h"
#include "nvs.h"

static const char *TAG = "auth";

#define CLOCK_VALID_MIN 1704067200u   /* 2024-01-01 */
#define CLOCK_VALID_MAX 4102444800u   /* 2100-01-01 */
#define DONE_SHOW_MS 6000u

static auth_t s_auth;
static SemaphoreHandle_t s_lock;     /* s_auth */
static SemaphoreHandle_t s_rlock;    /* s_reset and the view bookkeeping */
static auth_reset_t s_reset;
static uint64_t s_done_ms;
static bool s_reset_ok;       /* of the reset at s_done_ms */
static void (*s_notify)(void);
static esp_timer_handle_t s_timer;
static uint32_t s_last_view_key;
static bool s_crypto_ok;      /* RNG seeded and PBKDF2 self-test passed; otherwise every credential operation is refused */
static bool s_creds_lost;     /* nvs_flash_erase() ran at boot: the credential record (if any) was wiped */
static bool s_ops_unsaved;    /* s_lock: credentials are needed again for every API, but NVS still says that they are not */

/* ---- credential storage: NVS namespace "auth", key "rec" (not LittleFS: POST /api/storage/format must not erase it).
 * One blob per commit: NVS keeps the old value until the new one is written, so a power cut leaves one complete record. */
#define NVS_NS  "auth"
#define NVS_KEY "rec"
/* u8, only present while the state / button press API is open (REQ-0034). Not part of the record: a firmware without this
 * setting would take a record with an unknown line for a corrupt one. */
#define NVS_KEY_OPS "ops_open"

static int nvs_rd(void *ctx, char *buf, size_t cap, size_t *n)
{
    (void)ctx;
    nvs_handle_t h;
    esp_err_t e = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (e == ESP_ERR_NVS_NOT_FOUND) {
        return 1;   /* namespace never written: first boot */
    }
    if (e != ESP_OK) {
        return -1;
    }
    size_t sz = cap;
    e = nvs_get_blob(h, NVS_KEY, buf, &sz);
    nvs_close(h);
    if (e == ESP_ERR_NVS_NOT_FOUND) {
        return 1;
    }
    if (e != ESP_OK) {
        return -1;
    }
    *n = sz;
    return 0;
}

static int nvs_wr(void *ctx, const char *buf, size_t n)
{
    (void)ctx;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return -1;
    }
    esp_err_t e = nvs_set_blob(h, NVS_KEY, buf, n);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK ? 0 : -1;
}

static void nvs_er(void *ctx)
{
    (void)ctx;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, NVS_KEY);
        nvs_commit(h);
        nvs_close(h);
    }
}

static bool ops_open_read(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_KEY_OPS, &v) != ESP_OK) {
            v = 0;      /* missing or unreadable: credentials are needed */
        }
        nvs_close(h);
    }
    return v == 1;
}

static bool ops_open_put(bool open)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = open ? nvs_set_u8(h, NVS_KEY_OPS, 1) : nvs_erase_key(h, NVS_KEY_OPS);
    if (e == ESP_ERR_NVS_NOT_FOUND) {
        e = ESP_OK;     /* nothing to erase */
    }
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

static bool ops_open_write(bool open)
{
    const bool ok = ops_open_put(open);
    s_ops_unsaved = !ok && ops_open_read();     /* after a failure s_auth.ops_open is always false */
    return ok;
}

static const auth_backend_t s_nvs = { .read = nvs_rd, .write = nvs_wr, .erase = nvs_er, .ctx = NULL };

static uint64_t now_ms(void) { return (uint64_t)(esp_timer_get_time() / 1000); }

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

uint32_t auth_service_wallclock(void)
{
    time_t t = time(NULL);
    return (t >= (time_t)CLOCK_VALID_MIN && t < (time_t)CLOCK_VALID_MAX) ? (uint32_t)t : 0;
}

void auth_service_clock_hint(uint32_t unix_s)
{
    if (auth_service_wallclock() != 0 || unix_s < CLOCK_VALID_MIN || unix_s >= CLOCK_VALID_MAX) {
        return;
    }
    struct timeval tv = { .tv_sec = (time_t)unix_s, .tv_usec = 0 };
    settimeofday(&tv, NULL);
}

/* Persist `cand` and, only if that worked, make it the live state. Called with the lock held. */
static auth_err_t commit_locked(const auth_t *cand)
{
    if (auth_store_save_b(cand, &s_nvs) != AUTH_OK) {
        ESP_LOGE(TAG, "could not save the credential file");
        return AUTH_E_IO;
    }
    memcpy(&s_auth, cand, sizeof(s_auth));
    return AUTH_OK;
}

/* False: nothing was changed, like every other change that cannot be saved: without the old password, and with no way to save a new
 * one, nobody could log in until the restart that brings the old one back. */
static bool do_reset(void)
{
    if (!s_crypto_ok) {
        ESP_LOGE(TAG, "reset refused: crypto self-test/RNG failed, credentials stay disabled");
        return false;
    }
    auth_t *cand = malloc(sizeof(*cand));
    if (!cand) {
        ESP_LOGE(TAG, "reset: out of memory");
        return false;
    }
    lock();
    memcpy(cand, &s_auth, sizeof(*cand));
    auth_reset_password(cand);
    const bool saved = commit_locked(cand) == AUTH_OK;
    if (saved && !ops_open_write(false)) {
        ESP_LOGE(TAG, "reset: could not turn the API authentication back on in NVS (tried again before the next password is set)");
    }
    s_creds_lost = s_creds_lost && !saved;
    unlock();
    free(cand);
    if (saved) {
        ESP_LOGW(TAG, "password reset by the physical button (API tokens kept)");
    } else {
        ESP_LOGE(TAG, "reset: could not save; nothing was changed");
    }
    return saved;
}

static void notify_ui(void)
{
    if (s_notify) {
        s_notify();
    }
}

static void timer_cb(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_rlock, portMAX_DELAY);
    uint64_t t = now_ms();
    auth_reset_tick(&s_reset, t);
    uint32_t key = ((uint32_t)s_reset.state << 28) | (auth_reset_held_ms(&s_reset, t) / 500) << 12 |
                   (auth_reset_confirm_left_ms(&s_reset, t) / 500) << 4 |
                   ((s_done_ms && t - s_done_ms < DONE_SHOW_MS) ? 1u : 0u);
    bool changed = key != s_last_view_key;
    s_last_view_key = key;
    xSemaphoreGive(s_rlock);
    if (changed) {
        notify_ui();
    }
}

esp_err_t auth_service_init(bool nvs_was_erased)
{
    s_lock = xSemaphoreCreateMutex();
    s_rlock = xSemaphoreCreateMutex();
    if (!s_lock || !s_rlock) {
        return ESP_ERR_NO_MEM;
    }
    s_creds_lost = nvs_was_erased;
    if (nvs_was_erased) {
        ESP_LOGE(TAG, "CREDENTIALS LOST: the NVS partition had to be erased at boot (new NVS version); "
                      "the password and all API tokens are gone and the device is back in first-time setup");
    }
    /* Seed the RNG first (before anything that could use the ADC), then prove the PBKDF2 backend. Either failing
     * disables all credential handling (fail closed): the state becomes AUTH_CORRUPT and the physical reset is refused. */
    s_crypto_ok = auth_crypto_init() == 0;
    if (!s_crypto_ok) {
        ESP_LOGE(TAG, "RNG seeding failed: authentication is disabled (all protected endpoints refuse)");
    } else if (auth_crypto_selftest() != AUTH_OK) {
        s_crypto_ok = false;
        ESP_LOGE(TAG, "PBKDF2 self-test FAILED: authentication is disabled (all protected endpoints refuse)");
    }
    auth_load_result_t r = s_crypto_ok ? auth_store_load_b(&s_auth, &s_nvs) : AUTH_LOAD_CORRUPT;
    if (!s_crypto_ok) {
        auth_init(&s_auth);
        s_auth.kind = AUTH_CORRUPT;
    } else if (r == AUTH_LOAD_CORRUPT) {
        ESP_LOGE(TAG, "credential record is corrupt: all protected endpoints are refused until the physical reset");
    } else {
        auth_setup_code_ensure(&s_auth);   /* only generates while no password is set */
        if (ops_open_read()) {
            if (s_auth.kind == AUTH_SET) {
                s_auth.ops_open = true;
                ESP_LOGW(TAG, "the state / button press API needs no login (setting)");
            } else {
                ops_open_write(false);     /* left over from a password that is gone */
            }
        }
        ESP_LOGI(TAG, "%s", s_auth.kind == AUTH_SET ? "password is set" : "no password set: setup page is shown");
    }
    auth_reset_init(&s_reset, now_ms());
    const esp_timer_create_args_t args = { .callback = timer_cb, .name = "auth_reset" };
    esp_err_t err = esp_timer_create(&args, &s_timer);
    if (err == ESP_OK) {
        err = esp_timer_start_periodic(s_timer, 200 * 1000);
    }
    return err;
}

auth_kind_t auth_service_kind(void)
{
    lock();
    auth_kind_t k = s_auth.kind;
    unlock();
    return k;
}

auth_decision_t auth_service_decide(auth_policy_t policy, bool mutating, const char *cookie_hdr, const char *authz_hdr,
                                    bool csrf_ok, auth_who_t *who)
{
    lock();
    auth_decision_t d = auth_decide(&s_auth, policy, mutating, cookie_hdr, authz_hdr, csrf_ok, now_ms(), auth_service_wallclock(), who);
    unlock();
    return d;
}

/* Hash `pw` into a fresh record, then (lock) install it into a copy of the live state, save, commit. */
static auth_err_t install_password(const char *pw, size_t len, char *sid_out, bool require_unset)
{
    if (!s_crypto_ok) {
        return AUTH_E_CRYPTO;
    }
    auth_err_t e = auth_password_check(pw, len);
    if (e != AUTH_OK) {
        return e;
    }
    auth_t *neu = malloc(sizeof(*neu));
    if (!neu) {
        return AUTH_E_IO;
    }
    auth_init(neu);
    e = auth_set_password(neu, pw, len, AUTH_PBKDF2_ITERATIONS);   /* seconds of PBKDF2: no lock held */
    if (e != AUTH_OK) {
        free(neu);
        return e;
    }
    lock();
    if (s_auth.kind == AUTH_CORRUPT || (require_unset && s_auth.kind != AUTH_UNSET)) {
        unlock();
        free(neu);
        return AUTH_E_STATE;
    }
    memcpy(neu->tokens, s_auth.tokens, sizeof(neu->tokens));   /* tokens survive a password change */
    neu->next_token_id = s_auth.next_token_id;
    memcpy(neu->bo_ip, s_auth.bo_ip, sizeof(neu->bo_ip));
    neu->bo_global = s_auth.bo_global;
    memcpy(neu->trusted_ip, s_auth.trusted_ip, sizeof(neu->trusted_ip));
    neu->trusted_next = s_auth.trusted_next;
    neu->ops_open = s_auth.ops_open;
    if (require_unset) {    /* first password: an "open" that a reset could not erase must not come back at the next boot */
        neu->ops_open = false;
        if (!ops_open_write(false)) {
            unlock();
            auth_wipe(neu, sizeof(*neu));
            free(neu);
            return AUTH_E_IO;
        }
    }
    e = commit_locked(neu);            /* sessions are not copied: every session is dropped */
    if (e == AUTH_OK) {
        s_creds_lost = false;
    }
    if (e == AUTH_OK && sid_out) {
        e = auth_session_create(&s_auth, now_ms(), sid_out);
    }
    unlock();
    auth_wipe(neu, sizeof(*neu));
    free(neu);
    return e;
}

auth_err_t auth_service_setup(const char *pw, size_t len, const char *code, size_t code_len, uint32_t ip,
                              char sid[AUTH_SESSION_ID_LEN + 1], uint32_t *wait_ms)
{
    lock();
    if (s_auth.kind != AUTH_UNSET) {
        unlock();
        return AUTH_E_STATE;
    }
    if (auth_setup_is_locked(&s_auth)) {   /* too many wrong codes since boot: only the physical button reopens setup */
        unlock();
        return AUTH_E_LOCKED;
    }
    uint32_t w = auth_login_wait_ms(&s_auth, ip, now_ms());
    if (w) {
        unlock();
        *wait_ms = w;
        return AUTH_E_WAIT;
    }
    bool rotated = false;
    if (!auth_setup_code_check(&s_auth, code, code_len, &rotated)) {   /* a wrong code counts toward the backoff, too */
        *wait_ms = auth_login_failed(&s_auth, ip, now_ms());
        bool locked = auth_setup_is_locked(&s_auth);
        unlock();
        if (rotated) {
            notify_ui();   /* the screen shows the new code, or SETUP LOCKED */
        }
        if (locked) {
            ESP_LOGW(TAG, "setup closed after %d wrong codes: press the round button on the device to reopen it", AUTH_SETUP_CODE_MAX_FAILS);
        }
        return locked ? AUTH_E_LOCKED : AUTH_E_BADCODE;
    }
    unlock();
    auth_err_t e = install_password(pw, len, sid, true);   /* bad password: the code stays valid */
    if (e == AUTH_OK) {
        lock();
        auth_login_ok(&s_auth, ip);
        unlock();
        notify_ui();   /* the code disappears from the screen */
    }
    return e;
}

/* Backoff check + PBKDF2 outside the lock + bookkeeping. */
static auth_err_t verify_with_backoff(const char *pw, size_t len, uint32_t ip, uint32_t *wait_ms)
{
    auth_t *v = malloc(sizeof(*v));
    if (!v) {
        return AUTH_E_IO;
    }
    auth_init(v);
    lock();
    if (s_auth.kind != AUTH_SET) {
        unlock();
        free(v);
        return AUTH_E_STATE;
    }
    uint32_t w = auth_login_wait_ms(&s_auth, ip, now_ms());
    if (w) {
        unlock();
        free(v);
        *wait_ms = w;
        return AUTH_E_WAIT;
    }
    v->kind = AUTH_SET;
    v->pw = s_auth.pw;
    unlock();
    bool ok = auth_verify_password(v, pw, len);
    bool rehash = ok && auth_needs_rehash(v);
    auth_wipe(v, sizeof(*v));
    free(v);
    lock();
    auth_err_t r = AUTH_OK;
    if (ok) {
        auth_login_ok(&s_auth, ip);
    } else {
        *wait_ms = auth_login_failed(&s_auth, ip, now_ms());
        r = AUTH_E_BADPW;
    }
    unlock();
    if (rehash) {   /* records made with an older (lower) iteration count are upgraded on a good login */
        install_password(pw, len, NULL, false);
    }
    return r;
}

auth_err_t auth_service_login(const char *pw, size_t len, uint32_t ip, char sid[AUTH_SESSION_ID_LEN + 1], uint32_t *wait_ms)
{
    auth_err_t r = verify_with_backoff(pw, len, ip, wait_ms);
    if (r != AUTH_OK) {
        return r;
    }
    lock();
    r = auth_session_create(&s_auth, now_ms(), sid);
    unlock();
    return r;
}

auth_err_t auth_service_change_password(const char *cur, size_t cur_len, const char *neu, size_t new_len, uint32_t ip, uint32_t *wait_ms)
{
    auth_err_t e = auth_password_check(neu, new_len);   /* cheap checks first */
    if (e != AUTH_OK) {
        return e;
    }
    e = verify_with_backoff(cur, cur_len, ip, wait_ms);
    if (e != AUTH_OK) {
        return e;
    }
    return install_password(neu, new_len, NULL, false);
}

void auth_service_logout(const char *sid, size_t len)
{
    lock();
    auth_session_destroy(&s_auth, sid, len);
    unlock();
}

int auth_service_token_list(auth_token_info_t *out, int max)
{
    int n = 0;
    lock();
    for (int i = 0; i < AUTH_MAX_TOKENS && n < max; i++) {
        if (s_auth.tokens[i].used) {
            out[n].id = s_auth.tokens[i].id;
            out[n].created = s_auth.tokens[i].created;
            out[n].last_used = s_auth.tokens[i].last_used;
            memcpy(out[n].name, s_auth.tokens[i].name, sizeof(out[n].name));
            n++;
        }
    }
    unlock();
    return n;
}

auth_err_t auth_service_token_create(const char *name, size_t len, char token[AUTH_TOKEN_STR_LEN + 1], uint32_t *id)
{
    auth_t *cand = malloc(sizeof(*cand));
    if (!cand) {
        return AUTH_E_IO;
    }
    lock();
    memcpy(cand, &s_auth, sizeof(*cand));
    auth_err_t e = auth_token_create(cand, name, len, auth_service_wallclock(), token, id);
    if (e == AUTH_OK) {
        e = commit_locked(cand);
        if (e != AUTH_OK) {
            auth_wipe(token, AUTH_TOKEN_STR_LEN + 1);   /* never hand out a token that was not saved */
        }
    }
    unlock();
    free(cand);
    return e;
}

auth_err_t auth_service_token_revoke(uint32_t id)
{
    auth_t *cand = malloc(sizeof(*cand));
    if (!cand) {
        return AUTH_E_IO;
    }
    lock();
    memcpy(cand, &s_auth, sizeof(*cand));
    auth_err_t e = auth_token_revoke(cand, id);
    if (e == AUTH_OK) {
        e = commit_locked(cand);
    }
    unlock();
    free(cand);
    return e;
}

/* ---- API without credentials (REQ-0034) ---- */

bool auth_service_ops_open(void)
{
    lock();
    bool open = s_auth.ops_open && s_auth.kind == AUTH_SET;
    unlock();
    return open;
}

bool auth_service_ops_unsaved(void)
{
    lock();
    const bool unsaved = s_ops_unsaved && s_auth.kind == AUTH_SET;
    unlock();
    return unsaved;
}

auth_err_t auth_service_set_ops_open(bool open)
{
    lock();
    auth_err_t e = AUTH_OK;
    if (s_auth.kind != AUTH_SET) {
        e = AUTH_E_STATE;
    } else if (!open || !s_auth.ops_open) {     /* closing again retries a failed save; NVS writes nothing if there is nothing to erase */
        if (!open) {
            s_auth.ops_open = false;    /* takes effect even if it cannot be saved */
        }
        if (!ops_open_write(open)) {
            e = open || s_ops_unsaved ? AUTH_E_IO : AUTH_OK;    /* closed in NVS already: nothing had to be saved */
        } else {
            s_auth.ops_open = open;
        }
    }
    unlock();
    if (e == AUTH_OK) {
        ESP_LOGW(TAG, "the state / button press API %s", open ? "needs no login" : "needs a login or token");
    }
    return e;
}

/* ---- physical reset ---- */

bool auth_service_button(uint8_t id, bool pressed)
{
    if (pressed && id == AUTH_RESET_BUTTON_ID) {
        /* Setup locked after too many wrong codes: this physical press (never reachable from the network) reopens it
         * with a fresh code and a cleared counter. It does not also start a password reset. */
        lock();
        bool unlocked = auth_setup_is_locked(&s_auth) && auth_setup_unlock(&s_auth) == AUTH_OK;
        unlock();
        if (unlocked) {
            ESP_LOGW(TAG, "setup reopened by the physical button (new code)");
            notify_ui();
            return true;
        }
    }
    xSemaphoreTake(s_rlock, portMAX_DELAY);
    uint64_t t = now_ms();
    bool claim = auth_reset_claims(&s_reset, id, t);
    auth_rst_state_t before = s_reset.state;
    auth_rst_state_t st = auth_reset_button(&s_reset, id, pressed, t);
    bool done = st == AUTH_RST_DONE;
    if (done) {
        auth_reset_ack(&s_reset);
    }
    xSemaphoreGive(s_rlock);
    if (done) {
        const bool ok = do_reset();
        xSemaphoreTake(s_rlock, portMAX_DELAY);     /* shown only now: until here it is not known what to show */
        s_done_ms = t;
        s_reset_ok = ok;
        xSemaphoreGive(s_rlock);
    }
    if (done || st != before) {
        notify_ui();
    }
    return claim;
}

void auth_service_ld_connected(bool connected)
{
    xSemaphoreTake(s_rlock, portMAX_DELAY);
    if (connected) {
        auth_reset_connected(&s_reset, now_ms());
    } else {
        auth_reset_disconnected(&s_reset);
    }
    xSemaphoreGive(s_rlock);
}

void auth_service_reset_view(auth_reset_view_t *v)
{
    xSemaphoreTake(s_rlock, portMAX_DELAY);
    uint64_t t = now_ms();
    v->state = s_reset.state;
    v->held_ms = auth_reset_held_ms(&s_reset, t);
    v->confirm_left_ms = auth_reset_confirm_left_ms(&s_reset, t);
    v->done_recent = s_done_ms != 0 && t - s_done_ms < DONE_SHOW_MS;
    v->reset_failed = v->done_recent && !s_reset_ok;
    xSemaphoreGive(s_rlock);
    lock();
    v->setup_locked = auth_setup_is_locked(&s_auth);
    v->creds_lost = s_creds_lost;
    v->setup_active = s_auth.kind == AUTH_UNSET && s_auth.setup_code_valid;
    memcpy(v->setup_code, s_auth.setup_code, sizeof(v->setup_code));
    unlock();
}

void auth_service_set_ui_notify(void (*fn)(void))
{
    s_notify = fn;
}
