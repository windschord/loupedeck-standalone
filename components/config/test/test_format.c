/* Host tests for config_format.c: the format number of config.json and the conversion of older files (REQ-0038, REQ-0052) */
#include <stdio.h>
#include <string.h>
#include "config_format.h"

static int g_fail, g_checks;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static bool add_a(cJSON *r) { return cJSON_AddNumberToObject(r, "a", 1) != NULL; }
static bool a_to_b(cJSON *r)        /* works only on what the step before it made */
{
    return cJSON_GetObjectItem(r, "a") && (cJSON_DeleteItemFromObject(r, "a"), cJSON_AddNumberToObject(r, "b", 2) != NULL);
}
static bool fails(cJSON *r) { (void)r; return false; }

/* 1 -> 2 adds a, 2 -> 3 only a number, 3 -> 4 turns a into b */
static const config_step_t steps[] = { NULL, add_a, NULL, a_to_b };
static const config_step_t bad_steps[] = { NULL, fails };

static char g_err[128];
static void convert(const char *in, int current, const config_step_t *st, esp_err_t want, int want_from, const char *want_text)
{
    char *const err = g_err;
    err[0] = 0;
    int from = -1;
    cJSON *j = cJSON_Parse(in);
    CHECK(j != NULL);
    CHECK(config_convert(j, current, st, &from, err, sizeof(g_err)) == want);
    CHECK(from == want_from);
    CHECK((want == ESP_OK) == (err[0] == 0));
    char *t = cJSON_PrintUnformatted(j);
    if (!t || strcmp(t, want_text) != 0) {
        printf("%s -> %s, want %s\n", in, t ? t : "(null)", want_text);
        CHECK(!"text");
    }
    cJSON_free(t);
    cJSON_Delete(j);
}

int main(void)
{
    /* no number = 1, the files of every firmware before there were numbers */
    convert("{\"x\":0}", 1, steps, ESP_OK, 1, "{\"x\":0,\"format\":1}");
    convert("{\"format\":1,\"x\":0}", 1, steps, ESP_OK, 1, "{\"x\":0,\"format\":1}");
    /* all steps in between, in order */
    convert("{}", 4, steps, ESP_OK, 1, "{\"b\":2,\"format\":4}");
    convert("{\"format\":2,\"a\":7}", 3, steps, ESP_OK, 2, "{\"a\":7,\"format\":3}");
    convert("{\"format\":3,\"a\":7}", 4, steps, ESP_OK, 3, "{\"b\":2,\"format\":4}");
    convert("{\"format\":3}", 4, steps, ESP_FAIL, 3, "{\"format\":3}");
    convert("{}", 2, bad_steps, ESP_FAIL, 1, "{}");
    /* newer: unchanged */
    convert("{\"format\":5,\"x\":0}", 4, steps, ESP_ERR_NOT_SUPPORTED, 5, "{\"format\":5,\"x\":0}");
    CHECK(strcmp(g_err, "format 5 is newer than this firmware (up to 4): update the firmware, then load it again") == 0);
    /* not a number of a format */
    static const char *const bad[] = { "{\"format\":0}", "{\"format\":-1}", "{\"format\":1.5}", "{\"format\":\"1\"}", "{\"format\":null}",
                                       "{\"format\":10000000}" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        convert(bad[i], 4, steps, ESP_ERR_INVALID_ARG, 0, bad[i]);
    }
    convert("[]", 4, steps, ESP_ERR_INVALID_ARG, 1, "[]");
    /* twice, and in another case (cJSON finds both): one is left */
    convert("{\"format\":1,\"Format\":9}", 1, steps, ESP_OK, 1, "{\"format\":1}");
    printf("test_format: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
