/*
 * The latest values that arrived by MQTT for the side screens (REQ-0065). Pure logic: no ESP-IDF, no locks, no clock; the client is
 * in act_mqtt.c, the host test in components/actions/test.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

/** A longer message is not a value. Zigbee2MQTT sends the whole state of a device, some hundred bytes. */
#define MQTT_VALUE_MAX_LEN 4096

typedef struct {
    char topic[CONFIG_VALUE_TOPIC_LEN];
    char field[CONFIG_VALUE_FIELD_LEN];     /* "" = the message itself is the number */
    bool asked;                             /* the server was asked for it since the connection began */
    bool known;
    double value;
} mqtt_value_t;

typedef struct {
    mqtt_value_t *v;
    size_t n;
    /* a message that arrives in pieces */
    char *part;
    size_t part_len, part_total;
    char part_topic[CONFIG_VALUE_TOPIC_LEN];
} mqtt_values_t;

typedef enum { MQTT_VALUE_NUMBER, MQTT_VALUE_NONE, MQTT_VALUE_ABSENT } mqtt_value_kind_t;

/** NUMBER: *out is set. ABSENT: a JSON object without `field`, it says nothing about the value. NONE: anything else. */
mqtt_value_kind_t mqtt_value_parse(const char *data, size_t len, const char *field, double *out);

/** Add a (topic, field) once. The caller provides room in t->v. */
void mqtt_values_add(mqtt_values_t *t, const char *topic, const char *field);
/** Take over what `from` knows about the same (topic, field), and the message it was putting together. */
void mqtt_values_keep(mqtt_values_t *t, mqtt_values_t *from);
bool mqtt_values_has_topic(const mqtt_values_t *t, const char *topic);
/** The next topic to subscribe to, marked as asked for; false = none left. The table may be replaced between two calls. A new field of
 *  a topic asks again: the server then repeats the retained message. */
bool mqtt_values_ask_next(mqtt_values_t *t, char topic[CONFIG_VALUE_TOPIC_LEN]);
/** A new connection, where nothing was asked for yet. */
void mqtt_values_ask_all(mqtt_values_t *t);
/** One MQTT_EVENT_DATA; the topic comes with the first piece only. Returns true when a value changed, came or went. */
bool mqtt_values_feed(mqtt_values_t *t, const char *topic, size_t topic_len, const char *data, size_t len, size_t offset, size_t total);
/** The server cannot be reached any more: nothing is known. Returns true when something was. */
bool mqtt_values_forget(mqtt_values_t *t);
bool mqtt_values_get(const mqtt_values_t *t, const char *topic, const char *field, double *out);
/** Free v and part. */
void mqtt_values_free(mqtt_values_t *t);

#ifdef __cplusplus
}
#endif
