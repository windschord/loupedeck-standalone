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

static const char *TAG = "auth";

#define CLOCK_VALID_MIN 1704067200u   /* 2024-01-01 */
#define CLOCK_VALID_MAX 4102444800u   /* 2100-01-01 */
#define DONE_SHOW_MS 6000u

static auth_t s_auth;
static SemaphoreHandle_t s_lock;     /* s_auth */
static SemaphoreHandle_t s_rlock;    /* s_reset and the view bookkeeping */
static auth_reset_t s_reset;
static uint64_t s_done_ms;
static void (*s_notify)(void);
static esp_timer_handle_t s_timer;
static uint32_t s_last_view_key;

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
    if (auth_store_save(cand, AUTH_FILE_PATH) != AUTH_OK) {
        ESP_LOGE(TAG, "could not save the credential file");
        return AUTH_E_IO;
    }
    memcpy(&s_auth, cand, sizeof(s_auth));
    return AUTH_OK;
}

static void do_reset(void)
{
    auth_t *cand = malloc(sizeof(*cand));
    if (!cand) {
        ESP_LOGE(TAG, "reset: out of memory");
        return;
    }
    lock();
    memcpy(cand, &s_auth, sizeof(*cand));
    auth_reset_password(cand);
    if (auth_store_save(cand, AUTH_FILE_PATH) != AUTH_OK) {
        ESP_LOGE(TAG, "reset: could not save; the password is cleared in RAM only");
    }
    memcpy(&s_auth, cand, sizeof(s_auth));   /* cleared in RAM regardless: the owner is physically present */
    unlock();
    free(cand);
    ESP_LOGW(TAG, "password reset by the physical button (API tokens kept)");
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

esp_err_t auth_service_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_rlock = xSemaphoreCreateMutex();
    if (!s_lock || !s_rlock) {
        return ESP_ERR_NO_MEM;
    }
    auth_load_result_t r = auth_store_load(&s_auth, AUTH_FILE_PATH);
    if (r == AUTH_LOAD_CORRUPT) {
        ESP_LOGE(TAG, "credential file is corrupt: all protected endpoints are refused until the physical reset");
    } else {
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
    e = commit_locked(neu);            /* sessions are not copied: every session is dropped */
    if (e == AUTH_OK && sid_out) {
        e = auth_session_create(&s_auth, now_ms(), sid_out);
    }
    unlock();
    auth_wipe(neu, sizeof(*neu));
    free(neu);
    return e;
}

auth_err_t auth_service_setup(const char *pw, size_t len, char sid[AUTH_SESSION_ID_LEN + 1])
{
    return install_password(pw, len, sid, true);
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

void auth_service_persist(void)
{
    lock();
    if (s_auth.kind != AUTH_CORRUPT && auth_store_save(&s_auth, AUTH_FILE_PATH) != AUTH_OK) {
        ESP_LOGE(TAG, "could not re-save the credential file");
    }
    unlock();
}

/* ---- physical reset ---- */

bool auth_service_button(uint8_t id, bool pressed)
{
    xSemaphoreTake(s_rlock, portMAX_DELAY);
    uint64_t t = now_ms();
    bool claim = auth_reset_claims(&s_reset, id, t);
    auth_rst_state_t before = s_reset.state;
    auth_rst_state_t st = auth_reset_button(&s_reset, id, pressed, t);
    bool done = st == AUTH_RST_DONE;
    if (done) {
        auth_reset_ack(&s_reset);
        s_done_ms = t;
    }
    xSemaphoreGive(s_rlock);
    if (done) {
        do_reset();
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
    xSemaphoreGive(s_rlock);
}

void auth_service_set_ui_notify(void (*fn)(void))
{
    s_notify = fn;
}
