/* REQ-0065: values that arrive by MQTT for the side screens (components/actions/mqtt_value.c) */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "mqtt_value.h"

static int s_checks, s_failed;
#define CHECK(c) do { s_checks++; if (!(c)) { s_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void test_parse(void)
{
    static const struct { const char *data, *field; mqtt_value_kind_t kind; double value; } T[] = {
        { "42", "", MQTT_VALUE_NUMBER, 42 },
        { "0", "", MQTT_VALUE_NUMBER, 0 },
        { "-3.5", "", MQTT_VALUE_NUMBER, -3.5 },
        { " 21.40\r\n", "", MQTT_VALUE_NUMBER, 21.4 },
        { "1e2", "", MQTT_VALUE_NUMBER, 100 },
        /* what a device or Home Assistant sends when there is no number */
        { "", "", MQTT_VALUE_NONE, 0 },
        { " ", "", MQTT_VALUE_NONE, 0 },
        { "unavailable", "", MQTT_VALUE_NONE, 0 },
        { "ON", "", MQTT_VALUE_NONE, 0 },
        { "nan", "", MQTT_VALUE_NONE, 0 },
        { "inf", "", MQTT_VALUE_NONE, 0 },
        { "1e999", "", MQTT_VALUE_NONE, 0 },
        { "0x10", "", MQTT_VALUE_NONE, 0 },
        { "21 \xc2\xb0" "C", "", MQTT_VALUE_NONE, 0 },
        { "1 2", "", MQTT_VALUE_NONE, 0 },
        { "1,5", "", MQTT_VALUE_NONE, 0 },
        { "-", "", MQTT_VALUE_NONE, 0 },
        { "e", "", MQTT_VALUE_NONE, 0 },
        { "000000000000000000000000000000001", "", MQTT_VALUE_NONE, 0 },
        { "{\"brightness\":3}", "", MQTT_VALUE_NONE, 0 },
        /* JSON */
        { "{\"state\":\"ON\",\"brightness\":127}", "brightness", MQTT_VALUE_NUMBER, 127 },
        { "{\"temperature\":\"21.5\"}", "temperature", MQTT_VALUE_NUMBER, 21.5 },
        { "{\"brightness\":null}", "brightness", MQTT_VALUE_NONE, 0 },
        { "{\"brightness\":true}", "brightness", MQTT_VALUE_NONE, 0 },
        { "{\"brightness\":{\"a\":1}}", "brightness", MQTT_VALUE_NONE, 0 },
        { "{\"brightness\":1e999}", "brightness", MQTT_VALUE_NONE, 0 },
        { "{\"state\":\"ON\"}", "brightness", MQTT_VALUE_ABSENT, 0 },
        { "{\"Brightness\":1}", "brightness", MQTT_VALUE_ABSENT, 0 },
        { "{\"brightness\":1", "brightness", MQTT_VALUE_NONE, 0 },
        { "42", "brightness", MQTT_VALUE_NONE, 0 },
        { "[1]", "brightness", MQTT_VALUE_NONE, 0 },
        { "{\"brightness\":5}x", "brightness", MQTT_VALUE_NONE, 0 },
        { " {\"brightness\":5}\r\n", "brightness", MQTT_VALUE_NUMBER, 5 },
        { "", "brightness", MQTT_VALUE_NONE, 0 },
        { "{\"a\":[[[[[[[[[[[1]]]]]]]]]]],\"brightness\":1}", "brightness", MQTT_VALUE_NONE, 0 },
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        /* a copy of the exact size: the sanitizer sees a read behind the message, which has no NUL */
        const size_t len = strlen(T[i].data);
        char *m = malloc(len + !len);
        memcpy(m, T[i].data, len);
        double v = 0;
        const mqtt_value_kind_t k = mqtt_value_parse(m, len, T[i].field, &v);
        if (k != T[i].kind || v != T[i].value) {
            printf("case %zu: %s\n", i, T[i].data);
        }
        CHECK(k == T[i].kind && v == T[i].value);
        free(m);
    }
    double v = 7;
    CHECK(mqtt_value_parse("4\0" "2", 3, "", &v) == MQTT_VALUE_NONE && v == 7);
}

static bool feed(mqtt_values_t *t, const char *topic, const char *m)
{
    return mqtt_values_feed(t, topic, strlen(topic), m, strlen(m), 0, strlen(m));
}

static double get(const mqtt_values_t *t, const char *topic, const char *field)
{
    double v = -999;
    return mqtt_values_get(t, topic, field, &v) ? v : -1;
}

static void test_values(void)
{
    mqtt_values_t t = { .v = calloc(8, sizeof(mqtt_value_t)) };
    mqtt_values_add(&t, "z2m/lamp", "brightness");
    mqtt_values_add(&t, "z2m/lamp", "color_temp");
    mqtt_values_add(&t, "z2m/lamp", "brightness");      /* two knobs, on two pages */
    mqtt_values_add(&t, "room/temp", "");
    CHECK(t.n == 3);
    CHECK(get(&t, "room/temp", "") == -1);              /* nothing arrived: no number */

    CHECK(feed(&t, "room/temp", "21.5") && get(&t, "room/temp", "") == 21.5);
    CHECK(!feed(&t, "room/temp", "21.5"));              /* the same: nothing to draw */
    CHECK(!feed(&t, "room/tem", "1") && !feed(&t, "room/temp2", "1") && get(&t, "room/temp", "") == 21.5);
    CHECK(feed(&t, "z2m/lamp", "{\"brightness\":100,\"color_temp\":300}"));
    CHECK(get(&t, "z2m/lamp", "brightness") == 100 && get(&t, "z2m/lamp", "color_temp") == 300 && get(&t, "z2m/lamp", "") == -1);
    CHECK(feed(&t, "z2m/lamp", "{\"brightness\":50}") && get(&t, "z2m/lamp", "brightness") == 50 && get(&t, "z2m/lamp", "color_temp") == 300);
    CHECK(!feed(&t, "z2m/lamp", "{\"state\":\"ON\"}") && get(&t, "z2m/lamp", "brightness") == 50);

    /* no number any more: the old one goes */
    CHECK(feed(&t, "room/temp", "unavailable") && get(&t, "room/temp", "") == -1 && !feed(&t, "room/temp", "unknown"));
    CHECK(feed(&t, "room/temp", "0") && get(&t, "room/temp", "") == 0);
    CHECK(mqtt_values_feed(&t, "room/temp", 9, NULL, 0, 0, 0) && get(&t, "room/temp", "") == -1);     /* retained message deleted */

    /* the connection is lost */
    CHECK(mqtt_values_forget(&t) && get(&t, "z2m/lamp", "brightness") == -1 && get(&t, "z2m/lamp", "color_temp") == -1 && !mqtt_values_forget(&t));

    /* new settings: what is still shown stays, the rest goes */
    CHECK(feed(&t, "z2m/lamp", "{\"brightness\":70,\"color_temp\":200}"));
    mqtt_values_t n = { .v = calloc(2, sizeof(mqtt_value_t)) };
    mqtt_values_add(&n, "other", "");
    mqtt_values_add(&n, "z2m/lamp", "brightness");
    mqtt_values_keep(&n, &t);
    CHECK(get(&n, "z2m/lamp", "brightness") == 70 && get(&n, "other", "") == -1);
    CHECK(mqtt_values_has_topic(&n, "other") && !mqtt_values_has_topic(&n, "room/temp") && !feed(&n, "room/temp", "3"));
    mqtt_values_free(&t);
    mqtt_values_free(&n);
    CHECK(!n.v && !n.n && !feed(&n, "other", "1"));
}

/* "a b c" = what is asked for, in this order */
static bool asks(mqtt_values_t *t, const char *want)
{
    char topic[CONFIG_VALUE_TOPIC_LEN], all[64] = "";
    while (mqtt_values_ask_next(t, topic)) {
        snprintf(all + strlen(all), sizeof(all) - strlen(all), "%s%s", all[0] ? " " : "", topic);
    }
    return !strcmp(all, want);
}

static mqtt_values_t table(const char *names)      /* one letter = a topic, upper case = a second field of it */
{
    mqtt_values_t t = { .v = calloc(8, sizeof(mqtt_value_t)) };
    for (; *names; names++) {
        const char topic[2] = { (char)(*names | 0x20), 0 };
        mqtt_values_add(&t, topic, *names & 0x20 ? "" : "f");
    }
    return t;
}

static void replace(mqtt_values_t *t, const char *names)
{
    mqtt_values_t n = table(names);
    mqtt_values_keep(&n, t);
    mqtt_values_free(t);
    *t = n;
}

static void test_ask(void)
{
    char topic[CONFIG_VALUE_TOPIC_LEN];
    mqtt_values_t t = table("abAc");
    CHECK(asks(&t, "a b c") && asks(&t, ""));       /* once per topic */
    mqtt_values_ask_all(&t);
    CHECK(asks(&t, "a b c"));                       /* a new connection */
    replace(&t, "bc");
    CHECK(asks(&t, ""));                            /* still subscribed */
    replace(&t, "dcb");
    CHECK(asks(&t, "d"));
    replace(&t, "dcbB");
    CHECK(asks(&t, "b"));                           /* a new field needs the retained message again */
    /* the settings change while the topics of a new connection are asked for: every place, every topic that stays */
    static const char *const to[] = { "bc", "ac", "ab", "cba", "xabc", "axbc", "c", "" };
    for (size_t i = 0; i < sizeof(to) / sizeof(to[0]); i++) {
        for (int done = 0; done <= 3; done++) {
            replace(&t, "abc");
            mqtt_values_ask_all(&t);
            char asked[8] = "";
            for (int k = 0; k < done && mqtt_values_ask_next(&t, topic); k++) {
                strcat(asked, topic);
            }
            replace(&t, to[i]);
            while (mqtt_values_ask_next(&t, topic)) {
                CHECK(!strstr(asked, topic));
                strcat(asked, topic);
            }
            for (const char *p = to[i]; *p; p++) {
                CHECK(strchr(asked, *p));
            }
        }
    }
    mqtt_values_free(&t);
}

static void test_pieces(void)
{
    mqtt_values_t t = { .v = calloc(1, sizeof(mqtt_value_t)) };
    mqtt_values_add(&t, "a", "x");
    static const char m[] = "{\"pad\":\"0123456789\",\"x\":12}";
    const size_t n = strlen(m);
    for (size_t cut = 1; cut < n; cut++) {      /* only the first piece has the topic */
        mqtt_values_forget(&t);
        CHECK(!mqtt_values_feed(&t, "a", 1, m, cut, 0, n) && get(&t, "a", "x") == -1);
        CHECK(mqtt_values_feed(&t, NULL, 0, m + cut, n - cut, cut, n) && get(&t, "a", "x") == 12 && !t.part);
    }
    /* a lost piece, another length, more than announced, or a start of something else: the number is not touched */
    mqtt_values_feed(&t, "a", 1, m, 5, 0, n);
    CHECK(!mqtt_values_feed(&t, NULL, 0, m + 9, n - 9, 9, n) && !t.part && !mqtt_values_feed(&t, NULL, 0, m + 5, n - 5, 5, n));
    mqtt_values_feed(&t, "a", 1, m, 5, 0, n);
    CHECK(!mqtt_values_feed(&t, NULL, 0, m + 5, n - 5, 5, n + 1) && !t.part);
    mqtt_values_feed(&t, "a", 1, m, 5, 0, n);
    CHECK(!mqtt_values_feed(&t, NULL, 0, m, n, 5, n) && !t.part);
    mqtt_values_feed(&t, "a", 1, m, 5, 0, n);
    CHECK(!mqtt_values_feed(&t, "b", 1, "1", 1, 0, 1) && !t.part && get(&t, "a", "x") == 12);
    /* the pieces of a topic that is not shown are not collected */
    CHECK(!mqtt_values_feed(&t, "b", 1, m, 5, 0, n) && !t.part);
    /* new settings between two pieces */
    mqtt_values_forget(&t);
    mqtt_values_feed(&t, "a", 1, m, 5, 0, n);
    mqtt_values_t t2 = { .v = calloc(1, sizeof(mqtt_value_t)) };
    mqtt_values_add(&t2, "a", "x");
    mqtt_values_keep(&t2, &t);
    CHECK(!t.part && mqtt_values_feed(&t2, NULL, 0, m + 5, n - 5, 5, n) && get(&t2, "a", "x") == 12);
    mqtt_values_free(&t2);

    /* too long to be a value: not collected, and the old number does not stay */
    char *big = malloc(MQTT_VALUE_MAX_LEN + 1);
    memset(big, ' ', MQTT_VALUE_MAX_LEN + 1);
    memcpy(big, "{\"x\":5}", 7);
    CHECK(!mqtt_values_feed(&t, "a", 1, big, 100, 0, MQTT_VALUE_MAX_LEN));
    CHECK(mqtt_values_feed(&t, NULL, 0, big + 100, MQTT_VALUE_MAX_LEN - 100, 100, MQTT_VALUE_MAX_LEN) && get(&t, "a", "x") == 5);
    CHECK(mqtt_values_feed(&t, "a", 1, big, 100, 0, MQTT_VALUE_MAX_LEN + 1) && !t.part && get(&t, "a", "x") == -1);
    CHECK(!mqtt_values_feed(&t, NULL, 0, big + 100, 100, 100, MQTT_VALUE_MAX_LEN + 1));
    /* a topic longer than any setting can hold */
    memset(big, 'a', 300);
    CHECK(!mqtt_values_feed(&t, big, 300, "1", 1, 0, 1));
    free(big);
    mqtt_values_free(&t);
}

int main(void)
{
    test_parse();
    test_values();
    test_ask();
    test_pieces();
    printf("mqtt_value: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
