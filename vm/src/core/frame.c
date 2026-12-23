/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The frames of a link between two nodes, written and read (kqvm/frame.h; Actor Mesh annex A.9).
 * Bytes only: nothing here touches a heap. A reader never trusts a length: each one is checked
 * against what is left before anything is read past it. */
#include "kqvm/frame.h"
#include "kqvm/names.h"

#include <stdlib.h>
#include <string.h>

/* ---- Writing ----------------------------------------------------------------------------- */

void kqvm_frame_buf_init(kqvm_frame_buf_t* b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    b->failed = 0;
}

void kqvm_frame_buf_free(kqvm_frame_buf_t* b) {
    free(b->data);
    kqvm_frame_buf_init(b);
}

static void put_bytes(kqvm_frame_buf_t* b, const void* p, size_t n) {
    if (b->failed || n == 0) {
        return;
    }
    if (b->len + n > b->cap) {
        size_t cap = b->cap == 0 ? 256 : b->cap;
        while (cap < b->len + n) {
            cap *= 2;
        }
        uint8_t* grown = (uint8_t*)realloc(b->data, cap);
        if (grown == NULL) {
            b->failed = 1;
            return;
        }
        b->data = grown;
        b->cap = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

static void put_u8(kqvm_frame_buf_t* b, uint8_t v) {
    put_bytes(b, &v, 1);
}

static void put_le(kqvm_frame_buf_t* b, uint64_t v, int n) {
    uint8_t tmp[8];
    for (int i = 0; i < n; i++) {
        tmp[i] = (uint8_t)(v >> (8 * i));
    }
    put_bytes(b, tmp, (size_t)n);
}

static void put_str(kqvm_frame_buf_t* b, const char* s, size_t len) {
    put_le(b, (uint32_t)len, 4);
    put_bytes(b, s, len);
}

static void put_fstr(kqvm_frame_buf_t* b, kqvm_frame_str_t s) {
    put_str(b, s.bytes, s.len);
}

/* A frame begun: its length left to fill (kqvm_frame_end), its kind written. */
static size_t frame_begin(kqvm_frame_buf_t* b, uint8_t kind) {
    size_t at = b->len;
    put_le(b, 0, 4);
    put_u8(b, kind);
    return at;
}

/* Its length: the kind and the content, the 4 bytes of the length not counted (A.9 r. 13). */
static void frame_end(kqvm_frame_buf_t* b, size_t at) {
    if (b->failed) {
        return;
    }
    uint32_t n = (uint32_t)(b->len - at - 4);
    for (int i = 0; i < 4; i++) {
        b->data[at + (size_t)i] = (uint8_t)(n >> (8 * i));
    }
}

/* ---- Reading ----------------------------------------------------------------------------- */

typedef struct {
    const uint8_t* p;
    size_t left;
    int bad;
} rd_t;

static uint64_t get_le(rd_t* r, int n) {
    if (r->bad || r->left < (size_t)n) {
        r->bad = 1;
        return 0;
    }
    uint64_t v = 0;
    for (int i = 0; i < n; i++) {
        v |= (uint64_t)r->p[i] << (8 * i);
    }
    r->p += n;
    r->left -= (size_t)n;
    return v;
}

static kqvm_frame_str_t get_str(rd_t* r) {
    kqvm_frame_str_t s = {"", 0};
    uint32_t n = (uint32_t)get_le(r, 4);
    if (r->bad || r->left < n) {
        r->bad = 1;
        return s;
    }
    s.bytes = (const char*)r->p;
    s.len = n;
    r->p += n;
    r->left -= n;
    return s;
}

static void get_bytes(rd_t* r, uint8_t* out, size_t n) {
    if (r->bad || r->left < n) {
        r->bad = 1;
        memset(out, 0, n);
        return;
    }
    memcpy(out, r->p, n);
    r->p += n;
    r->left -= n;
}

/* ---- The handshake ----------------------------------------------------------------------- */

void kqvm_link_hello_write(kqvm_frame_buf_t* b, const kqvm_link_hello_t* h) {
    put_bytes(b, kqvm_names_link_magic(), 4);
    put_le(b, h->major, 2);
    put_le(b, h->minor, 2);
    put_u8(b, h->lane);
    put_fstr(b, h->node);
    put_le(b, h->max_frame, 4);
    put_bytes(b, h->link, KQVM_LINK_ID_SIZE);
}

kqvm_frame_status_t kqvm_link_hello_read(const uint8_t* buf, size_t len, kqvm_link_hello_t* h, size_t* used) {
    if (len < 4) {
        return KQVM_FRAME_INCOMPLETE;
    }
    if (!kqvm_names_is_magic(buf, KQVM_NAMES_LINK_MAGIC, 4)) {
        return KQVM_FRAME_MALFORMED;
    }
    rd_t r = {buf + 4, len - 4, 0};
    h->major = (uint16_t)get_le(&r, 2);
    h->minor = (uint16_t)get_le(&r, 2);
    h->lane = (uint8_t)get_le(&r, 1);
    h->node = get_str(&r);
    h->max_frame = (uint32_t)get_le(&r, 4);
    get_bytes(&r, h->link, KQVM_LINK_ID_SIZE);
    if (r.bad) {
        return KQVM_FRAME_INCOMPLETE;
    }
    if (h->lane != KQVM_LANE_CONTROL && h->lane != KQVM_LANE_DATA) {
        return KQVM_FRAME_MALFORMED;
    }
    *used = len - r.left;
    return KQVM_FRAME_OK;
}

/* ---- A frame's head ---------------------------------------------------------------------- */

int kqvm_frame_lane(uint8_t kind) {
    switch (kind) {
    case KQVM_FRAME_MESSAGE:
    case KQVM_FRAME_REPLY:
    case KQVM_FRAME_CHUNK:
        return KQVM_LANE_DATA;
    case KQVM_FRAME_ACK:
    case KQVM_FRAME_NOT_HERE:
    case KQVM_FRAME_CANCEL:
    case KQVM_FRAME_REFUSAL:
    case KQVM_FRAME_CLOSE:
    case KQVM_FRAME_HEARTBEAT:
        return KQVM_LANE_CONTROL;
    default:
        return 0;
    }
}

kqvm_frame_status_t kqvm_frame_head(const uint8_t* buf, size_t len, uint32_t max_frame, uint8_t* kind,
                                  uint32_t* frame_len) {
    if (len < 4) {
        return KQVM_FRAME_INCOMPLETE;
    }
    uint32_t n = (uint32_t)buf[0] | (uint32_t)buf[1] << 8 | (uint32_t)buf[2] << 16 | (uint32_t)buf[3] << 24;
    if (n < 1) {
        return KQVM_FRAME_MALFORMED;      /* not even its kind */
    }
    if (n > max_frame) {
        return KQVM_FRAME_TOO_LONG;       /* before anything else is read (A.9 r. 14) */
    }
    if (len < 5) {
        return KQVM_FRAME_INCOMPLETE;
    }
    *kind = buf[4];
    *frame_len = n + 4;
    if (len < (size_t)n + 4) {
        return KQVM_FRAME_INCOMPLETE;
    }
    return kqvm_frame_lane(*kind) != 0 ? KQVM_FRAME_OK : KQVM_FRAME_UNKNOWN;
}

/* ---- MESSAGE ----------------------------------------------------------------------------- */

void kqvm_frame_write_message(kqvm_frame_buf_t* b, const kqvm_frame_message_t* m) {
    size_t at = frame_begin(b, KQVM_FRAME_MESSAGE);
    put_le(b, m->frame, 8);
    put_fstr(b, m->target);
    put_le(b, m->target_epoch, 8);
    put_fstr(b, m->sender);
    put_le(b, m->sender_epoch, 8);
    put_le(b, m->sequence, 8);
    put_fstr(b, m->type);
    put_fstr(b, m->method);
    put_bytes(b, m->signature, 16);
    put_u8(b, m->call_kind);
    put_le(b, m->correlation, 8);
    put_le(b, m->delay_ms, 8);
    put_le(b, m->chain_count, 2);
    for (uint16_t i = 0; i < m->chain_count && i < KQVM_FRAME_MAX_CHAIN; i++) {
        put_fstr(b, m->chain[i]);
    }
    const kqvm_frame_caller_t* c = &m->caller;
    put_u8(b, c->kind);
    put_fstr(b, c->package);
    put_fstr(b, c->application);
    put_fstr(b, c->signer);
    put_fstr(b, c->level);
    put_fstr(b, c->namespace_);
    put_fstr(b, c->node);
    put_fstr(b, c->actor);
    put_fstr(b, c->principal);
    put_fstr(b, c->user);
    put_fstr(b, c->user_namespace);
    put_fstr(b, m->call_id);
    put_u8(b, m->cancelled);
    put_u8(b, m->value_count);
    for (uint8_t i = 0; i < m->value_count && i < KQVM_FRAME_MAX_VALUES; i++) {
        put_fstr(b, m->keys[i]);
        put_fstr(b, m->values[i]);
    }
    put_fstr(b, m->traceparent);
    put_fstr(b, m->tracestate);
    put_le(b, m->age_ms, 8);
    put_le(b, m->arg_count, 4);
    put_le(b, (uint32_t)m->args_len, 4);     /* by its length: fields added after it are skipped */
    put_bytes(b, m->args, m->args_len);
    put_le(b, m->name_count, 2);
    for (uint16_t i = 0; i < m->name_count && i < KQVM_FRAME_MAX_CHAIN; i++) {
        put_fstr(b, m->names[i]);
    }
    put_fstr(b, m->origin);
    put_le(b, m->origin_ms, 8);
    frame_end(b, at);
}

kqvm_frame_status_t kqvm_frame_read_message(const uint8_t* body, size_t body_len, kqvm_frame_message_t* m) {
    rd_t r = {body, body_len, 0};
    memset(m, 0, sizeof *m);
    m->frame = get_le(&r, 8);
    m->target = get_str(&r);
    m->target_epoch = get_le(&r, 8);
    m->sender = get_str(&r);
    m->sender_epoch = get_le(&r, 8);
    m->sequence = get_le(&r, 8);
    m->type = get_str(&r);
    m->method = get_str(&r);
    get_bytes(&r, m->signature, 16);
    m->call_kind = (uint8_t)get_le(&r, 1);
    m->correlation = get_le(&r, 8);
    m->delay_ms = get_le(&r, 8);
    m->chain_count = (uint16_t)get_le(&r, 2);
    if (m->chain_count > KQVM_FRAME_MAX_CHAIN) {
        return KQVM_FRAME_MALFORMED;
    }
    for (uint16_t i = 0; i < m->chain_count; i++) {
        m->chain[i] = get_str(&r);
    }
    kqvm_frame_caller_t* c = &m->caller;
    c->kind = (uint8_t)get_le(&r, 1);
    c->package = get_str(&r);
    c->application = get_str(&r);
    c->signer = get_str(&r);
    c->level = get_str(&r);
    c->namespace_ = get_str(&r);
    c->node = get_str(&r);
    c->actor = get_str(&r);
    c->principal = get_str(&r);
    c->user = get_str(&r);
    c->user_namespace = get_str(&r);
    m->call_id = get_str(&r);
    m->cancelled = (uint8_t)get_le(&r, 1);
    m->value_count = (uint8_t)get_le(&r, 1);
    if (m->value_count > KQVM_FRAME_MAX_VALUES) {
        return KQVM_FRAME_MALFORMED;
    }
    for (uint8_t i = 0; i < m->value_count; i++) {
        m->keys[i] = get_str(&r);
        m->values[i] = get_str(&r);
        if (m->keys[i].len > KQVM_FRAME_MAX_VALUE || m->values[i].len > KQVM_FRAME_MAX_VALUE) {
            return KQVM_FRAME_MALFORMED;
        }
    }
    m->traceparent = get_str(&r);
    m->tracestate = get_str(&r);
    m->age_ms = get_le(&r, 8);
    m->arg_count = (uint32_t)get_le(&r, 4);
    uint32_t args_len = (uint32_t)get_le(&r, 4);
    if (!r.bad && r.left < args_len) {
        r.bad = 1;
    }
    if (r.bad) {
        return KQVM_FRAME_MALFORMED;
    }
    if (m->call_kind < 1 || m->call_kind > 3 || c->kind < 1 || c->kind > 5 || m->cancelled > 1 || m->arg_count > 32 ||
        (m->call_kind == 1) != (m->correlation == 0)) {
        return KQVM_FRAME_MALFORMED;
    }
    m->args = r.p;
    m->args_len = args_len;
    r.p += args_len;
    r.left -= args_len;
    if (r.left > 0) {
        /* the chain's names and the deadline's origin; a writer without them ends here */
        m->name_count = (uint16_t)get_le(&r, 2);
        if (m->name_count > KQVM_FRAME_MAX_CHAIN) {
            return KQVM_FRAME_MALFORMED;
        }
        for (uint16_t i = 0; i < m->name_count; i++) {
            m->names[i] = get_str(&r);
        }
        m->origin = get_str(&r);
        m->origin_ms = get_le(&r, 8);
        if (r.bad) {
            return KQVM_FRAME_MALFORMED;   /* begun, cut short */
        }
    }
    return KQVM_FRAME_OK;   /* what follows: fields of a later minor version, skipped */
}

/* ---- REPLY ------------------------------------------------------------------------------- */

void kqvm_frame_write_reply(kqvm_frame_buf_t* b, const kqvm_frame_reply_t* rp) {
    size_t at = frame_begin(b, KQVM_FRAME_REPLY);
    put_le(b, rp->frame, 8);
    put_le(b, rp->correlation, 8);
    put_fstr(b, rp->call_id);
    put_u8(b, rp->outcome);
    if (rp->outcome == 1) {
        put_fstr(b, rp->class_name);
        put_fstr(b, rp->text);
    }
    put_le(b, (uint32_t)rp->value_len, 4);
    put_bytes(b, rp->value, rp->value_len);
    frame_end(b, at);
}

kqvm_frame_status_t kqvm_frame_read_reply(const uint8_t* body, size_t body_len, kqvm_frame_reply_t* rp) {
    rd_t r = {body, body_len, 0};
    memset(rp, 0, sizeof *rp);
    rp->frame = get_le(&r, 8);
    rp->correlation = get_le(&r, 8);
    rp->call_id = get_str(&r);
    rp->outcome = (uint8_t)get_le(&r, 1);
    if (rp->outcome == 1) {
        rp->class_name = get_str(&r);
        rp->text = get_str(&r);
    }
    uint32_t value_len = (uint32_t)get_le(&r, 4);
    if (!r.bad && r.left < value_len) {
        r.bad = 1;
    }
    if (r.bad || rp->outcome > 1 || rp->correlation == 0 || (rp->outcome == 1 && rp->class_name.len == 0)) {
        return KQVM_FRAME_MALFORMED;
    }
    rp->value = r.p;
    rp->value_len = value_len;
    return KQVM_FRAME_OK;
}

/* ---- CHUNK ------------------------------------------------------------------------------- */

void kqvm_frame_write_chunk(kqvm_frame_buf_t* b, uint64_t frame, uint32_t rank, int last, uint8_t kind,
                           const uint8_t* bytes, size_t len) {
    size_t at = frame_begin(b, KQVM_FRAME_CHUNK);
    put_le(b, frame, 8);
    put_le(b, rank, 4);
    put_u8(b, last ? 1 : 0);
    if (rank == 0) {
        put_u8(b, kind);
    }
    put_bytes(b, bytes, len);
    frame_end(b, at);
}

void kqvm_frame_write_chunks(kqvm_frame_buf_t* b, uint64_t frame, const uint8_t* whole, size_t whole_len) {
    uint8_t kind = whole_len > 4 ? whole[4] : 0;
    /* the whole frame's content goes in pieces: after its length and its kind */
    const uint8_t* content = whole_len > 5 ? whole + 5 : whole;
    size_t left = whole_len > 5 ? whole_len - 5 : 0;
    uint32_t rank = 0;
    do {
        size_t n = left < KQVM_FRAME_CHUNK_SIZE ? left : KQVM_FRAME_CHUNK_SIZE;
        kqvm_frame_write_chunk(b, frame, rank, n == left, kind, content, n);
        content += n;
        left -= n;
        rank++;
    } while (left > 0 && !b->failed);
}

kqvm_frame_status_t kqvm_frame_read_chunk(const uint8_t* body, size_t body_len, kqvm_frame_chunk_t* c) {
    rd_t r = {body, body_len, 0};
    memset(c, 0, sizeof *c);
    c->frame = get_le(&r, 8);
    c->rank = (uint32_t)get_le(&r, 4);
    c->last = (uint8_t)get_le(&r, 1);
    if (c->rank == 0) {
        c->kind = (uint8_t)get_le(&r, 1);
    }
    if (r.bad || c->last > 1 || (c->rank == 0 && c->kind != KQVM_FRAME_MESSAGE && c->kind != KQVM_FRAME_REPLY) ||
        r.left > KQVM_FRAME_CHUNK_SIZE) {
        return KQVM_FRAME_MALFORMED;
    }
    c->bytes = r.p;
    c->len = r.left;
    return KQVM_FRAME_OK;
}

/* ---- The control lane -------------------------------------------------------------------- */

void kqvm_frame_write_ack(kqvm_frame_buf_t* b, uint64_t frame) {
    size_t at = frame_begin(b, KQVM_FRAME_ACK);
    put_le(b, frame, 8);
    frame_end(b, at);
}

void kqvm_frame_write_not_here(kqvm_frame_buf_t* b, uint64_t frame, const char* node, size_t node_len) {
    size_t at = frame_begin(b, KQVM_FRAME_NOT_HERE);
    put_le(b, frame, 8);
    put_str(b, node, node_len);
    frame_end(b, at);
}

void kqvm_frame_write_cancel(kqvm_frame_buf_t* b, const char* call_id, size_t call_id_len) {
    size_t at = frame_begin(b, KQVM_FRAME_CANCEL);
    put_str(b, call_id, call_id_len);
    frame_end(b, at);
}

void kqvm_frame_write_refusal(kqvm_frame_buf_t* b, uint64_t frame, uint8_t reason, const char* text, size_t text_len,
                              uint64_t retry_after_ms) {
    size_t at = frame_begin(b, KQVM_FRAME_REFUSAL);
    put_le(b, frame, 8);
    put_u8(b, reason);
    put_str(b, text, text_len);
    put_le(b, retry_after_ms, 8);
    frame_end(b, at);
}

void kqvm_frame_write_close(kqvm_frame_buf_t* b) {
    size_t at = frame_begin(b, KQVM_FRAME_CLOSE);
    frame_end(b, at);
}

void kqvm_frame_write_heartbeat(kqvm_frame_buf_t* b) {
    size_t at = frame_begin(b, KQVM_FRAME_HEARTBEAT);
    frame_end(b, at);
}

kqvm_frame_status_t kqvm_frame_read_ack(const uint8_t* body, size_t body_len, uint64_t* frame) {
    rd_t r = {body, body_len, 0};
    *frame = get_le(&r, 8);
    return r.bad ? KQVM_FRAME_MALFORMED : KQVM_FRAME_OK;
}

kqvm_frame_status_t kqvm_frame_read_not_here(const uint8_t* body, size_t body_len, uint64_t* frame, kqvm_frame_str_t* node) {
    rd_t r = {body, body_len, 0};
    *frame = get_le(&r, 8);
    *node = get_str(&r);
    return r.bad ? KQVM_FRAME_MALFORMED : KQVM_FRAME_OK;
}

kqvm_frame_status_t kqvm_frame_read_cancel(const uint8_t* body, size_t body_len, kqvm_frame_str_t* call_id) {
    rd_t r = {body, body_len, 0};
    *call_id = get_str(&r);
    return r.bad || call_id->len == 0 ? KQVM_FRAME_MALFORMED : KQVM_FRAME_OK;
}

kqvm_frame_status_t kqvm_frame_read_refusal(const uint8_t* body, size_t body_len, uint64_t* frame, uint8_t* reason,
                                          kqvm_frame_str_t* text, uint64_t* retry_after_ms) {
    rd_t r = {body, body_len, 0};
    *frame = get_le(&r, 8);
    *reason = (uint8_t)get_le(&r, 1);
    *text = get_str(&r);
    /* the delay advised, a minor version's addition: 0 from a writer of an earlier one */
    uint64_t retry = 0;
    if (!r.bad && r.left >= 8) retry = get_le(&r, 8);
    if (retry_after_ms != NULL) *retry_after_ms = retry;
    return r.bad || *reason < KQVM_REFUSED_RIGHT || *reason > KQVM_REFUSED_FROZEN_FULL ? KQVM_FRAME_MALFORMED : KQVM_FRAME_OK;
}
