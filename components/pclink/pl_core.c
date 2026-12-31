#include <stdio.h>
#include <string.h>
#include "pl_core.h"
#include "pl_crypto.h"

pl_err_t pl_core_init(pl_core_t *c, const pl_core_cfg_t *cfg, const uint8_t token[PL_TOKEN_LEN], const char *dev)
{
    if (!pl_valid_dev_id(dev) || !cfg || !cfg->now_ms || !cfg->rand || !cfg->send) {
        return PL_E_BAD_REQUEST;
    }
    memset(c, 0, sizeof(*c));
    c->cfg = *cfg;
    memcpy(c->token, token, PL_TOKEN_LEN);
    strcpy(c->dev, dev);
    pl_reasm_init(&c->reasm);
    c->tx_milli = PL_TX_BURST * 1000u;
    return PL_OK;
}

void pl_core_deinit(pl_core_t *c)
{
    pl_reasm_reset(&c->reasm);
    pl_wipe(c, sizeof(*c));
}

void pl_core_reset(pl_core_t *c)
{
    pl_reasm_reset(&c->reasm);
    pl_wipe(c->cnonce, sizeof(c->cnonce));
    c->have_cnonce = false;
    c->last_n = 0;
    c->tx_at = 0;
    c->tx_milli = PL_TX_BURST * 1000u;
}

void pl_core_tick(pl_core_t *c)
{
    uint64_t now = c->cfg.now_ms(c->cfg.ctx);
    pl_reasm_expire(&c->reasm, now);
}

/* ------------------------------------------------------------------ sending */

static bool tx_take(pl_core_t *c, uint64_t now, uint32_t reserve)
{
    if (c->tx_at && now > c->tx_at) {
        uint64_t add = (now - c->tx_at) * PL_TX_PER_SEC;    /* milli-tokens: 1 token = 1000 ms * 1/s */
        uint64_t t = c->tx_milli + add;
        c->tx_milli = t > PL_TX_BURST * 1000u ? PL_TX_BURST * 1000u : (uint32_t)t;
    }
    c->tx_at = now;
    if (c->tx_milli < (1 + reserve) * 1000u) {
        return false;
    }
    c->tx_milli -= 1000u;
    return true;
}

static pl_err_t send_cmd(pl_core_t *c, const char *cmd, const pl_arg_t *args, size_t nargs, char id_out[24], uint32_t reserve)
{
    uint64_t now = c->cfg.now_ms(c->cfg.ctx);
    if (now == 0) {
        return PL_E_NO_CLOCK;
    }
    if (!tx_take(c, now, reserve)) {
        return PL_E_RATE_LIMITED;
    }
    uint8_t nonce[PL_NONCE_LEN];
    if (!c->cfg.rand(c->cfg.ctx, nonce, sizeof(nonce))) {
        return PL_E_INTERNAL;
    }
    char id[24];
    snprintf(id, sizeof(id), "c%lu", (unsigned long)++c->id_ctr);
    size_t n = 0;
    pl_err_t e = pl_build_request(c->tx, sizeof(c->tx), &n, c->canon, sizeof(c->canon), c->token, c->dev, id, now, nonce, cmd,
                                  args, nargs);
    if (e != PL_OK) {
        return e;
    }
    if (id_out) {
        strcpy(id_out, id);
    }
    if (!strcmp(cmd, "hello") || !strcmp(cmd, "pair_confirm")) {
        /* §2.3: this nonce is the connection's cnonce; the agent starts counting agent -> device messages afresh */
        memcpy(c->cnonce, nonce, PL_NONCE_LEN);
        c->have_cnonce = true;
        c->last_n = 0;
    }
    return c->cfg.send(c->cfg.ctx, c->tx, n) ? PL_OK : PL_E_INTERNAL;
}

pl_err_t pl_core_send_cmd(pl_core_t *c, const char *cmd, const pl_arg_t *args, size_t nargs, char id_out[24])
{
    return send_cmd(c, cmd, args, nargs, id_out, PL_TX_CMD_RESERVE);
}

static void send_ack(pl_core_t *c, uint32_t seq, pl_err_t err)
{
    char sb[16];
    snprintf(sb, sizeof(sb), "%lu", (unsigned long)seq);
    pl_arg_t a[3] = { { .key = "seq", .str = sb }, { .key = "ok", .str = err == PL_OK ? "1" : "0" }, { .key = "err", .str = pl_err_name(err) } };
    char id[24];
    if (send_cmd(c, "ui_ack", a, err == PL_OK ? 2 : 3, id, 0) == PL_OK) {
        c->n_acks++;
    }
}

pl_err_t pl_build_pair(char *out, size_t cap, size_t *outlen, uint8_t *scratch, size_t scratch_cap, const char *dev,
                       const char *id, uint64_t ts, const uint8_t nonce[PL_NONCE_LEN], const char *code, const char *name,
                       const uint8_t pk[32])
{
    if (!code || strlen(code) != 6) {
        return PL_E_BAD_REQUEST;
    }
    for (int i = 0; i < 6; i++) {
        if (code[i] < '0' || code[i] > '9') {
            return PL_E_BAD_REQUEST;
        }
    }
    char pkb[48];
    if (!pk || pl_b64_encode(pk, 32, pkb, sizeof(pkb)) == 0) {
        return PL_E_BAD_REQUEST;
    }
    pl_arg_t a[3] = { { .key = "code", .str = code }, { .key = "name", .str = name }, { .key = "pk", .str = pkb } };
    return pl_build_request(out, cap, outlen, scratch, scratch_cap, NULL, dev, id, ts, nonce, "pair", a, 3);
}

/* ------------------------------------------------------------------ keep-alive scheduling */

void pl_ka_init(pl_ka_t *k)
{
    memset(k, 0, sizeof(*k));
}

pl_ka_act_t pl_ka_poll(const pl_ka_t *k, uint32_t now, uint32_t every_ms, uint32_t timeout_ms)
{
    if (k->waiting) {
        return now - k->last_at > timeout_ms ? PL_KA_TIMEOUT : PL_KA_IDLE;
    }
    return (!k->sent_once || now - k->last_at >= every_ms) ? PL_KA_SEND : PL_KA_IDLE;
}

void pl_ka_sent(pl_ka_t *k, uint32_t now)
{
    k->sent_once = true;
    k->waiting = true;
    k->last_at = now;
}

void pl_ka_answered(pl_ka_t *k)
{
    k->waiting = false;
}

/* ------------------------------------------------------------------ receiving */

static void ack_untrusted(pl_core_t *c, uint32_t seq, uint64_t now, pl_err_t e)
{
    /* a forged message must not make us transmit at will: at most one error ack per second */
    if (now - c->last_unauth_ack_ms >= 1000 || c->last_unauth_ack_ms > now) {
        c->last_unauth_ack_ms = now;
        send_ack(c, seq, e);
    }
}

static pl_err_t apply_update(pl_core_t *c, pl_update_t *u)
{
    pl_err_t e = c->cfg.on_ui ? c->cfg.on_ui(c->cfg.ctx, u) : PL_E_INTERNAL;
    if (e != PL_OK) {
        pl_update_free(u);
    } else {
        c->n_applied++;
    }
    return e;
}

pl_err_t pl_core_rx(pl_core_t *c, const char *text, size_t len)
{
    pl_msg_t msg;
    pl_msg_t *m = &msg;
    uint64_t now = c->cfg.now_ms(c->cfg.ctx);
    pl_err_t e = pl_msg_parse(text, len, m, c->chunk, sizeof(c->chunk));
    if (e != PL_OK) {
        c->n_dropped++;
        return e;
    }
    if (m->kind == PL_MSG_RESPONSE) {
        if (c->cfg.on_response) {
            c->cfg.on_response(c->cfg.ctx, m);
        }
        pl_wipe(&msg, sizeof(msg));
        return PL_OK;
    }
    if (m->kind == PL_MSG_UNKNOWN_EVENT) {
        return PL_OK;                       /* §11: ignore unknown events */
    }
    uint32_t seq = m->kind == PL_MSG_UI ? m->u.ui.seq : m->kind == PL_MSG_UI_CHUNK ? m->u.chunk.seq : 0;
    bool has_seq = m->kind == PL_MSG_UI || m->kind == PL_MSG_UI_CHUNK;
    if (now == 0) {
        c->n_dropped++;
        return PL_E_NO_CLOCK;               /* cannot judge freshness: drop, do not apply */
    }
    /* order of the reference receiver: MAC first (so garbage cannot touch any state), then time, then replay */
    if (!c->have_cnonce) {
        c->n_dropped++;                     /* §2.3: nothing is expected before our hello went out */
        return PL_E_UNAUTH;
    }
    if (!pl_msg_verify(m, c->token, c->cnonce, c->chunk, c->canon, sizeof(c->canon))) {
        c->n_dropped++;
        if (has_seq) {
            ack_untrusted(c, seq, now, PL_E_UNAUTH);
        }
        return PL_E_UNAUTH;
    }
    if (!pl_ts_ok(m->ts, now)) {
        c->n_dropped++;
        if (has_seq) {
            send_ack(c, seq, PL_E_STALE);
        }
        if (m->kind == PL_MSG_STATE && m->n > c->last_n && c->cfg.on_state_late) {
            c->cfg.on_state_late(c->cfg.ctx, m->u.state.key);
        }
        return PL_E_STALE;
    }
    if (m->n <= c->last_n) {
        c->n_dropped++;
        if (has_seq) {
            send_ack(c, seq, PL_E_REPLAY);
        }
        return PL_E_REPLAY;
    }
    c->last_n = m->n;                       /* §8.1: only a verified, fresh message moves the counter */
    pl_update_t u;
    bool done = false;
    switch (m->kind) {
    case PL_MSG_STATE:
        if (c->cfg.on_state) {
            c->cfg.on_state(c->cfg.ctx, m->u.state.key, m->u.state.value);
        }
        return PL_OK;
    case PL_MSG_UI_CLEAR:
        if (!pl_target_valid(&m->u.clear.target)) {
            c->n_dropped++;
            return PL_E_UI_BAD_TARGET;      /* no seq, hence no ack */
        }
        if (c->cfg.on_ui_clear) {
            c->cfg.on_ui_clear(c->cfg.ctx, &m->u.clear.target);
        }
        return PL_OK;
    case PL_MSG_UI:
        e = pl_reasm_ui(&c->reasm, m, now, &u, &done);
        break;
    case PL_MSG_UI_CHUNK:
        e = pl_reasm_chunk(&c->reasm, m, c->chunk, now, &u, &done);
        break;
    default:
        return PL_E_BAD_REQUEST;
    }
    if (e == PL_OK && done) {
        e = apply_update(c, &u);            /* §10.5: ack only after the display was updated */
        if (e == PL_OK) {
            send_ack(c, seq, PL_OK);
            return PL_OK;
        }
    }
    if (e != PL_OK) {
        c->n_dropped++;
        send_ack(c, seq, e);
    }
    return e;
}
