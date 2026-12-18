#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include "pl_crypto.h"
#include "pl_proto.h"
#include "pl_token.h"

/* layout: magic[4] ver[1] rsv[3] dev[65] agent_id[33] name[33] host[64] port[2 LE] token[32] pad.. crc32[4 LE] */
#define OFF_VER   4
#define OFF_DEV   8
#define OFF_AID   (OFF_DEV + 65)
#define OFF_NAME  (OFF_AID + 33)
#define OFF_HOST  (OFF_NAME + 33)
#define OFF_PORT  (OFF_HOST + 64)
#define OFF_TOKEN (OFF_PORT + 2)
#define OFF_CRC   (PL_TOKFILE_SIZE - 4)
_Static_assert(OFF_TOKEN + 32 <= OFF_CRC, "token record layout");

static const char MAGIC[4] = { 'L', 'D', 'P', 'K' };

bool pl_agent_id_valid(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n < 1 || n > 32) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool pl_host_valid(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n > 63) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool name_valid(const char *s)
{
    size_t n = strlen(s);
    return n <= 32 && pl_label_valid(s, n);
}

bool pl_name_fit(const char *in, char out[33])
{
    out[0] = 0;
    if (!in) {
        return false;
    }
    size_t n = pl_utf8_trunc_len(in, 32);     /* never in the middle of a multi-byte character */
    if (!pl_label_valid(in, n)) {
        return false;
    }
    memcpy(out, in, n);
    out[n] = 0;
    return true;
}

void pl_agent_name_sanitize(const char *in, char out[33])
{
    if (!pl_name_fit(in, out) || !out[0]) {
        strcpy(out, "pc");
    }
}

bool pl_pairing_valid(const pl_pairing_t *p)
{
    return pl_valid_dev_id(p->dev_id) && pl_agent_id_valid(p->agent_id) && name_valid(p->agent_name) && pl_host_valid(p->host);
}

static void put_str(uint8_t *out, size_t off, const char *s, size_t field)
{
    memset(out + off, 0, field);
    memcpy(out + off, s, strlen(s));
}

bool pl_tokrec_encode(const pl_pairing_t *p, uint8_t out[PL_TOKFILE_SIZE])
{
    if (!pl_pairing_valid(p)) {
        return false;
    }
    memset(out, 0, PL_TOKFILE_SIZE);
    memcpy(out, MAGIC, 4);
    out[OFF_VER] = 1;
    put_str(out, OFF_DEV, p->dev_id, 65);
    put_str(out, OFF_AID, p->agent_id, 33);
    put_str(out, OFF_NAME, p->agent_name, 33);
    put_str(out, OFF_HOST, p->host, 64);
    out[OFF_PORT] = (uint8_t)p->port;
    out[OFF_PORT + 1] = (uint8_t)(p->port >> 8);
    memcpy(out + OFF_TOKEN, p->token, 32);
    uint32_t crc = pl_crc32(out, OFF_CRC);
    for (int i = 0; i < 4; i++) {
        out[OFF_CRC + i] = (uint8_t)(crc >> (8 * i));
    }
    return true;
}

/* NUL-terminated within the field and zero after the terminator (no hidden bytes) */
static bool get_str(const uint8_t *b, size_t off, size_t field, char *dst)
{
    size_t n = strnlen((const char *)b + off, field);
    if (n == field) {
        return false;
    }
    for (size_t i = n; i < field; i++) {
        if (b[off + i]) {
            return false;
        }
    }
    memcpy(dst, b + off, n + 1);
    return true;
}

bool pl_tokrec_decode(const uint8_t *b, size_t n, pl_pairing_t *out)
{
    if (n != PL_TOKFILE_SIZE || memcmp(b, MAGIC, 4) != 0 || b[OFF_VER] != 1 || b[5] || b[6] || b[7]) {
        return false;
    }
    uint32_t crc = 0;
    for (int i = 0; i < 4; i++) {
        crc |= (uint32_t)b[OFF_CRC + i] << (8 * i);
    }
    if (crc != pl_crc32(b, OFF_CRC)) {
        return false;
    }
    for (size_t i = OFF_TOKEN + 32; i < OFF_CRC; i++) {
        if (b[i]) {
            return false;
        }
    }
    pl_pairing_t t;
    memset(&t, 0, sizeof(t));
    bool ok = get_str(b, OFF_DEV, 65, t.dev_id) && get_str(b, OFF_AID, 33, t.agent_id) &&
              get_str(b, OFF_NAME, 33, t.agent_name) && get_str(b, OFF_HOST, 64, t.host);
    t.port = (uint16_t)(b[OFF_PORT] | b[OFF_PORT + 1] << 8);
    memcpy(t.token, b + OFF_TOKEN, 32);
    if (!ok || !pl_pairing_valid(&t)) {
        pl_wipe(&t, sizeof(t));
        return false;
    }
    *out = t;
    pl_wipe(&t, sizeof(t));
    return true;
}

static void tmp_path(const char *path, char *out, size_t cap)
{
    snprintf(out, cap, "%s.tmp", path);
}

int pl_tokfile_save(const char *path, const pl_pairing_t *p)
{
    uint8_t rec[PL_TOKFILE_SIZE];
    char tmp[128];
    if (strlen(path) + 5 > sizeof(tmp) || !pl_tokrec_encode(p, rec)) {
        return -1;
    }
    tmp_path(path, tmp, sizeof(tmp));
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        pl_wipe(rec, sizeof(rec));
        return -1;
    }
    bool ok = fwrite(rec, 1, sizeof(rec), f) == sizeof(rec);
    ok = (fflush(f) == 0) && ok;
    ok = (fsync(fileno(f)) == 0) && ok;
    ok = (fclose(f) == 0) && ok;
    pl_wipe(rec, sizeof(rec));
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

int pl_tokfile_load(const char *path, pl_pairing_t *out)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return errno == ENOENT ? 1 : -1;
    }
    uint8_t rec[PL_TOKFILE_SIZE + 1];
    size_t n = fread(rec, 1, sizeof(rec), f);   /* one byte more than the record: a longer file is corrupt */
    bool rerr = ferror(f) != 0;                 /* EIO after a full record still returns n == PL_TOKFILE_SIZE */
    fclose(f);
    if (rerr) {
        pl_wipe(rec, sizeof(rec));
        return -1;                              /* out untouched, nothing decoded */
    }
    bool ok = pl_tokrec_decode(rec, n, out);
    pl_wipe(rec, sizeof(rec));
    return ok ? 0 : -1;
}

int pl_tokfile_delete(const char *path)
{
    char tmp[128];
    int r = 0;
    if (strlen(path) + 5 > sizeof(tmp)) {
        return -1;
    }
    tmp_path(path, tmp, sizeof(tmp));
    if (unlink(path) != 0 && errno != ENOENT) {
        r = -1;
    }
    if (unlink(tmp) != 0 && errno != ENOENT) {
        r = -1;
    }
    return r;
}
