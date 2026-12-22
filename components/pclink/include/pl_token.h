/*
 * Pairing record (the per-device token and what the protocol needs to use it) and its on-disk format.
 *
 * What is stored (docs/PC_AGENT_PROTOCOL.md §2: the pair response carries token, agent_id, name; §3: our own dev id):
 *   dev_id      the `dev` we identify with (chosen by us at pairing time, 1..64 chars)
 *   agent_id    the agent's id (mDNS TXT `id`), used to find it again after an IP change
 *   agent_name  display name; also what a `pc` action's "target" is matched against
 *   host, port  last known address hint (only used when mDNS does not find the agent)
 *   token       the 32-byte shared secret
 * The record lives in ONE dedicated file on the SD card, loupedeck/pclink.tok (never inside config.json, so it is not part of
 * the exported / PUT config) and is written with storage_write_file(). The token is never logged and never returned by any API.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_TOKFILE_SIZE 256

typedef struct {
    char dev_id[65];
    char agent_id[33];
    char agent_name[33];
    char host[64];
    uint16_t port;
    uint8_t token[32];
} pl_pairing_t;

/** Fixed-size encoding (PL_TOKFILE_SIZE bytes, CRC-32 protected). false if a field is invalid. */
bool pl_tokrec_encode(const pl_pairing_t *p, uint8_t out[PL_TOKFILE_SIZE]);
/** Strict decoder: magic, version, size, CRC, NUL-terminated zero-padded strings with the allowed character sets. */
bool pl_tokrec_decode(const uint8_t *buf, size_t n, pl_pairing_t *out);
/** Field-level validation shared by encode/decode and the pairing code. */
bool pl_pairing_valid(const pl_pairing_t *p);
/** Copy `in` to out, cut at a UTF-8 character boundary to <= 32 bytes. false (out = "") if the result is not a valid label
 *  (control characters, bad UTF-8) or `in` is NULL. */
bool pl_name_fit(const char *in, char out[33]);
/** pl_name_fit() with "pc" as the fallback for an invalid or empty name: always a name pl_pairing_valid() accepts. */
void pl_agent_name_sanitize(const char *in, char out[33]);
bool pl_agent_id_valid(const char *s);     /* [A-Za-z0-9_-]{1,32} */
bool pl_host_valid(const char *s);         /* "" or a hostname / IPv4 literal: [A-Za-z0-9.-]{1,63} */

/** Save with storage_write_file(). 0 on success, -1 on error (the previous file is normally kept, see there). */
int pl_tokfile_save(const char *path, const pl_pairing_t *p);
/** 0 = loaded, 1 = no file, -1 = unreadable / corrupt (out untouched). */
int pl_tokfile_load(const char *path, pl_pairing_t *out);
/** Remove the file and any leftover tmp. 0 on success or when absent. */
int pl_tokfile_delete(const char *path);

#ifdef __cplusplus
}
#endif
