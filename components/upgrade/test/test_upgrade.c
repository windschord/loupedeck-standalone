/* REQ-0051: an older release is refused, everything else runs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvs.h"
#include "upgrade.h"

static int g_checks, g_fail;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static char g_kept[80];             /* "": none */
static int g_writes;
static esp_err_t g_read_err, g_open_err, g_write_err;

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    CHECK(strcmp(ns, "upgrade") == 0);
    *h = 1;
    /* like the real one: reading a namespace that does not exist */
    return mode == NVS_READONLY && !g_kept[0] ? ESP_ERR_NVS_NOT_FOUND : mode == NVS_READONLY ? ESP_OK : g_open_err;
}
void nvs_close(nvs_handle_t h) { CHECK(h == 1); }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len)
{
    CHECK(h == 1 && strcmp(key, "newest") == 0);
    if (g_read_err != ESP_OK) {
        return g_read_err;
    }
    if (strlen(g_kept) + 1 > *len) {
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    strcpy(out, g_kept);
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *v)
{
    CHECK(h == 1 && strcmp(key, "newest") == 0);
    if (g_write_err != ESP_OK) {
        return g_write_err;
    }
    g_writes++;
    snprintf(g_kept, sizeof(g_kept), "%s", v);
    return ESP_OK;
}

static char g_newest[32];
static bool refused(const char *version)
{
    strcpy(g_newest, "-");
    return upgrade_is_downgrade(version, g_newest, sizeof(g_newest));
}
static bool kept(const char *v, int writes)
{
    const bool ok = strcmp(g_kept, v) == 0 && g_writes == writes;
    if (!ok) {
        printf("kept: '%s', %d writes\n", g_kept, g_writes);
    }
    return ok;
}

static void test_parse(void)
{
    static const char *const order[] = { "v0.1.0-rc.1", "0.1.0-rc.2", "v0.1.0-rc.10", "v0.1.0", "v0.1.1-rc.1", "v0.1.1", "v0.2.0", "v0.10.0",
                                         "v1.0.0-rc.1", "v1.0.0", "v999999.0.0" };
    const int n = sizeof(order) / sizeof(order[0]);
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n; j++) {
            upgrade_release_t a, b;
            CHECK(upgrade_parse(order[i], &a) && upgrade_parse(order[j], &b));
            const int c = upgrade_compare(&a, &b);
            CHECK((c > 0) - (c < 0) == (i > j) - (i < j));
        }
    }
    /* builds while developing, and what is no number at all */
    static const char *const none[] = { "", "v", "1", "1.2", "v1.2.", "v1.2.3-", "v1.2.3-rc", "v1.2.3-rc.", "v1.2.3-rc.1-dirty", "v1.2.3-dirty",
                                        "v0.1.0-rc.1-5-g1a2b3c4", "v0.1.0-5-g1a2b3c4", "1a2b3c4", "1a2b3c4-dirty", "v1.2.3 ", " v1.2.3",
                                        "vv1.2.3", "v1.2.3.4", "v-1.2.3", "v1.2.3-beta.1", "v1234567.0.0", "v1..3" };
    for (size_t i = 0; i < sizeof(none) / sizeof(none[0]); i++) {
        upgrade_release_t a;
        CHECK(!upgrade_parse(none[i], &a));
    }
}

static void test_only_up(void)
{
    g_kept[0] = 0;
    g_writes = 0;
    CHECK(!refused("v0.1.0-rc.1") && kept("v0.1.0-rc.1", 1));
    CHECK(!refused("v0.1.0-rc.1") && kept("v0.1.0-rc.1", 1));       /* written again: no wear */
    CHECK(!refused("v0.1.0-rc.2") && kept("v0.1.0-rc.2", 2));
    CHECK(refused("v0.1.0-rc.1") && strcmp(g_newest, "v0.1.0-rc.2") == 0 && kept("v0.1.0-rc.2", 2));
    CHECK(refused("v0.1.0-rc.1"));                                  /* still, after a restart */
    CHECK(!refused("v0.1.0") && kept("v0.1.0", 3) && refused("v0.1.0-rc.2") && refused("v0.0.9"));
}

/* Branches can be tried in any order, and do not decide which releases run later */
static void test_development(void)
{
    static const char *const dev[] = { "v0.0.1-3-g1a2b3c4", "v9.0.0-1-g1a2b3c4", "1a2b3c4", "v0.1.0-dirty" };
    strcpy(g_kept, "v0.1.0");
    g_writes = 0;
    for (int i = 0; i < 4; i++) {
        CHECK(!refused(dev[i]) && kept("v0.1.0", 0));
    }
    g_kept[0] = 0;
    CHECK(!refused("1a2b3c4") && kept("", 0));
}

static void test_errors(void)
{
    g_writes = 0;
    static const char *const unknown[] = { "v1.0.0-beta.1", "2030.1", "a-number-that-is-longer-than-the-longest-one-of-this-firmware" };
    for (int i = 0; i < 3; i++) {       /* from a firmware that numbers its releases differently */
        strcpy(g_kept, unknown[i]);
        CHECK(refused("v0.1.0") && kept(unknown[i], 0) && g_newest[0] != '-');
    }
    strcpy(g_kept, "v0.2.0");
    g_read_err = ESP_FAIL;              /* cannot be read: runs, and the newer release is not forgotten */
    CHECK(!refused("v0.1.0") && kept("v0.2.0", 0));
    g_read_err = ESP_OK;
    CHECK(refused("v0.1.0"));
    for (int i = 0; i < 2; i++) {       /* cannot be written: runs, and tries again */
        g_kept[0] = 0;
        *(i ? &g_open_err : &g_write_err) = ESP_FAIL;
        CHECK(!refused("v0.1.0") && kept("", i));
        g_open_err = g_write_err = ESP_OK;
        CHECK(!refused("v0.1.0") && kept("v0.1.0", i + 1));
    }
}

int main(void)
{
    test_parse();
    test_only_up();
    test_development();
    test_errors();
    printf("test_upgrade: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
