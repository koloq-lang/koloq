/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The host of a process's log entries.
 *
 * A program that embeds the VM -- the runtime of a cluster -- may take every entry the `log`
 * module writes, before any formatting, with the actor that wrote it: it attaches one host,
 * before the program runs. Without a host, `log` writes its entries itself. No Koloq code
 * attaches or replaces the host: it is the embedder's.
 */
#ifndef KQVM_LOG_HOST_H
#define KQVM_LOG_HOST_H

#include <stddef.h>
#include <stdint.h>

/* One entry, as `log` hands it: its level (log.Level's number), its time (milliseconds since
 * the epoch), its fields (keys and values, UTF-8, NUL-terminated, `field_count` of each), its
 * message, and the actor that wrote it (the program's root actor for main). It lives for the
 * call only. */
typedef struct kqvm_log_entry {
    int32_t level;
    int64_t epoch_ms;
    uint32_t field_count;
    const char* const* keys;
    const char* const* values;
    const char* message;
    uint64_t actor_id;
} kqvm_log_entry_t;

/* Takes one entry, on the thread of the actor that wrote it: several actors call it at once. */
typedef void (*kqvm_log_host_take_fn)(void* ctx, const kqvm_log_entry_t* entry);

/* Attaches the host, before the program runs: 1, or 0 when one is attached already. */
int kqvm_log_host_attach(kqvm_log_host_take_fn take, void* ctx);

/* Detaches the host, after the program has stopped. */
void kqvm_log_host_detach(void);

/* Attaches the VM's own host of diagnostics, which writes each entry on stderr as
 * `log host: <level> <epoch_ms> actor <id> <key>=<value>... | <message>` (KQVM_LOG_HOST=stderr). */
int kqvm_log_host_attach_stderr(void);

#endif
