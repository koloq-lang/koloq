/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The frames of a link between two nodes (Actor Mesh annex A.9): the handshake of each of its two
 * lanes, a frame's head, and the frames themselves written and read -- MESSAGE and REPLY on the
 * data lane, ACK, NOT-HERE, CANCEL, REFUSAL and CLOSE on the control lane, CHUNK for a message cut
 * in pieces. Bytes only: what an argument or a reply holds is written by the image's code, and
 * travels here as an opaque tail. Integers are little-endian; a `str` is a u32 length, then its
 * UTF-8 bytes. A frame read is a view into the bytes it was read from: its strings point there. */
#ifndef KQVM_FRAME_H
#define KQVM_FRAME_H

#include <stddef.h>
#include <stdint.h>

#define KQVM_LINK_MAJOR 1u
#define KQVM_LINK_MINOR 0u
#define KQVM_LINK_ID_SIZE 16u
#define KQVM_FRAME_CHUNK_SIZE (64u * 1024u)       /* a message past it goes in CHUNKs (A.9 r. 25) */
#define KQVM_FRAME_MAX_CHAIN 64u                  /* the most URLs in a wait chain */
#define KQVM_FRAME_MAX_VALUES 8u                  /* the most inherited values of a call context */
#define KQVM_FRAME_MAX_VALUE 256u                 /* the longest key or value of one, in bytes */

enum { KQVM_LANE_CONTROL = 1, KQVM_LANE_DATA = 2 };

typedef enum {
    KQVM_FRAME_MESSAGE = 1,
    KQVM_FRAME_REPLY = 2,
    KQVM_FRAME_ACK = 3,
    KQVM_FRAME_NOT_HERE = 4,
    KQVM_FRAME_CANCEL = 5,
    KQVM_FRAME_REFUSAL = 6,
    KQVM_FRAME_CHUNK = 7,
    KQVM_FRAME_CLOSE = 8,
    KQVM_FRAME_HEARTBEAT = 9     /* no content: the peer is alive, its control lane quiet */
} kqvm_frame_kind_t;

/* Why a message was refused on arrival (A.9 r. 31). */
typedef enum {
    KQVM_REFUSED_RIGHT = 1,
    KQVM_REFUSED_EXPIRED = 2,
    KQVM_REFUSED_MAILBOX_FULL = 3,
    KQVM_REFUSED_UNKNOWN_METHOD = 4,
    KQVM_REFUSED_TOO_LARGE = 5,
    KQVM_REFUSED_UNREADABLE = 6,
    KQVM_REFUSED_STALE = 7,
    KQVM_REFUSED_FROZEN_FULL = 8     /* a frozen value finds no room: the region or the remote share */
} kqvm_refusal_reason_t;

/* What reading gave. */
typedef enum {
    KQVM_FRAME_OK = 0,
    KQVM_FRAME_INCOMPLETE = 1,   /* not all of it is there yet: read more */
    KQVM_FRAME_TOO_LONG = 2,     /* longer than the reader announced: the link closes, unread */
    KQVM_FRAME_MALFORMED = 3,    /* short, a length past its end, a value out of its range */
    KQVM_FRAME_UNKNOWN = 4       /* a kind this version does not know: skipped by its length */
} kqvm_frame_status_t;

/* A string read: `len` bytes at `bytes`, inside the frame read (not NUL-terminated). */
typedef struct {
    const char* bytes;
    uint32_t len;
} kqvm_frame_str_t;

/* A growing buffer of bytes written. */
typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
    int failed;                 /* an allocation failed: what follows is not written */
} kqvm_frame_buf_t;

void kqvm_frame_buf_init(kqvm_frame_buf_t* b);
void kqvm_frame_buf_free(kqvm_frame_buf_t* b);

/* ---- The handshake (A.9 r. 6) ------------------------------------------------------------- */

typedef struct {
    uint16_t major;
    uint16_t minor;
    uint8_t lane;               /* KQVM_LANE_CONTROL or KQVM_LANE_DATA */
    kqvm_frame_str_t node;       /* the identity of the node that writes it */
    uint32_t max_frame;         /* the longest frame it accepts */
    uint8_t link[KQVM_LINK_ID_SIZE];
} kqvm_link_hello_t;

void kqvm_link_hello_write(kqvm_frame_buf_t* b, const kqvm_link_hello_t* h);
/* A handshake at `buf`: KQVM_FRAME_OK with *used its length, or KQVM_FRAME_INCOMPLETE, or
 * KQVM_FRAME_MALFORMED (not KQT1, a lane other than 1 or 2). A major version other than this one's
 * is read: the caller refuses the link (A.9 r. 10). */
kqvm_frame_status_t kqvm_link_hello_read(const uint8_t* buf, size_t len, kqvm_link_hello_t* h, size_t* used);

/* ---- A frame's head (A.9 r. 13 to 16) ----------------------------------------------------- */

/* The lane of a kind of frame; 0 for a kind this version does not know. */
int kqvm_frame_lane(uint8_t kind);

/* The head of the frame at `buf`: its kind and its whole length (the 4 bytes of its length
 * included) in *frame_len. Checked before anything else is read: a length past `max_frame` is
 * KQVM_FRAME_TOO_LONG, whatever follows. */
kqvm_frame_status_t kqvm_frame_head(const uint8_t* buf, size_t len, uint32_t max_frame, uint8_t* kind,
                                  uint32_t* frame_len);

/* ---- MESSAGE (A.9 r. 18) ------------------------------------------------------------------ */

typedef struct {
    uint8_t kind;               /* the values of mesh.CallerKind, 1 to 5 */
    kqvm_frame_str_t package, application, signer, level, namespace_, node, actor, principal, user, user_namespace;
} kqvm_frame_caller_t;

typedef struct {
    uint64_t frame;
    kqvm_frame_str_t target;
    uint64_t target_epoch;
    kqvm_frame_str_t sender;     /* empty: a sender without an identity */
    uint64_t sender_epoch;
    uint64_t sequence;
    kqvm_frame_str_t type;       /* the canonical name of the type that declares the method */
    kqvm_frame_str_t method;
    uint8_t signature[16];
    uint8_t call_kind;          /* 1 without a reply, 2 await, 3 async */
    uint64_t correlation;
    uint64_t delay_ms;          /* the delay left, a duration; 0 for none */
    uint16_t chain_count;
    kqvm_frame_str_t chain[KQVM_FRAME_MAX_CHAIN];
    kqvm_frame_caller_t caller;
    kqvm_frame_str_t call_id;
    uint8_t cancelled;
    uint8_t value_count;
    kqvm_frame_str_t keys[KQVM_FRAME_MAX_VALUES];
    kqvm_frame_str_t values[KQVM_FRAME_MAX_VALUES];
    kqvm_frame_str_t traceparent, tracestate;
    uint64_t age_ms;
    uint32_t arg_count;         /* 32 at most */
    const uint8_t* args;        /* the arguments' shapes and values, then their records (the image's) */
    size_t args_len;
    /* after the arguments (a minor version's addition): the name each key of the chain shows
     * by -- its URL, or its class for an actor without identity -- and the actor whose own delay set
     * the deadline, with that delay; none, "" and 0 from a writer that does not write them */
    uint16_t name_count;
    kqvm_frame_str_t names[KQVM_FRAME_MAX_CHAIN];
    kqvm_frame_str_t origin;
    uint64_t origin_ms;
} kqvm_frame_message_t;

/* The MESSAGE `m` appended to `b`, its head included (`m->args` copied as it is). */
void kqvm_frame_write_message(kqvm_frame_buf_t* b, const kqvm_frame_message_t* m);
/* The MESSAGE whose content is `body` (after the head: `body_len` bytes): KQVM_FRAME_OK, or
 * KQVM_FRAME_MALFORMED -- short, a string past the end, a call kind, a caller kind, a cancelled
 * flag or a count out of its range. The arguments are found by their length: what follows them
 * is a field of a later minor version, skipped. */
kqvm_frame_status_t kqvm_frame_read_message(const uint8_t* body, size_t body_len, kqvm_frame_message_t* m);

/* ---- REPLY (A.9 r. 22) -------------------------------------------------------------------- */

typedef struct {
    uint64_t frame;
    uint64_t correlation;
    kqvm_frame_str_t call_id;
    uint8_t outcome;            /* 0 a value, 1 an exception */
    kqvm_frame_str_t class_name; /* an exception's canonical class name */
    kqvm_frame_str_t text;       /* its message */
    const uint8_t* value;       /* the value, or the exception's object: shape, value, records */
    size_t value_len;
} kqvm_frame_reply_t;

void kqvm_frame_write_reply(kqvm_frame_buf_t* b, const kqvm_frame_reply_t* r);
kqvm_frame_status_t kqvm_frame_read_reply(const uint8_t* body, size_t body_len, kqvm_frame_reply_t* r);

/* ---- CHUNK (A.9 r. 25) -------------------------------------------------------------------- */

typedef struct {
    uint64_t frame;             /* the whole message's number */
    uint32_t rank;
    uint8_t last;
    uint8_t kind;               /* on rank 0 only: the whole message's kind (1 or 2) */
    const uint8_t* bytes;
    size_t len;
} kqvm_frame_chunk_t;

/* The frame `whole` (head included) appended to `b` as CHUNKs of KQVM_FRAME_CHUNK_SIZE at most,
 * numbered `frame`. */
void kqvm_frame_write_chunks(kqvm_frame_buf_t* b, uint64_t frame, const uint8_t* whole, size_t whole_len);
/* One CHUNK of the message `frame`: `len` bytes of its content (after its head), its rank, whether
 * it is the last; `kind` (the whole message's) written on rank 0 only. */
void kqvm_frame_write_chunk(kqvm_frame_buf_t* b, uint64_t frame, uint32_t rank, int last, uint8_t kind,
                           const uint8_t* bytes, size_t len);
kqvm_frame_status_t kqvm_frame_read_chunk(const uint8_t* body, size_t body_len, kqvm_frame_chunk_t* c);

/* ---- The control lane (A.9 r. 28 to 32) --------------------------------------------------- */

void kqvm_frame_write_ack(kqvm_frame_buf_t* b, uint64_t frame);
void kqvm_frame_write_not_here(kqvm_frame_buf_t* b, uint64_t frame, const char* node, size_t node_len);
void kqvm_frame_write_cancel(kqvm_frame_buf_t* b, const char* call_id, size_t call_id_len);
/* `retry_after_ms`: the delay the refusal advises before calling again (0 for none). */
void kqvm_frame_write_refusal(kqvm_frame_buf_t* b, uint64_t frame, uint8_t reason, const char* text, size_t text_len,
                              uint64_t retry_after_ms);
void kqvm_frame_write_close(kqvm_frame_buf_t* b);
void kqvm_frame_write_heartbeat(kqvm_frame_buf_t* b);

kqvm_frame_status_t kqvm_frame_read_ack(const uint8_t* body, size_t body_len, uint64_t* frame);
kqvm_frame_status_t kqvm_frame_read_not_here(const uint8_t* body, size_t body_len, uint64_t* frame, kqvm_frame_str_t* node);
kqvm_frame_status_t kqvm_frame_read_cancel(const uint8_t* body, size_t body_len, kqvm_frame_str_t* call_id);
/* `*retry_after_ms` (when not NULL): the delay advised, 0 when the writer gave none or wrote an
 * earlier version without it. */
kqvm_frame_status_t kqvm_frame_read_refusal(const uint8_t* body, size_t body_len, uint64_t* frame, uint8_t* reason,
                                          kqvm_frame_str_t* text, uint64_t* retry_after_ms);

#endif
