/* Host tests for components/services/svc_img.c: what becomes of the pictures over time, after a restart and when the link changes
 * (REQ-0059). The platform is a stand-in (stubs_img/img_env.h); every start of the device is a process of its own. */
#include "../svc_img.c"
#include <fcntl.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_checks, g_fail;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- the platform ---- */
#define DAY_S 86400LL
#define T0 1798700000LL   /* a day in 2026 */
struct env_task { pthread_t th; void (*fn)(void *); void *arg; bool notified, sleeping; int64_t until; };
static struct env_task g_task[4];
static int g_tasks;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static __thread struct env_task *g_self;
static int64_t g_us, g_boot;   /* g_us: since the start; g_boot: when that was (unix time) */
static bool g_hold, g_held;    /* the server does not answer; a task waits for it */
static int g_fetches, g_redraws;
static bool g_forget_at_random;

SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *b)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(b, &a);
    return b;
}
void xSemaphoreTake(SemaphoreHandle_t m, TickType_t wait)
{
    (void)wait;
    if (pthread_mutex_lock(m)) {
        abort();   /* taken twice by the same task */
    }
}
void xSemaphoreGive(SemaphoreHandle_t m)
{
    if (pthread_mutex_unlock(m)) {
        abort();
    }
}
static void *task_main(void *arg)
{
    g_self = arg;
    g_self->fn(g_self->arg);
    return NULL;
}
int xTaskCreate(void (*fn)(void *), const char *name, int stack, void *arg, int prio, TaskHandle_t *out)
{
    (void)name; (void)stack; (void)prio;
    pthread_mutex_lock(&g_mx);
    struct env_task *t = &g_task[g_tasks++];
    pthread_mutex_unlock(&g_mx);
    *t = (struct env_task){ .fn = fn, .arg = arg };
    *out = t;
    return pthread_create(&t->th, NULL, task_main, t) ? 0 : pdPASS;
}
uint32_t ulTaskNotifyTake(int clear, TickType_t wait)
{
    (void)clear;
    pthread_mutex_lock(&g_mx);
    struct env_task *t = g_self;
    t->until = wait == portMAX_DELAY ? INT64_MAX : g_us + wait * 1000LL;
    while (!t->notified && g_us < t->until) {
        t->sleeping = true;
        pthread_cond_broadcast(&g_cv);
        pthread_cond_wait(&g_cv, &g_mx);
    }
    t->sleeping = false;
    const bool n = t->notified;
    t->notified = false;
    pthread_mutex_unlock(&g_mx);
    return n;
}
void xTaskNotifyGive(TaskHandle_t t)
{
    pthread_mutex_lock(&g_mx);
    t->notified = true;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mx);
}
int64_t esp_timer_get_time(void)
{
    pthread_mutex_lock(&g_mx);
    const int64_t t = g_us;
    pthread_mutex_unlock(&g_mx);
    return t;
}
time_t env_time(time_t *t)
{
    (void)t;
    pthread_mutex_lock(&g_mx);
    const int64_t now = g_boot + g_us / 1000000;
    pthread_mutex_unlock(&g_mx);
    return (time_t)now;
}
/* Until every task sleeps with nothing to do (or waits for the server, when that is held). */
static void settle(void)
{
    pthread_mutex_lock(&g_mx);
    for (;;) {
        int busy = 0;
        for (int i = 0; i < g_tasks; i++) {
            busy += !g_task[i].sleeping || g_task[i].notified || g_us >= g_task[i].until;
        }
        if (busy <= g_held) {
            break;
        }
        pthread_cond_wait(&g_cv, &g_mx);
    }
    pthread_mutex_unlock(&g_mx);
}
static void pass_us(int64_t us)
{
    pthread_mutex_lock(&g_mx);
    g_us += us;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mx);
    settle();
}
static void pass(int64_t seconds, int step)
{
    for (int64_t s = 0; s < seconds; s += step) {
        pass_us(step * 1000000LL);
    }
}

/* the flash is a file, so that it outlives the start */
#define NVS_FILE "nvs.bin"
esp_err_t nvs_open(const char *ns, int mode, nvs_handle_t *h)
{
    (void)ns;
    *h = 1;
    return mode == NVS_READWRITE || access(NVS_FILE, F_OK) == 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *n)
{
    (void)h; (void)key;
    FILE *f = fopen(NVS_FILE, "rb");
    if (!f) {
        return ESP_ERR_NOT_FOUND;
    }
    *n = fread(out, 1, *n, f);
    fclose(f);
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *in, size_t n)
{
    (void)h; (void)key;
    FILE *f = fopen(NVS_FILE, "wb");
    const bool ok = f && fwrite(in, 1, n, f) == n;
    return f && fclose(f) == 0 && ok ? ESP_OK : ESP_FAIL;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    (void)h; (void)key;
    return unlink(NVS_FILE) == 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* a picture is one colour: the last character of its address */
esp_err_t esp_jpeg_get_image_info(esp_jpeg_image_cfg_t *cfg, esp_jpeg_image_output_t *out)
{
    (void)cfg;
    *out = (esp_jpeg_image_output_t){ SVC_FACE_W, SVC_FACE_H, SVC_FACE_PIXELS * 2 };
    return ESP_OK;
}
esp_err_t esp_jpeg_decode(esp_jpeg_image_cfg_t *cfg, esp_jpeg_image_output_t *out)
{
    memset(cfg->outbuf, cfg->indata[0], cfg->outbuf_size);
    return esp_jpeg_get_image_info(cfg, out);
}
bool services_network_ready(void) { return true; }
void svc_resp_free(svc_resp_t *r) { free(r->body); }
esp_err_t svc_http_get_limited(const char *url, size_t max_bytes, int64_t deadline_us, svc_resp_t *r)
{
    (void)max_bytes; (void)deadline_us;
    pthread_mutex_lock(&g_mx);
    g_fetches++;
    while (g_hold) {
        g_held = true;
        pthread_cond_broadcast(&g_cv);
        pthread_cond_wait(&g_cv, &g_mx);
    }
    g_held = false;
    pthread_mutex_unlock(&g_mx);
    *r = (svc_resp_t){ .status = 200, .body = strdup(url + strlen(url) - 1), .len = 1 };
    return ESP_OK;
}
esp_err_t config_request_redraw(void)
{
    pthread_mutex_lock(&g_mx);
    g_redraws++;
    pthread_mutex_unlock(&g_mx);
    return ESP_OK;
}

static pthread_mutex_t g_card_mx = PTHREAD_MUTEX_INITIALIZER;
void storage_lock(void) { pthread_mutex_lock(&g_card_mx); }
void storage_unlock(void) { pthread_mutex_unlock(&g_card_mx); }
uint64_t storage_free_bytes(void) { return 1ULL << 30; }

/* the cipher: only that an altered picture is noticed */
static void tag_of(const uint8_t *iv, size_t ivn, const uint8_t *aad, size_t aadn, const uint8_t *in, size_t n, uint8_t tag[16])
{
    uint32_t h = 2166136261u;
    const struct { const uint8_t *p; size_t n; } part[] = { { iv, ivn }, { aad, aadn }, { in, n } };
    for (int k = 0; k < 3; k++) {
        for (size_t i = 0; i < part[k].n; i++) {
            h = (h ^ part[k].p[i]) * 16777619u;
        }
    }
    for (int i = 0; i < 16; i++) {
        tag[i] = (uint8_t)(h >> (i % 4 * 8));
    }
}
psa_status_t psa_aead_encrypt(psa_key_id_t id, psa_algorithm_t alg, const uint8_t *iv, size_t ivn, const uint8_t *aad, size_t aadn,
                              const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *len)
{
    (void)id; (void)alg; (void)cap;
    memcpy(out, in, n);
    tag_of(iv, ivn, aad, aadn, out, n, out + n);
    *len = n + 16;
    return PSA_SUCCESS;
}
psa_status_t psa_aead_decrypt(psa_key_id_t id, psa_algorithm_t alg, const uint8_t *iv, size_t ivn, const uint8_t *aad, size_t aadn,
                              const uint8_t *in, size_t n, uint8_t *out, size_t cap, size_t *len)
{
    (void)id; (void)alg; (void)cap;
    uint8_t tag[16];
    tag_of(iv, ivn, aad, aadn, in, n - 16, tag);
    if (memcmp(tag, in + n - 16, 16)) {
        return 1;
    }
    memcpy(out, in, n - 16);
    *len = n - 16;
    return PSA_SUCCESS;
}
psa_status_t psa_generate_random(uint8_t *out, size_t n)
{
    static uint8_t next = 1;
    for (size_t i = 0; i < n; i++) {
        out[i] = next++;
    }
    if (g_forget_at_random) {
        g_forget_at_random = false;
        svc_image_forget(false);
    }
    return PSA_SUCCESS;
}

/* ---- the tests ---- */
#define URL_A "https://i.scdn.co/image/a"
#define URL_B "https://i.scdn.co/image/b"
static uint16_t g_out[SVC_FACE_PIXELS];

static void boot(int64_t at)
{
    g_boot = at;
    svc_img_init();
    svc_img_start();
    settle();
}
static bool got(const char *url)   /* the right picture, at once */
{
    memset(g_out, 0, sizeof(g_out));
    const uint8_t c = (uint8_t)url[strlen(url) - 1];
    return svc_image_get(url, g_out) && g_out[0] == c * 257 && g_out[SVC_FACE_PIXELS - 1] == c * 257;
}
static int on_card(void)   /* how many pictures somebody who has the device could still open */
{
    static svc_card_slot_t t[SVC_CARD_SLOTS];
    svc_card_secret_t k;
    int n = 0;
    if (!secret_load(&k) || svc_card_scan(CARD_PATH, &k, t) != SVC_CARD_OK) {
        return 0;
    }
    for (int i = 0; i < SVC_CARD_SLOTS; i++) {
        n += t[i].key != 0;
    }
    return n;
}
static void set_clock(int64_t at)
{
    pthread_mutex_lock(&g_mx);
    g_boot = at - g_us / 1000000;
    pthread_mutex_unlock(&g_mx);
}
static void let_go(void)   /* the server answers again */
{
    pthread_mutex_lock(&g_mx);
    g_hold = g_held = false;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mx);
    settle();
}
#define MANY 12
static void ask_many(int from)
{
    char url[40];
    for (int i = 0; i < MANY; i++) {
        snprintf(url, sizeof(url), "https://i.scdn.co/image/%04d", from + i);
        svc_image_get(url, g_out);
    }
}
static bool nothing_left(void)
{
    return access(CARD_PATH, F_OK) != 0 && access(NVS_FILE, F_OK) != 0;
}

static void first_start(void)
{
    boot(T0);
    CHECK(g_tasks == 0, "nothing on the card and nobody asked: no tasks");
    CHECK(!svc_image_get(URL_A, g_out), "never blocks");
    settle();
    CHECK(g_fetches == 1 && g_redraws == 1 && got(URL_A) && on_card() == 1, "fetched once (%d), shown (%d), kept (%d)", g_fetches, g_redraws, on_card());
}
static void next_day(void)
{
    boot(T0 + DAY_S);
    CHECK(!svc_image_get(URL_A, g_out), "not in the memory yet");
    settle();
    CHECK(g_fetches == 0 && got(URL_A), "from the card, without the network (%d)", g_fetches);
    pass(30 * DAY_S, 600);
    CHECK(!svc_image_cached(URL_A) && on_card() == 0, "30 days old while the device runs: gone everywhere (%d)", on_card());
    svc_image_get(URL_A, g_out);
    settle();
    CHECK(g_fetches == 1 && got(URL_A) && on_card() == 1, "asked for again: fetched anew (%d)", g_fetches);
}
static void unused_for_long(void)
{
    boot(0);   /* no time yet */
    pass(90, 30);
    CHECK(on_card() == MANY, "nothing is too old before the clock is set (%d)", on_card());
    set_clock(T0 + 100 * DAY_S);
    pass(60, 30);
    CHECK(g_fetches == 0 && on_card() == 0, "too old, and nobody asks for a picture: deleted all the same (%d)", on_card());
}
/* the hour of the sweep, and somebody waits for pictures */
static void sweep_gives_way(void)
{
    boot(0);
    g_hold = true;
    ask_many(MANY);
    settle();
    set_clock(T0 + 100 * DAY_S);
    pass(60, 30);
    CHECK(on_card() == MANY, "not while a picture is fetched (%d)", on_card());
    let_go();
    CHECK(g_fetches == MANY && on_card() == MANY, "%d fetched; the old ones are gone, the new ones are kept (%d)", g_fetches, on_card());
    pass(2 * 3600, 600);
    CHECK(on_card() == MANY, "nothing else is deleted (%d)", on_card());
    /* 40 days later, the sweep is due while a knob rests on a picture that is not there: no matter how many are old, it does not wait */
    set_clock(T0 + 140 * DAY_S);
    pass_us(g_task[0].until - g_us - 100 * 1000);   /* the network worker was made first, and sleeps until its sweep */
    svc_image_get_choosing(URL_A, g_out, 1);
    settle();
    pass_us(120 * 1000);
    svc_image_get_choosing(URL_B, g_out, 2);        /* wakes it */
    settle();
    CHECK(on_card() == MANY && !svc_image_cached(URL_A), "first the pictures that are waited for (%d)", on_card());
    pass_us(160 * 1000);
    CHECK(got(URL_A) && got(URL_B) && on_card() == 2, "fetched, and then the old ones went (%d)", on_card());
}
static void keep_many(void)
{
    boot(T0);
    ask_many(0);
    settle();
    CHECK(on_card() == MANY, "%d kept", on_card());
}
static void unlink_while_fetching(void)
{
    boot(T0);
    g_hold = true;
    svc_image_get(URL_A, g_out);
    settle();
    CHECK(g_fetches == 1, "on its way");
    svc_image_forget(false);
    let_go();
    CHECK(!svc_image_cached(URL_A) && nothing_left(), "the picture of the account that is gone is not kept");
    svc_image_get(URL_A, g_out);
    settle();
    CHECK(g_fetches == 1 && nothing_left(), "a redraw does not fetch it again (%d)", g_fetches);
    svc_image_forget(true);
    svc_image_get(URL_B, g_out);
    settle();
    CHECK(g_fetches == 2 && got(URL_B) && on_card() == 1, "linked again: pictures again (%d)", g_fetches);
    svc_image_forget(false);
    CHECK(!svc_image_cached(URL_B) && nothing_left(), "unlinked: everything is gone");
}
static void unlink_while_creating(void)
{
    boot(T0);
    g_forget_at_random = true;   /* the file is there, its secret is being made */
    svc_image_get(URL_A, g_out);
    settle();
    CHECK(!g_forget_at_random && !svc_image_cached(URL_A) && nothing_left(), "neither the file nor its secret stays");
}

int main(void)
{
    void (*const starts[])(void) = { first_start, next_day, unlink_while_fetching, unlink_while_creating, keep_many, unused_for_long,
                                        keep_many, sweep_gives_way };
    unlink(NVS_FILE);
    unlink(CARD_PATH);
    mkdir(STORAGE_DATA_DIR, 0755);
    int bad = 0;
    for (size_t i = 0; i < sizeof(starts) / sizeof(starts[0]); i++) {
        if (i == 2 || i == 4 || i == 6) {   /* begins with an empty card */
            unlink(NVS_FILE);
            unlink(CARD_PATH);
        }
        fflush(stdout);
        const pid_t p = fork();
        if (p == 0) {
            alarm(60);
            starts[i]();
            printf("svc_img start %d: %d checks, %d failed\n", (int)i, g_checks, g_fail);
            fflush(stdout);
            exit(g_fail || !g_checks);   /* not _exit(): the coverage is written */
        }
        int st = 1;
        waitpid(p, &st, 0);
        bad += !WIFEXITED(st) || WEXITSTATUS(st);
    }
    return bad != 0;
}
