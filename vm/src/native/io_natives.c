/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `io`, ALL 15 of its own ids -- print
 * family (5 ids), `io.file` stream primitives (5 more, `0x020B`-`0x020F`,
 * prerequisite for `compress`'s own real conformance programs), and the
 * remaining 5: `read_line`(0x0203)/`read_char`(0x0209) (the
 * two genuinely-blocking-on-stdin natives, the THIRD real consumer of
 * the generic blocking-native-call mechanism, `kqvm_cpu_blocking_resume`/
 * `_start`, after `sys_sleep` and `fs_lock`), `format`(0x0206, backs
 * BOTH the bare `io` module's `IO_FORMAT_STR` binding AND
 * `io.fmt.format` -- confirmed the SAME native id via `io/fmt/fmt.kq`'s
 * own `#native(function="format", id=0x0206)`), and
 * `read_bytes`/`write_bytes`(0x0210/0x0211, `io/file/file.kq`'s own
 * `__io_read_bytes`/`__io_write_bytes`, mirroring `compress_natives.c`'s
 * own `read_file`/`write_file` shape exactly).
 *
 * `io.file`'s natives (`__file_open`/`_read`/`_write`/`_flush`/`_close`,
 * `io/file/file.kq`) use a handle table:
 * `__file_open` returns an opaque, monotonic `int64` handle (or
 * -1 on failure) indexing a process-global table of open `FILE*`
 * streams (never reused, so a stale handle can never alias a fresh
 * file -- the rest operate on that handle.
 * Opened in BINARY mode (`fopen`'s "rb"/"wb"/"ab"): bytes in, bytes out,
 * the same on every platform. The "b" changes nothing on POSIX, but the
 * Windows CRT's text mode would write each "\n" as "\r\n", drop "\r" on
 * read and stop at 0x1A -- so the same .kqx would write different files
 * per OS. This is the file counterpart of
 * pal_console_init(): no newline translation anywhere, on any
 * platform.
 *
 * One deliberate simplification: `__file_read`'s
 * own `max` argument is treated as a BYTE count here, not a decoded
 * UTF-8 CHARACTER count (a text-mode read of `n` would decode `n`
 * Unicode characters). This only matters for multi-byte
 * (non-ASCII) content -- a chunk boundary could, in principle, split a
 * multi-byte UTF-8 sequence across two reads. Since a Koloq `string`'s
 * own on-heap representation (`STR_VALUE`) is raw bytes with a length
 * prefix, never validated or re-decoded on `+` concatenation (a plain
 * byte copy), splitting mid-character is harmless here: `File.read_all`'s own
 * loop (io/file/file.kq) reassembles the exact original bytes by plain
 * concatenation regardless of where each chunk boundary fell. Neither
 * `io.file`'s own real conformance program (`tests/lang/modules/io/
 * programs/file.kq`) nor `compress`'s own exercise non-ASCII content, so
 * this narrowing is documented but unexercised either way.
 *
 * `read_line` (kqvm_io_read_line_bytes, a portable getline) strips exactly
 * one trailing '\n' if present, empty string at EOF -- and only
 * that one byte. A CRLF-terminated
 * line keeps its own trailing '\r' (byte-for-byte, no universal-newline
 * translation): newline translation is off everywhere in this VM, so
 * the line is exactly the bytes of the file, and this is
 * not a narrowing. `read_char` reads exactly one BYTE (`fgetc`), 0 at EOF --
 * matches this whole runtime's own pre-existing `KQVM_TYPE_CHAR` width
 * (1 byte, value.c's own decode), so it's not a NEW narrowing, just
 * this native honoring the type's own established representation.
 *
 * `format`'s own algorithm (`kqvm_fmt_do_format` and its helpers, below)
 * implements the full
 * `[[fill]align][sign][#][0][width][,][.precision][type]` mini-language
 * (types `b`/`B`/`o`/`d`/`x`/`X`/`f`/`F`/`e`/`E`/`g`/`G`/`%`/`s`/`c`/`p`/
 * `z`/`Z`), the usual format-spec grammar. Two narrowings of that
 * grammar, both DOCUMENTED and UNEXERCISED by the
 * real conformance program (`tests/lang/modules/io/programs/fmt.kq`,
 * which only exercises `.2f`/`x`/`X`/`.3s`/`05d`/`b`): (1) `,`/`_`
 * thousands-grouping is applied for `d` and the float types only,
 * silently ignored (not rejected) for `b`/`o`/`x`/`X` -- a strict
 * formatter rejects `,` for those and groups `_` in
 * fours there, neither of which this whole runtime has any exception
 * mechanism to raise through a native anyway; (2) numeric formatting
 * builds the digit text itself
 * (`snprintf` for the raw conversion, manual binary digits, manual
 * grouping) and reuses the SAME general `kqvm_fmt_apply_width` helper
 * the `p`/`z`/`Z`/`c`/`s`/fallback paths use for
 * sign/prefix-aware `=`-alignment -- equivalent output for every
 * spec shape exercised, but not proven byte-identical to
 * a full-grammar numeric formatter across the whole spec space (e.g. `g`/
 * `G`'s own trailing-zero-stripping rules).
 */
#include "kqvm/native.h"
#include "kqvm/native_mask.h"

#if KQVM_ENABLE_IO
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_IO_PRINT 0x0201u
#define KQVM_NATIVE_ID_IO_PRINTLN 0x0202u
#define KQVM_NATIVE_ID_IO_READ_LINE 0x0203u
#define KQVM_NATIVE_ID_IO_FORMAT 0x0206u
#define KQVM_NATIVE_ID_IO_EPRINT 0x0207u
#define KQVM_NATIVE_ID_IO_EPRINTLN 0x0208u
#define KQVM_NATIVE_ID_IO_READ_CHAR 0x0209u
#define KQVM_NATIVE_ID_IO_FLUSH 0x020Au
#define KQVM_NATIVE_ID_IO_FILE_OPEN 0x020Bu
#define KQVM_NATIVE_ID_IO_FILE_READ 0x020Cu
#define KQVM_NATIVE_ID_IO_FILE_WRITE 0x020Du
#define KQVM_NATIVE_ID_IO_FILE_FLUSH 0x020Eu
#define KQVM_NATIVE_ID_IO_FILE_CLOSE 0x020Fu
#define KQVM_NATIVE_ID_IO_READ_BYTES 0x0210u
#define KQVM_NATIVE_ID_IO_WRITE_BYTES 0x0211u
#define KQVM_NATIVE_ID_IO_FILE_WRITE_BYTES 0x0212u
#define KQVM_NATIVE_ID_IO_FILE_READ_BYTES 0x0213u
#define KQVM_NATIVE_ID_IO_FILE_READ_AT 0x0218u
#define KQVM_NATIVE_ID_IO_FILE_WRITE_AT 0x0219u
#define KQVM_NATIVE_ID_IO_FILE_SYNC 0x021Au
#define KQVM_NATIVE_ID_IO_DIR_SYNC 0x021Bu
#define KQVM_NATIVE_ID_IO_STDIN_READ 0x0214u
#define KQVM_NATIVE_ID_IO_REDIRECT_OUTPUT 0x0215u
#define KQVM_NATIVE_ID_IO_RESTORE_OUTPUT 0x0216u
#define KQVM_NATIVE_ID_IO_FILE_IS_OPEN 0x0217u
#define KQVM_NATIVE_ID_IO_ORIGINAL_WRITE 0x021Cu

/* ---- `io.file` open-file handle table --------------------------------- */

static void kqvm_io_file_retain(uint64_t handle);
static void kqvm_io_file_release(uint64_t handle);

/* Two locks for the table below. g_kqvm_io_file_mutex serialises the file natives and is held
 * across a transfer, so for as long as a read of a pipe waits. g_kqvm_io_table_mutex guards
 * what kqvm_io_flush_outputs reads -- the slots, their count, their last transfer -- and is
 * never held across a transfer: they change under both (taken in that order), and are read
 * under either. */
static pal_mutex_t* g_kqvm_io_file_mutex = NULL;
static pal_mutex_t* g_kqvm_io_table_mutex = NULL;
static pal_mutex_t* g_kqvm_io_redirect_mutex = NULL;   /* the saved descriptors below */
static FILE** g_kqvm_io_file_slots = NULL;
static uint32_t* g_kqvm_io_file_refs = NULL;   /* per slot: the File objects that own it (gc.h) */
static uint8_t* g_kqvm_io_file_last = NULL;    /* per slot: its last transfer, KQVM_IO_READ or KQVM_IO_WRITE */
/* per slot: why the first write the system refused failed (PAL_OSERR_NONE: none did). The C
 * library drops the buffer of a failed flush, so a later one succeeds: the failure is kept, for
 * `flush` and `close` to say it again. */
static pal_os_error_t* g_kqvm_io_file_error = NULL;
#define KQVM_IO_READ 1u
#define KQVM_IO_WRITE 2u
static size_t g_kqvm_io_file_slot_count = 0;
static size_t g_kqvm_io_file_slot_cap = 0;

void kqvm_io_module_init(void) {
    if (g_kqvm_io_file_mutex == NULL) {
        g_kqvm_io_file_mutex = pal_mutex_create();
    }
    if (g_kqvm_io_table_mutex == NULL) {
        g_kqvm_io_table_mutex = pal_mutex_create();
    }
    if (g_kqvm_io_redirect_mutex == NULL) {
        g_kqvm_io_redirect_mutex = pal_mutex_create();
    }
    kqvm_gc_final_set_kind(KQVM_GC_FINAL_IO_FILE, kqvm_io_file_release, kqvm_io_file_retain);
}

void kqvm_io_module_destroy(void) {
    for (size_t i = 0; i < g_kqvm_io_file_slot_count; i++) {
        if (g_kqvm_io_file_slots[i] != NULL) {
            pal_os_error_clear();
            if (fclose(g_kqvm_io_file_slots[i]) != 0 && g_kqvm_io_file_error[i].kind == PAL_OSERR_NONE) {
                pal_output_lost(pal_os_error_take().code);
            }
        }
    }
    free(g_kqvm_io_file_slots);
    g_kqvm_io_file_slots = NULL;
    free(g_kqvm_io_file_refs);
    g_kqvm_io_file_refs = NULL;
    free(g_kqvm_io_file_last);
    g_kqvm_io_file_last = NULL;
    free(g_kqvm_io_file_error);
    g_kqvm_io_file_error = NULL;
    g_kqvm_io_file_slot_count = 0;
    g_kqvm_io_file_slot_cap = 0;
    pal_mutex_destroy(g_kqvm_io_file_mutex);
    g_kqvm_io_file_mutex = NULL;
    pal_mutex_destroy(g_kqvm_io_table_mutex);
    g_kqvm_io_table_mutex = NULL;
    pal_mutex_destroy(g_kqvm_io_redirect_mutex);
    g_kqvm_io_redirect_mutex = NULL;
}

/* Caller must hold g_kqvm_io_file_mutex. 1-based dense handle, never
 * reclaimed (a closed slot's own FILE* is set to NULL, not removed) --
 * same design point as hash_natives.c's own streaming-state table.
 */
static int64_t kqvm_io_file_open_locked(FILE* fh) {
    pal_mutex_lock(g_kqvm_io_table_mutex);
    if (g_kqvm_io_file_slot_count == g_kqvm_io_file_slot_cap) {
        size_t new_cap = (g_kqvm_io_file_slot_cap == 0) ? 8 : g_kqvm_io_file_slot_cap * 2;
        g_kqvm_io_file_slots = (FILE**)realloc(g_kqvm_io_file_slots, new_cap * sizeof(FILE*));
        g_kqvm_io_file_refs = (uint32_t*)realloc(g_kqvm_io_file_refs, new_cap * sizeof(uint32_t));
        g_kqvm_io_file_last = (uint8_t*)realloc(g_kqvm_io_file_last, new_cap * sizeof(uint8_t));
        g_kqvm_io_file_error = (pal_os_error_t*)realloc(g_kqvm_io_file_error, new_cap * sizeof(pal_os_error_t));
        g_kqvm_io_file_slot_cap = new_cap;
    }
    g_kqvm_io_file_slots[g_kqvm_io_file_slot_count] = fh;
    g_kqvm_io_file_refs[g_kqvm_io_file_slot_count] = 0;
    g_kqvm_io_file_last[g_kqvm_io_file_slot_count] = 0;
    memset(&g_kqvm_io_file_error[g_kqvm_io_file_slot_count], 0, sizeof(pal_os_error_t));
    g_kqvm_io_file_slot_count++;
    int64_t handle = (int64_t)g_kqvm_io_file_slot_count;
    pal_mutex_unlock(g_kqvm_io_table_mutex);
    return handle;
}

/* Caller must hold g_kqvm_io_file_mutex. A write on the open handle `handle` just failed: the
 * system's cause, kept when it is the first one. */
static void kqvm_io_file_failed_locked(int64_t handle) {
    pal_os_error_t err = pal_os_error_take();
    if (err.kind == PAL_OSERR_NONE) {
        err.kind = PAL_OSERR_EIO;   /* a failure the C library gave no cause for */
    }
    if (g_kqvm_io_file_error[handle - 1].kind == PAL_OSERR_NONE) {
        g_kqvm_io_file_error[handle - 1] = err;
    }
}

/* Caller must hold g_kqvm_io_file_mutex. What `os_error` answers next: why a write on `handle`
 * failed, nothing when all of them went through. */
static void kqvm_io_file_report_locked(kqvm_cpu_t* cpu, int64_t handle) {
    pal_os_error_t err = g_kqvm_io_file_error[handle - 1];
    cpu->os_error_kind = err.kind;
    cpu->os_error_code = err.code;
}

/* Caller must hold g_kqvm_io_file_mutex. Before a transfer `op` on the open handle `handle`
 * (its stream `fh`): a stream opened for reading and writing ("r+b") must not go from a
 * write to a read without fflush, nor from a read to a write without a seek (C11 7.21.5.3). */
static void kqvm_io_file_turn_locked(int64_t handle, FILE* fh, uint8_t op) {
    uint8_t* last = &g_kqvm_io_file_last[handle - 1];
    if (*last == KQVM_IO_WRITE && op == KQVM_IO_READ) {
        pal_os_error_clear();
        if (fflush(fh) != 0) {
            kqvm_io_file_failed_locked(handle);
        }
    } else if (*last == KQVM_IO_READ && op == KQVM_IO_WRITE) {
        fseek(fh, 0, SEEK_CUR);
    }
    /* after the fflush: a stream marked as read is one kqvm_io_flush_outputs leaves alone */
    pal_mutex_lock(g_kqvm_io_table_mutex);
    *last = op;
    pal_mutex_unlock(g_kqvm_io_table_mutex);
}

/* Caller must hold g_kqvm_io_file_mutex. NULL for an unknown/closed
 * handle -- every caller below treats that as a silent no-op/empty
 * result, never a fault.
 */
static FILE* kqvm_io_file_get_locked(int64_t handle) {
    if (handle < 1 || handle > (int64_t)g_kqvm_io_file_slot_count) {
        return NULL;
    }
    return g_kqvm_io_file_slots[handle - 1];
}

/* A File object owns its file (gc.h): the last one collected closes it. */
static void kqvm_io_file_retain(uint64_t handle) {
    if (g_kqvm_io_file_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_io_file_mutex);
    if (handle >= 1 && handle <= (uint64_t)g_kqvm_io_file_slot_count) {
        g_kqvm_io_file_refs[handle - 1]++;
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
}

/* Caller must hold g_kqvm_io_file_mutex, `handle` an open one. Closed under the table lock, so
 * that kqvm_io_flush_outputs never flushes a stream being closed. */
static void kqvm_io_file_close_locked(int64_t handle, int dropped) {
    pal_mutex_lock(g_kqvm_io_table_mutex);
    int told = g_kqvm_io_file_error[handle - 1].kind != PAL_OSERR_NONE;   /* an exception said it */
    pal_os_error_clear();
    if (fclose(g_kqvm_io_file_slots[handle - 1]) != 0) {
        kqvm_io_file_failed_locked(handle);   /* what the handle buffered did not reach the file */
        if (dropped && !told) {
            pal_output_lost(g_kqvm_io_file_error[handle - 1].code);   /* nobody is told but the end of the run */
        }
    }
    g_kqvm_io_file_slots[handle - 1] = NULL;
    pal_mutex_unlock(g_kqvm_io_table_mutex);
}

/* The collector freed a File: at its last owner the file is closed, as `close` closes it -- a
 * File dropped without `close()` kept its descriptor until the process ended. */
static void kqvm_io_file_release(uint64_t handle) {
    if (g_kqvm_io_file_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_io_file_mutex);
    if (handle >= 1 && handle <= (uint64_t)g_kqvm_io_file_slot_count && g_kqvm_io_file_refs[handle - 1] > 0 &&
        --g_kqvm_io_file_refs[handle - 1] == 0 && g_kqvm_io_file_slots[handle - 1] != NULL) {
        kqvm_io_file_close_locked((int64_t)handle, 1);
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
}

/* Public: registers an externally-created FILE* (e.g. `fs_mkstemp`'s own
 * `fdopen`'d descriptor, fs_natives.c) into this SAME handle table, so
 * `io.file.File`'s own `handle: int64` field can operate on it exactly
 * like a handle from `__file_open` (`fs.temp.NamedTempFile` derives from
 * `io.file.File`).
 */
int64_t kqvm_io_register_open_file(FILE* fh) {
    pal_mutex_lock(g_kqvm_io_file_mutex);
    int64_t handle = kqvm_io_file_open_locked(fh);
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    return handle;
}

static int kqvm_native_io_file_open(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t path_v = kqvm_native_read_stack(cpu, 0, &d0);
    if (path_v.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t d1;
    kqvm_val_t mode_v = kqvm_native_read_stack(cpu, d0, &d1);
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, path_v.as.u64, &len);
    kqvm_native_os_error_begin(cpu);
    if (bytes == NULL || len >= 4096) {
        kqvm_native_os_error_set(cpu, PAL_OSERR_ENAMETOOLONG);
        kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT64, -1));
        return 1;
    }
    char path[4096];
    memcpy(path, bytes, len);
    path[len] = '\0';
    if (kqvm_isolated && mode_v.as.i64 != 0) {
        /* a copy that speaks to no one reads files, never writes them: an open to write empties
         * the file at once (native_mask.h) */
        static const char why[] = "opening a file to write is refused: the copy is isolated";
        char what[48];
        snprintf(what, sizeof what, "the native 0x%04X (io)", (unsigned)KQVM_NATIVE_ID_IO_FILE_OPEN);
        kqvm_audit(cpu->actor_id, "native", what);
        return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_capability_exception", why,
                                                    sizeof why - 1);
    }
    /* 0 read, 1 write (truncated), 2 append, 3 read and write (created, not truncated) */
    const char* mode = NULL;
    switch (mode_v.as.i64) {
        case 0: mode = "rb"; break;
        case 1: mode = "wb"; break;
        case 2: mode = "ab"; break;
        case 3: break;
        default:
            kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT64, -1));
            return 1;
    }
    FILE* fh = mode != NULL ? pal_fopen(path, mode) /* UTF-8 path: _wfopen on Windows */
                            : pal_fopen_read_write(path);
    if (fh == NULL) {
        kqvm_native_os_error_capture(cpu);
    }
    int64_t handle = -1;
    if (fh != NULL) {
        pal_mutex_lock(g_kqvm_io_file_mutex);
        handle = kqvm_io_file_open_locked(fh);
        pal_mutex_unlock(g_kqvm_io_file_mutex);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

static int kqvm_native_io_file_read(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    int32_t max_bytes = (int32_t)max_v.as.i64;
    if (max_bytes < 0) {
        max_bytes = 0;
    }
    char* chunk = (max_bytes > 0) ? (char*)pal_alloc((size_t)max_bytes) : NULL;
    size_t got = 0;
    pal_mutex_lock(g_kqvm_io_file_mutex);
    FILE* fh = kqvm_io_file_get_locked(handle_v.as.i64);
    if (fh != NULL && chunk != NULL) {
        kqvm_io_file_turn_locked(handle_v.as.i64, fh, KQVM_IO_READ);
        got = fread(chunk, 1, (size_t)max_bytes, fh);
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    /* Always a REAL, freshly allocated (possibly zero-length) STR_VALUE
     * block, never address 0 -- unlike a reference type's own null
     * sentinel (address 0), a Koloq `string` has no such thing: even an
     * empty result (EOF) needs a genuine STR_VALUE block with length 0,
     * exactly like kqvm_cpu_alloc_string_result already produces for
     * every other empty-string-returning native in this codebase (e.g.
     * text_natives.c's own callers). Passing 0 here made the very next
     * `chunk != ""` comparison in io/file/file.kq's own `read_all` loop
     * fault deep in unrelated MOV_MEM_REG handling -- caught by
     * `compress`'s own real conformance program the first time
     * `io.file.read_file` actually reached EOF.
     */
    uint64_t str_addr = kqvm_cpu_alloc_string_result(cpu, chunk, got);
    if (chunk != NULL) {
        pal_free(chunk);
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, str_addr));
    return 1;
}

static int kqvm_native_io_file_write(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t data_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    if (data_v.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, data_v.as.u64, &len);
    int32_t result = 0;
    kqvm_native_os_error_begin(cpu);
    pal_mutex_lock(g_kqvm_io_file_mutex);
    FILE* fh = kqvm_io_file_get_locked(handle_v.as.i64);
    if (fh != NULL && bytes != NULL && len > 0) {
        kqvm_io_file_turn_locked(handle_v.as.i64, fh, KQVM_IO_WRITE);
        pal_os_error_clear();
        size_t written = fwrite(bytes, 1, len, fh);
        result = (int32_t)written;
        if (written != len) {
            kqvm_io_file_failed_locked(handle_v.as.i64);
            kqvm_io_file_report_locked(cpu, handle_v.as.i64);
            result = -1;
        }
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* file_is_open(handle: int64) -> bool: whether `handle` names a file open now -- a question that
 * changes nothing, where writing nothing to the file to see whether it fails would, on a pipe or
 * a socket. */
static int kqvm_native_io_file_is_open(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_io_file_mutex);
    int open = kqvm_io_file_get_locked(handle_v.as.i64) != NULL;
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(open));
    return 1;
}

/* file_write_bytes(handle: int64, data: array<uint8>) -> int32: the bytes as they are, at the
 * position of a file `__file_open` opened for WRITE or APPEND ("wb"/"ab": no line ending is
 * converted, under Windows either); their count, -1 for an unknown handle or a short write. A
 * download written as it comes. */
static int kqvm_native_io_file_write_bytes(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t data_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    kqvm_array_view_t view;
    const uint8_t* data = NULL;
    uint32_t len = 0;
    if (data_v.as.u64 != 0 && kqvm_array_load(cpu, data_v.as.u64, &view)) {
        data = kqvm_mem_ptr(cpu->mem, view.elements_off);
        len = view.size;
    }
    int32_t result = -1;
    kqvm_native_os_error_begin(cpu);
    pal_mutex_lock(g_kqvm_io_file_mutex);
    FILE* fh = kqvm_io_file_get_locked(handle_v.as.i64);
    if (fh != NULL) {
        kqvm_io_file_turn_locked(handle_v.as.i64, fh, KQVM_IO_WRITE);
        pal_os_error_clear();
        size_t written = len > 0 ? fwrite(data, 1, len, fh) : 0;
        result = (int32_t)written;
        if (written != len) {
            kqvm_io_file_failed_locked(handle_v.as.i64);
            kqvm_io_file_report_locked(cpu, handle_v.as.i64);
            result = -1;
        }
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* file_read_bytes(handle: int64, max: int32) -> array<uint8>: at most `max` bytes from the
 * position of a file opened for READ, as they are; an empty array at the end of the file (or
 * for an unknown handle, or `max` <= 0). */
static int kqvm_native_io_file_read_bytes(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    int32_t max_bytes = (int32_t)max_v.as.i64;
    uint8_t* chunk = max_bytes > 0 ? (uint8_t*)pal_alloc((size_t)max_bytes) : NULL;
    size_t got = 0;
    pal_mutex_lock(g_kqvm_io_file_mutex);
    FILE* fh = kqvm_io_file_get_locked(handle_v.as.i64);
    if (fh != NULL && chunk != NULL) {
        kqvm_io_file_turn_locked(handle_v.as.i64, fh, KQVM_IO_READ);
        got = fread(chunk, 1, (size_t)max_bytes, fh);
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    /* the bytes are in C memory: the array may compact the heap to fit */
    kqvm_val_t result;
    int created = kqvm_native_new_byte_array(cpu, chunk, got, &result);
    if (chunk != NULL) {
        pal_free(chunk);
    }
    if (!created) {
        return 0;   /* out of heap: the call site collects and calls again only for a pure native, so it faults */
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* file_read_at(handle: int64, offset: int64, max: int32) -> array<uint8>: at most `max` bytes
 * at `offset` of an open file, as they are, without moving its position; fewer at the end of
 * the file, none for an unknown handle, a negative offset, `max` <= 0 or an error. */
static int kqvm_native_io_file_read_at(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t offset_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;
    int32_t max_bytes = (int32_t)max_v.as.i64;
    uint8_t* chunk = max_bytes > 0 && offset_v.as.i64 >= 0 ? (uint8_t*)pal_alloc((size_t)max_bytes) : NULL;
    size_t got = 0;
    pal_mutex_lock(g_kqvm_io_file_mutex);
    FILE* fh = kqvm_io_file_get_locked(handle_v.as.i64);
    if (fh != NULL && chunk != NULL) {
        fflush(fh);                              /* what this handle buffered is read too */
        long long n = pal_file_read_at(fh, (uint64_t)offset_v.as.i64, chunk, (size_t)max_bytes);
        got = n > 0 ? (size_t)n : 0;
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    kqvm_val_t result;
    int created = kqvm_native_new_byte_array(cpu, chunk, got, &result);
    if (chunk != NULL) {
        pal_free(chunk);
    }
    if (!created) {
        return 0;
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* file_write_at(handle: int64, offset: int64, data: array<uint8>) -> bool: all of `data` at
 * `offset` of an open file, across partial writes, without moving its position; false when
 * not all of it could be written (an unknown handle, a negative offset, an error). */
static int kqvm_native_io_file_write_at(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t offset_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t data_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;
    kqvm_array_view_t view;
    const uint8_t* data = NULL;
    uint32_t len = 0;
    if (data_v.as.u64 != 0 && kqvm_array_load(cpu, data_v.as.u64, &view)) {
        data = kqvm_mem_ptr(cpu->mem, view.elements_off);
        len = view.size;
    }
    int ok = 0;
    kqvm_native_os_error_begin(cpu);
    pal_mutex_lock(g_kqvm_io_file_mutex);
    FILE* fh = kqvm_io_file_get_locked(handle_v.as.i64);
    if (fh != NULL && offset_v.as.i64 >= 0) {
        pal_os_error_clear();
        ok = fflush(fh) == 0 &&                  /* what this handle buffered goes first */
             (len == 0 || pal_file_write_at(fh, (uint64_t)offset_v.as.i64, data, len));
        if (!ok) {
            kqvm_io_file_failed_locked(handle_v.as.i64);
            kqvm_io_file_report_locked(cpu, handle_v.as.i64);
        }
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    kqvm_val_t v;
    v.tag = KQVM_TYPE_BOOL;
    v.as.u64 = ok ? 1u : 0u;
    kqvm_native_write_stack(cpu, delta, v);
    return 1;
}

/* file_sync(handle: int64) -> bool: what was written to an open file made durable -- its
 * buffer flushed, then the system's; false for an unknown handle or an error. */
static int kqvm_native_io_file_sync(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    int ok = 0;
    kqvm_native_os_error_begin(cpu);
    pal_mutex_lock(g_kqvm_io_file_mutex);
    FILE* fh = kqvm_io_file_get_locked(handle_v.as.i64);
    if (fh != NULL) {
        pal_os_error_clear();
        if (fflush(fh) != 0 || !pal_file_sync(fh)) {
            kqvm_io_file_failed_locked(handle_v.as.i64);
        }
        kqvm_io_file_report_locked(cpu, handle_v.as.i64);
        ok = cpu->os_error_kind == PAL_OSERR_NONE;
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    kqvm_val_t v;
    v.tag = KQVM_TYPE_BOOL;
    v.as.u64 = ok ? 1u : 0u;
    kqvm_native_write_stack(cpu, d0, v);
    return 1;
}

/* dir_sync(path: string) -> bool: the entries of a directory made durable (a file created or
 * renamed in it); true with nothing done where the system has no such call (Windows), false
 * when the directory cannot be opened. */
static int kqvm_native_io_dir_sync(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t path_v = kqvm_native_read_stack(cpu, 0, &d0);
    uint32_t len = 0;
    const uint8_t* bytes = path_v.as.u64 != 0 ? kqvm_string_bytes(cpu->mem, path_v.as.u64, &len) : NULL;
    char* path = (char*)pal_alloc((size_t)len + 1);
    int ok = 0;
    if (path != NULL) {
        if (len > 0) memcpy(path, bytes, len);
        path[len] = '\0';
        ok = len > 0 && pal_dir_sync(path);
        pal_free(path);
    }
    kqvm_val_t v;
    v.tag = KQVM_TYPE_BOOL;
    v.as.u64 = ok ? 1u : 0u;
    kqvm_native_write_stack(cpu, d0, v);
    return 1;
}

static int kqvm_native_io_file_flush(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_native_os_error_begin(cpu);
    pal_mutex_lock(g_kqvm_io_file_mutex);
    FILE* fh = kqvm_io_file_get_locked(handle_v.as.i64);
    if (fh != NULL) {
        pal_os_error_clear();
        if (fflush(fh) != 0) {
            kqvm_io_file_failed_locked(handle_v.as.i64);
        }
        kqvm_io_file_report_locked(cpu, handle_v.as.i64);
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    return 1;
}

static int kqvm_native_io_file_close(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_native_os_error_begin(cpu);
    pal_mutex_lock(g_kqvm_io_file_mutex);
    int64_t handle = handle_v.as.i64;
    if (handle >= 1 && handle <= (int64_t)g_kqvm_io_file_slot_count && g_kqvm_io_file_slots[handle - 1] != NULL) {
        kqvm_io_file_close_locked(handle, 0);
        kqvm_io_file_report_locked(cpu, handle);
    }
    pal_mutex_unlock(g_kqvm_io_file_mutex);
    return 1;
}

static int kqvm_native_io_write(kqvm_cpu_t* cpu, int to_stderr, int with_newline) {
    size_t d0;
    kqvm_val_t arg = kqvm_native_read_stack(cpu, 0, &d0);
    if (arg.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, arg.as.u64, &len);
    if (bytes == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    /* A line is ONE write, its text and its newline together: two writes let
     * another actor's line land between them (`onRestart AonRestart B`).
     * Short lines are put together on the stack. */
    uint8_t line_buf[1024];
    uint8_t* line = NULL;
    size_t total = (size_t)len;
    const uint8_t* out = bytes;
    if (with_newline) {
        total = (size_t)len + 1;
        line = (total <= sizeof(line_buf)) ? line_buf : (uint8_t*)pal_alloc(total);
        if (line == NULL) {
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        memcpy(line, bytes, len);
        line[len] = '\n';
        out = line;
    }
    if (to_stderr) {
        pal_write_stderr(out, total);
    } else {
        pal_write_stdout(out, total);
    }
    if (line != NULL && line != line_buf) {
        pal_free(line);
    }
    return 1;
}

/* io_read_bytes(path: string) -> array<uint8,0>, io_write_bytes(path:
 * string, data: array<uint8,0>) -> bool -- byte-for-byte mirrors of
 * compress_natives.c's own `read_file`/`write_file` (same shape, same
 * binary-mode fopen/fread/fwrite, same empty-array/false sentinel on
 * any error).
 */
static int kqvm_native_io_read_bytes(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t path_v = kqvm_native_read_stack(cpu, 0, &d0);
    if (path_v.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t plen;
    const uint8_t* pbytes = kqvm_string_bytes(cpu->mem, path_v.as.u64, &plen);
    char path[4096];
    int have_path = (pbytes != NULL && plen < sizeof(path));
    if (have_path) {
        memcpy(path, pbytes, plen);
        path[plen] = '\0';
    }

    uint8_t* data = NULL;
    size_t len = 0;
    kqvm_native_os_error_begin(cpu);
    int ok = have_path && pal_read_file(path, &data, &len);
    if (!have_path) {
        kqvm_native_os_error_set(cpu, PAL_OSERR_ENAMETOOLONG);
    } else if (!ok) {
        kqvm_native_os_error_capture(cpu);
    }

    /* The path was copied above: no heap offset is held from here, and the
     * result may compact the heap to fit. */
    kqvm_val_t result;
    int created = kqvm_native_new_byte_array(cpu, data, ok ? len : 0, &result);
    if (data != NULL) {
        pal_free(data);
    }
    if (!created) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, result);
    return 1;
}

static int kqvm_native_io_write_bytes(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t path_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t data_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    if (path_v.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t plen;
    const uint8_t* pbytes = kqvm_string_bytes(cpu->mem, path_v.as.u64, &plen);
    char path[4096];
    int have_path = (pbytes != NULL && plen < sizeof(path));
    if (have_path) {
        memcpy(path, pbytes, plen);
        path[plen] = '\0';
    }

    kqvm_array_view_t view;
    const uint8_t* data = NULL;
    uint32_t len = 0;
    if (kqvm_array_load(cpu, data_v.as.u64, &view)) {
        data = kqvm_mem_ptr(cpu->mem, view.elements_off);
        len = view.size;
    }

    int ok = 0;
    kqvm_native_os_error_begin(cpu);
    if (have_path) {
        FILE* f = pal_fopen(path, "wb");
        if (f != NULL) {
            ok = (len == 0) || (fwrite(data, 1, len, f) == len);
            if (!ok) {
                kqvm_native_os_error_capture(cpu);
            }
            if (fclose(f) != 0 && ok) {
                ok = 0; /* the bytes did not reach the file (a full disk shows here) */
                kqvm_native_os_error_capture(cpu);
            }
        } else {
            kqvm_native_os_error_capture(cpu);
        }
    } else {
        kqvm_native_os_error_set(cpu, PAL_OSERR_ENAMETOOLONG);
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_bool(ok));
    return 1;
}

/* ---- Standard input: read_line/read_char, the third real consumer of
 * the generic blocking-native-call mechanism (cpu.h) -- see this file's
 * own top comment.
 */
/* Reads one line from `in` into a fresh malloc'd buffer (*out_line, freed
 * by the caller), the '\n' included when there is one, embedded NUL bytes
 * kept -- what POSIX getline does, in portable C99: getline/ssize_t do not
 * exist on MSVC. Returns the byte count, or -1 at end of file
 * before any byte or when out of memory, with *out_line NULL -- getline's
 * -1 too. getc, not fgetc: the stream lock is taken by each call either
 * way, and getc is the one allowed to be a macro. */
static long long kqvm_io_read_line_bytes(FILE* in, char** out_line) {
    size_t cap = 128;
    size_t len = 0;
    char* buf = (char*)malloc(cap);
    *out_line = NULL;
    if (buf == NULL) {
        return -1;
    }
    for (;;) {
        int ch = getc(in);
        if (ch == EOF) {
            break;
        }
        if (len == cap) {
            char* grown = (char*)realloc(buf, cap * 2);
            if (grown == NULL) {
                free(buf);
                return -1;
            }
            buf = grown;
            cap *= 2;
        }
        buf[len++] = (char)ch;
        if (ch == '\n') {
            break;
        }
    }
    if (len == 0) {
        free(buf);
        return -1;
    }
    *out_line = buf;
    return (long long)len;
}

static kqvm_val_t kqvm_io_read_line_work(kqvm_cpu_t* cpu, void* ctx, int* out_faulted) {
    (void)ctx;
    *out_faulted = 0;
    char* line = NULL;
    long long n = kqvm_io_read_line_bytes(stdin, &line);
    uint64_t addr;
    if (n < 0) {
        addr = kqvm_cpu_alloc_string_result(cpu, NULL, 0);
    } else {
        size_t len = (size_t)n;
        if (len > 0 && line[len - 1] == '\n') {
            len--;
        }
        addr = kqvm_cpu_alloc_string_result(cpu, line, len);
    }
    if (line != NULL) {
        free(line);
    }
    return kqvm_val_address(KQVM_TYPE_STRING, addr);
}

static int kqvm_native_io_read_line(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_IO_READ_LINE)) {
        return 1;
    }
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_IO_READ_LINE, 1, 0, kqvm_io_read_line_work, NULL);
}

static kqvm_val_t kqvm_io_read_char_work(kqvm_cpu_t* cpu, void* ctx, int* out_faulted) {
    (void)cpu;
    (void)ctx;
    *out_faulted = 0;
    int ch = fgetc(stdin);
    int64_t code = (ch == EOF) ? 0 : (int64_t)(unsigned char)ch;
    return kqvm_val_i64(KQVM_TYPE_CHAR, code);
}

/* io_stdin_read(max: int32) -> string, `io.stdin()`'s `read`: at most `max`
 * characters of standard input, up to and with the first newline -- a line protocol or a
 * person typing gets each line as it comes, not once `max` bytes have arrived -- and "" only
 * at the end of the input (an empty line reads "\n", which read_line could not tell from the
 * end). The text is UTF-8: a character
 * begun when `max` bytes are read is completed, so the result never cuts a sequence. The
 * stream is stdin's FILE, the one read_line and read_char use: they mix. */
static kqvm_val_t kqvm_io_stdin_read_work(kqvm_cpu_t* cpu, void* ctx, int* out_faulted) {
    *out_faulted = 0;
    int32_t max = (int32_t)(intptr_t)ctx;
    size_t cap = max > 0 ? (size_t)max + 4u : 0;
    char* buf = cap > 0 ? (char*)malloc(cap) : NULL;
    size_t len = 0;
    if (buf != NULL) {
        int32_t chars = 0;
        int ch = 0;
        while (chars < max && (ch = getc(stdin)) != EOF) {
            buf[len++] = (char)ch;
            /* a lead byte announces its continuation bytes: read them with it */
            int more = (ch & 0xE0) == 0xC0 ? 1 : (ch & 0xF0) == 0xE0 ? 2 : (ch & 0xF8) == 0xF0 ? 3 : 0;
            while (more > 0) {
                int next = getc(stdin);
                if (next == EOF) break;
                if ((next & 0xC0) != 0x80) { ungetc(next, stdin); break; }   /* not a continuation: left for the next character */
                buf[len++] = (char)next;
                more--;
            }
            chars++;
            if (ch == '\n') break;
        }
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, buf, len);
    free(buf);
    return kqvm_val_address(KQVM_TYPE_STRING, addr);
}

static int kqvm_native_io_stdin_read(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_IO_STDIN_READ)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, 0, &d0);
    int32_t max = (int32_t)max_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_IO_STDIN_READ, 1, d0, kqvm_io_stdin_read_work, (void*)(intptr_t)max);
}

static int kqvm_native_io_read_char(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_IO_READ_CHAR)) {
        return 1;
    }
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_IO_READ_CHAR, 1, 0, kqvm_io_read_char_work, NULL);
}

/* ---- `format`: StringFormatter.format's own C99 port. See this
 * file's own top comment for the two documented narrowings.
 */
typedef struct {
    char fill;
    char align;     /* 0, or one of '<' '>' '^' '=' */
    char sign;       /* 0, or one of '+' '-' ' ' */
    int alternate;
    int zero;
    int width;       /* -1 if none */
    char grouping;    /* 0, ',' or '_' */
    int precision;   /* -1 if none */
    char type[8];
} kqvm_fmt_spec_t;

static void kqvm_fmt_split_format(const char* spec, kqvm_fmt_spec_t* r) {
    r->fill = ' ';
    r->align = 0;
    r->sign = 0;
    r->alternate = 0;
    r->zero = 0;
    r->width = -1;
    r->grouping = 0;
    r->precision = -1;
    r->type[0] = '\0';

    size_t len = strlen(spec);
    size_t pos = 0;

    if (pos + 1 < len && strchr("<>^=", (unsigned char)spec[pos + 1]) != NULL) {
        r->fill = spec[pos];
        r->align = spec[pos + 1];
        pos += 2;
    } else if (pos < len && strchr("<>^=", (unsigned char)spec[pos]) != NULL) {
        r->align = spec[pos];
        pos += 1;
    }

    if (pos < len && strchr("+- ", (unsigned char)spec[pos]) != NULL) {
        r->sign = spec[pos];
        pos += 1;
    }

    if (pos < len && spec[pos] == '#') {
        r->alternate = 1;
        pos += 1;
    }

    if (pos < len && spec[pos] == '0') {
        r->zero = 1;
        r->fill = '0';
        if (r->align == 0) {
            r->align = '=';
        }
        pos += 1;
    }

    int width = 0;
    int have_width = 0;
    while (pos < len && spec[pos] >= '0' && spec[pos] <= '9') {
        width = width * 10 + (spec[pos] - '0');
        have_width = 1;
        pos += 1;
    }
    if (have_width) {
        r->width = width;
    }

    if (pos < len && (spec[pos] == ',' || spec[pos] == '_')) {
        r->grouping = spec[pos];
        pos += 1;
    }

    if (pos < len && spec[pos] == '.') {
        pos += 1;
        int prec = 0;
        while (pos < len && spec[pos] >= '0' && spec[pos] <= '9') {
            prec = prec * 10 + (spec[pos] - '0');
            pos += 1;
        }
        r->precision = prec;
    }

    if (pos < len) {
        size_t n = len - pos;
        if (n > sizeof(r->type) - 1) {
            n = sizeof(r->type) - 1;
        }
        memcpy(r->type, spec + pos, n);
        r->type[n] = '\0';
    }
}

/* The characters of the UTF-8 `text`: its code points, the bytes that do not
 * continue a sequence. */
static size_t kqvm_fmt_code_points(const char* text, size_t text_len) {
    size_t count = 0;
    for (size_t i = 0; i < text_len; i++) {
        if (((unsigned char)text[i] & 0xC0u) != 0x80u) {
            count++;
        }
    }
    return count;
}

/* Pads/aligns `text` to
 * `opt->width` characters -- code points, not bytes: counted in bytes,
 * `{s:>4}` would leave `"é€"` (5 bytes) unpadded. The
 * fill is one byte. `numeric` selects the default alignment ('>' vs '<')
 * and enables the sign/prefix-aware `=` alignment branch.
 */
static size_t kqvm_fmt_apply_width(const char* text, size_t text_len, const kqvm_fmt_spec_t* opt, int numeric,
                                   char* out, size_t out_cap) {
    size_t shown = kqvm_fmt_code_points(text, text_len);
    if (opt->width < 0 || shown >= (size_t)opt->width) {
        size_t n = text_len < out_cap ? text_len : out_cap;
        memcpy(out, text, n);
        return n;
    }

    char align = opt->align;
    if (align == 0) {
        align = numeric ? '>' : '<';
    }
    char fill = opt->fill;
    size_t padding = (size_t)opt->width - shown;

    if (align == '<') {
        size_t n = text_len < out_cap ? text_len : out_cap;
        memcpy(out, text, n);
        for (size_t i = 0; i < padding && n < out_cap; i++) {
            out[n++] = fill;
        }
        return n;
    }
    if (align == '^') {
        size_t left = padding / 2;
        size_t right = padding - left;
        size_t n = 0;
        for (size_t i = 0; i < left && n < out_cap; i++) {
            out[n++] = fill;
        }
        size_t copy = text_len < (out_cap - n) ? text_len : (out_cap - n);
        memcpy(out + n, text, copy);
        n += copy;
        for (size_t i = 0; i < right && n < out_cap; i++) {
            out[n++] = fill;
        }
        return n;
    }
    if (align == '=' && numeric) {
        size_t sign_len = 0;
        if (text_len > 0 && (text[0] == '+' || text[0] == '-' || text[0] == ' ')) {
            sign_len = 1;
        }
        size_t prefix_len = 0;
        static const char* const prefixes[] = {"0x", "0X", "0b", "0B", "0o"};
        for (int i = 0; i < 5; i++) {
            size_t plen = strlen(prefixes[i]);
            if (text_len - sign_len >= plen && memcmp(text + sign_len, prefixes[i], plen) == 0) {
                prefix_len = plen;
                break;
            }
        }
        size_t head = sign_len + prefix_len;
        size_t n = head < out_cap ? head : out_cap;
        memcpy(out, text, n);
        for (size_t i = 0; i < padding && n < out_cap; i++) {
            out[n++] = fill;
        }
        size_t rest_len = text_len - head;
        size_t copy = rest_len < (out_cap - n) ? rest_len : (out_cap - n);
        memcpy(out + n, text + head, copy);
        n += copy;
        return n;
    }
    /* default: right-align */
    size_t n = 0;
    for (size_t i = 0; i < padding && n < out_cap; i++) {
        out[n++] = fill;
    }
    size_t copy = text_len < (out_cap - n) ? text_len : (out_cap - n);
    memcpy(out + n, text, copy);
    n += copy;
    return n;
}

typedef enum { KQVM_FMT_VAL_INT, KQVM_FMT_VAL_FLOAT, KQVM_FMT_VAL_STR } kqvm_fmt_kind_t;

/* Parses the value: 0x/0b/0o-prefixed or plain
 * decimal integer, else a float, else "keep as string" -- capped at a
 * 127-byte working copy (no realistic int/float literal is longer;
 * anything at/past that length is treated as a string directly, like
 * any other text that is not a number).
 */
/* `*out_big` is set for an integer above INT64_MAX: `*out_i` then holds its
 * 64 bits, to be read unsigned -- a uint64 printed as it is, not as
 * the negative number those bits read as. */
static kqvm_fmt_kind_t kqvm_fmt_parse_value(const uint8_t* raw, uint32_t raw_len, int64_t* out_i, double* out_f,
                                           int* out_big) {
    *out_big = 0;
    if (raw == NULL || raw_len == 0 || raw_len >= 128) {
        return KQVM_FMT_VAL_STR;
    }
    char buf[128];
    memcpy(buf, raw, raw_len);
    buf[raw_len] = '\0';

    const char* p = buf;
    int neg = 0;
    if (*p == '+' || *p == '-') {
        neg = (*p == '-');
        p++;
    }
    int base = 10;
    const char* digits = p;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        digits = p + 2;
    } else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
        base = 2;
        digits = p + 2;
    } else if (p[0] == '0' && (p[1] == 'o' || p[1] == 'O')) {
        base = 8;
        digits = p + 2;
    }

    if (*digits != '\0') {
        char* endp = NULL;
        unsigned long long v = strtoull(digits, &endp, base);
        if (endp != digits && *endp == '\0') {
            int64_t sv = (int64_t)v;
            *out_i = neg ? -sv : sv;
            *out_big = (!neg && v > (unsigned long long)INT64_MAX);
            return KQVM_FMT_VAL_INT;
        }
    }
    {
        char* endp = NULL;
        double v = strtod(buf, &endp);
        if (endp != buf && *endp == '\0') {
            *out_f = v;
            return KQVM_FMT_VAL_FLOAT;
        }
    }
    return KQVM_FMT_VAL_STR;
}

/* human_size: the 'z'/'Z' types
 * (repeated division by `base` until under it or the last
 * suffix, then an integer render or a trailing-zero-stripped one-
 * decimal render).
 */
static size_t kqvm_fmt_human_size(double value, int base, const char* const* suffixes, int n_suffixes, char* out,
                                  size_t out_cap) {
    double number = value;
    const char* sign = (number < 0) ? "-" : "";
    if (number < 0) {
        number = -number;
    }
    const char* unit = suffixes[0];
    for (int i = 0; i < n_suffixes; i++) {
        unit = suffixes[i];
        if (number < (double)base || i == n_suffixes - 1) {
            break;
        }
        number /= (double)base;
    }
    char num_buf[64];
    if (number == (double)(long long)number) {
        snprintf(num_buf, sizeof(num_buf), "%lld", (long long)number);
    } else {
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%.1f", number);
        size_t tl = strlen(tmp);
        if (tl > 0 && tmp[tl - 1] == '0') {
            tmp[--tl] = '\0';
        }
        if (tl > 0 && tmp[tl - 1] == '.') {
            tmp[--tl] = '\0';
        }
        memcpy(num_buf, tmp, tl + 1);
    }
    int written = snprintf(out, out_cap, "%s%s %s", sign, num_buf, unit);
    if (written < 0) {
        return 0;
    }
    return ((size_t)written < out_cap) ? (size_t)written : out_cap - 1;
}

/* Groups `digits` (no sign/prefix) into chunks of 3 from the right,
 * separated by `sep` -- mirrors thousands-grouping on the integer part.
 */
static size_t kqvm_fmt_group3(const char* digits, size_t len, char sep, char* out, size_t out_cap) {
    if (len == 0) {
        return 0;
    }
    size_t first_group = len % 3;
    if (first_group == 0) {
        first_group = 3;
    }
    size_t n = 0;
    size_t i = 0;
    size_t copy0 = first_group < (out_cap - n) ? first_group : (out_cap - n);
    memcpy(out + n, digits, copy0);
    n += copy0;
    i += first_group;
    while (i < len) {
        if (n < out_cap) {
            out[n++] = sep;
        }
        size_t chunk = (len - i < 3) ? (len - i) : 3;
        size_t copy = chunk < (out_cap - n) ? chunk : (out_cap - n);
        memcpy(out + n, digits + i, copy);
        n += copy;
        i += chunk;
    }
    return n;
}

/* Groups only the leading run of decimal digits of `text` (the integer
 * part, before any '.'/'e'/'%') -- the rest of `text` is copied through
 * unchanged.
 */
static size_t kqvm_fmt_group_float(const char* text, size_t len, char sep, char* out, size_t out_cap) {
    size_t int_len = 0;
    while (int_len < len && text[int_len] >= '0' && text[int_len] <= '9') {
        int_len++;
    }
    char grouped_int[160];
    size_t gl = kqvm_fmt_group3(text, int_len, sep, grouped_int, sizeof(grouped_int));
    size_t n = gl < out_cap ? gl : out_cap;
    memcpy(out, grouped_int, n);
    size_t rest_len = len - int_len;
    size_t rcopy = rest_len < (out_cap - n) ? rest_len : (out_cap - n);
    memcpy(out + n, text + int_len, rcopy);
    n += rcopy;
    return n;
}

/* The numeric-type branch (b/B/o/d/x/X/f/F/e/E/g/G/%): builds sign +
 * alternate-form prefix + digit text (grouped if requested), then
 * reuses `kqvm_fmt_apply_width` for width/alignment -- see this file's
 * own top comment for where this differs from a full-grammar
 * formatter.
 */
static size_t kqvm_fmt_format_numeric(kqvm_fmt_kind_t kind, int64_t ival, int big, double fval,
                                      const kqvm_fmt_spec_t* opt, char fmt_type, int uppercase_binary,
                                      const uint8_t* raw, uint32_t raw_len, char* out, size_t out_cap) {
    if (kind == KQVM_FMT_VAL_STR) {
        return kqvm_fmt_apply_width((const char*)raw, raw_len, opt, 0, out, out_cap);
    }

    char sign_ch = 0;
    char prefix[4] = "";
    char digits[300];
    size_t digits_len = 0;

    if (fmt_type == 'b' || fmt_type == 'o' || fmt_type == 'x' || fmt_type == 'X' || fmt_type == 'd') {
        /* A float under an integer type is truncated toward
         * zero, then formatted as that integer. */
        int64_t v = (kind == KQVM_FMT_VAL_FLOAT) ? (int64_t)fval : ival;
        int neg = !big && v < 0;
        uint64_t mag = neg ? (uint64_t)(-(v + 1)) + 1u : (uint64_t)v;
        if (neg) {
            sign_ch = '-';
        } else if (opt->sign == '+') {
            sign_ch = '+';
        } else if (opt->sign == ' ') {
            sign_ch = ' ';
        }

        if (fmt_type == 'b') {
            strcpy(prefix, "0b");
            if (mag == 0) {
                digits[0] = '0';
                digits_len = 1;
            } else {
                char tmp[64];
                int n = 0;
                uint64_t m = mag;
                while (m > 0) {
                    tmp[n++] = (char)('0' + (m & 1));
                    m >>= 1;
                }
                for (int i = 0; i < n; i++) {
                    digits[i] = tmp[n - 1 - i];
                }
                digits_len = (size_t)n;
            }
        } else if (fmt_type == 'o') {
            if (opt->alternate) {
                strcpy(prefix, "0o");
            }
            digits_len = (size_t)snprintf(digits, sizeof(digits), "%llo", (unsigned long long)mag);
        } else if (fmt_type == 'd') {
            digits_len = (size_t)snprintf(digits, sizeof(digits), "%llu", (unsigned long long)mag);
        } else if (fmt_type == 'x') {
            if (opt->alternate) {
                strcpy(prefix, "0x");
            }
            digits_len = (size_t)snprintf(digits, sizeof(digits), "%llx", (unsigned long long)mag);
        } else {
            if (opt->alternate) {
                strcpy(prefix, "0X");
            }
            digits_len = (size_t)snprintf(digits, sizeof(digits), "%llX", (unsigned long long)mag);
        }

        if (opt->grouping != 0 && fmt_type == 'd') {
            char grouped[360];
            size_t gl = kqvm_fmt_group3(digits, digits_len, opt->grouping, grouped, sizeof(grouped));
            memcpy(digits, grouped, gl);
            digits_len = gl;
        }
    } else {
        double v = (kind == KQVM_FMT_VAL_FLOAT) ? fval : big ? (double)(uint64_t)ival : (double)ival;
        int neg = (v < 0) || (v == 0.0 && signbit(v));
        double mag = neg ? -v : v;
        if (neg) {
            sign_ch = '-';
        } else if (opt->sign == '+') {
            sign_ch = '+';
        } else if (opt->sign == ' ') {
            sign_ch = ' ';
        }

        int prec = (opt->precision >= 0) ? opt->precision : 6;
        char fbuf[320];
        switch (fmt_type) {
            case 'f':
            case 'F':
                snprintf(fbuf, sizeof(fbuf), "%.*f", prec, mag);
                break;
            case 'e':
                snprintf(fbuf, sizeof(fbuf), "%.*e", prec, mag);
                break;
            case 'E':
                snprintf(fbuf, sizeof(fbuf), "%.*E", prec, mag);
                break;
            case 'g':
                snprintf(fbuf, sizeof(fbuf), "%.*g", (prec == 0) ? 1 : prec, mag);
                break;
            case 'G':
                snprintf(fbuf, sizeof(fbuf), "%.*G", (prec == 0) ? 1 : prec, mag);
                break;
            case '%':
                snprintf(fbuf, sizeof(fbuf), "%.*f", prec, mag * 100.0);
                break;
            default:
                fbuf[0] = '\0';
                break;
        }
        if (fmt_type == 'F') {
            for (char* c = fbuf; *c != '\0'; c++) {
                *c = (char)toupper((unsigned char)*c);
            }
        }

        digits_len = strlen(fbuf);
        memcpy(digits, fbuf, digits_len + 1);
        if (fmt_type == '%') {
            digits[digits_len++] = '%';
            digits[digits_len] = '\0';
        }

        if (opt->grouping != 0) {
            char grouped[400];
            size_t gl = kqvm_fmt_group_float(digits, digits_len, opt->grouping, grouped, sizeof(grouped));
            memcpy(digits, grouped, gl);
            digits_len = gl;
        }
    }

    if (fmt_type == 'b' && uppercase_binary) {
        strcpy(prefix, "0B");
    }

    char assembled[512];
    size_t apos = 0;
    if (sign_ch != 0) {
        assembled[apos++] = sign_ch;
    }
    size_t plen = strlen(prefix);
    memcpy(assembled + apos, prefix, plen);
    apos += plen;
    size_t dcopy = digits_len < (sizeof(assembled) - apos) ? digits_len : (sizeof(assembled) - apos);
    memcpy(assembled + apos, digits, dcopy);
    apos += dcopy;

    return kqvm_fmt_apply_width(assembled, apos, opt, 1, out, out_cap);
}

/* Top-level dispatch, mirroring StringFormatter.format's own
 * control flow exactly (p -> z/Z -> c -> B-alias -> empty-type default
 * -> s -> numeric -> fallback). `raw`/`raw_len` is the ORIGINAL value
 * text (never truncated, unlike the 127-byte parse-only copy in
 * `kqvm_fmt_parse_value`), so a long `s`-formatted or passed-through
 * value is never corrupted by the numeric-parse cap.
 */
static size_t kqvm_fmt_do_format(const uint8_t* raw, uint32_t raw_len, const char* spec, char* out, size_t out_cap) {
    kqvm_fmt_spec_t opt;
    kqvm_fmt_split_format(spec, &opt);

    int64_t ival = 0;
    double fval = 0.0;
    int big = 0;
    kqvm_fmt_kind_t kind = kqvm_fmt_parse_value(raw, raw_len, &ival, &fval, &big);

    int is_single = (opt.type[0] != '\0' && opt.type[1] == '\0');
    char t = is_single ? opt.type[0] : '\0';

    if (is_single && t == 'p') {
        char text[32];
        size_t tl;
        if (kind == KQVM_FMT_VAL_INT) {
            tl = (size_t)snprintf(text, sizeof(text), "0x%016llX", (unsigned long long)ival);
        } else if (kind == KQVM_FMT_VAL_FLOAT) {
            tl = (size_t)snprintf(text, sizeof(text), "0x%016llX", (unsigned long long)(int64_t)fval);
        } else {
            return kqvm_fmt_apply_width((const char*)raw, raw_len, &opt, 1, out, out_cap);
        }
        return kqvm_fmt_apply_width(text, tl, &opt, 1, out, out_cap);
    }

    if (is_single && (t == 'z' || t == 'Z')) {
        if (kind == KQVM_FMT_VAL_STR) {
            return kqvm_fmt_apply_width((const char*)raw, raw_len, &opt, 1, out, out_cap);
        }
        double v = (kind == KQVM_FMT_VAL_FLOAT) ? fval : big ? (double)(uint64_t)ival : (double)ival;
        char text[64];
        size_t tl;
        if (t == 'z') {
            static const char* const suf[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
            tl = kqvm_fmt_human_size(v, 1024, suf, 6, text, sizeof(text));
        } else {
            static const char* const suf[] = {"B", "KB", "MB", "GB", "TB", "PB"};
            tl = kqvm_fmt_human_size(v, 1000, suf, 6, text, sizeof(text));
        }
        return kqvm_fmt_apply_width(text, tl, &opt, 1, out, out_cap);
    }

    if (is_single && t == 'c') {
        /* The character of a code point, in UTF-8; a
         * number that is not one -- negative, a surrogate, above U+10FFFF --
         * and a text give the first character of the value's text. The low
         * byte of the number was written, whatever the number. */
        char text[4];
        size_t tl = 0;
        int64_t code = -1;
        if (kind == KQVM_FMT_VAL_INT && !big) {
            code = ival;
        } else if (kind == KQVM_FMT_VAL_FLOAT) {
            code = (int64_t)fval;
        }
        if (code >= 0 && code <= 0x10FFFF && !(code >= 0xD800 && code <= 0xDFFF)) {
            if (code < 0x80) {
                text[tl++] = (char)code;
            } else if (code < 0x800) {
                text[tl++] = (char)(0xC0 | (code >> 6));
                text[tl++] = (char)(0x80 | (code & 0x3F));
            } else if (code < 0x10000) {
                text[tl++] = (char)(0xE0 | (code >> 12));
                text[tl++] = (char)(0x80 | ((code >> 6) & 0x3F));
                text[tl++] = (char)(0x80 | (code & 0x3F));
            } else {
                text[tl++] = (char)(0xF0 | (code >> 18));
                text[tl++] = (char)(0x80 | ((code >> 12) & 0x3F));
                text[tl++] = (char)(0x80 | ((code >> 6) & 0x3F));
                text[tl++] = (char)(0x80 | (code & 0x3F));
            }
        } else if (raw_len > 0) {
            /* The first character of the text: its lead byte and continuations. */
            text[tl++] = (char)raw[0];
            while (tl < raw_len && tl < sizeof(text) && (raw[tl] & 0xC0) == 0x80) {
                text[tl] = (char)raw[tl];
                tl++;
            }
        }
        return kqvm_fmt_apply_width(text, tl, &opt, 0, out, out_cap);
    }

    int uppercase_binary = 0;
    if (is_single && t == 'B') {
        t = 'b';
        uppercase_binary = 1;
    }

    if (opt.type[0] == '\0') {
        t = (kind == KQVM_FMT_VAL_STR) ? 's' : (kind == KQVM_FMT_VAL_INT) ? 'd' : 'g';
        is_single = 1;
    }

    if (is_single && t == 's') {
        size_t use_len = raw_len;
        if (opt.precision >= 0) {
            /* The first `precision` characters, not bytes: a cut inside a
             * UTF-8 sequence would write half a character. */
            size_t chars = 0;
            size_t i = 0;
            while (i < raw_len) {
                if (((unsigned char)raw[i] & 0xC0u) != 0x80u) {
                    if (chars == (size_t)opt.precision) {
                        break;
                    }
                    chars++;
                }
                i++;
            }
            use_len = i;
        }
        return kqvm_fmt_apply_width((const char*)raw, use_len, &opt, 0, out, out_cap);
    }

    if (is_single && strchr("bodxXfFeEgG%", (unsigned char)t) != NULL) {
        return kqvm_fmt_format_numeric(kind, ival, big, fval, &opt, t, uppercase_binary, raw, raw_len, out, out_cap);
    }

    return kqvm_fmt_apply_width((const char*)raw, raw_len, &opt, 0, out, out_cap);
}

static int kqvm_native_io_format(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t str_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t fmt_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    if (str_v.tag != KQVM_TYPE_STRING || fmt_v.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t val_len = 0;
    uint32_t spec_len = 0;
    const uint8_t* val_bytes = kqvm_string_bytes(cpu->mem, str_v.as.u64, &val_len);
    const uint8_t* spec_bytes = kqvm_string_bytes(cpu->mem, fmt_v.as.u64, &spec_len);

    uint64_t addr;
    if (spec_bytes == NULL || spec_len == 0) {
        addr = kqvm_cpu_alloc_string_result(cpu, (const char*)val_bytes, val_len);
    } else {
        char spec[64];
        size_t spec_cap = (spec_len < sizeof(spec) - 1) ? spec_len : sizeof(spec) - 1;
        memcpy(spec, spec_bytes, spec_cap);
        spec[spec_cap] = '\0';

        char result[4096];
        size_t result_len = kqvm_fmt_do_format(val_bytes, val_len, spec, result, sizeof(result));
        addr = kqvm_cpu_alloc_string_result(cpu, result, result_len);
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* ---- Redirecting the process's output (koloq-repl --json) ----------------------
 * io.redirect_output(out, err) sends file descriptors 1 and 2 -- whatever writes to them:
 * io.print, io.eprint, a native's own messages -- to two files until io.restore_output, which
 * gives them back. A tool that runs code in its own process (koloq-repl --json) captures that
 * code's output this way: a file, not a pipe, so that a large output cannot block the one
 * thread that both writes and would read it. One redirection at a time, for the process. */
static int g_kqvm_io_saved_out = -1;
static int g_kqvm_io_saved_err = -1;

static int kqvm_io_path_of(kqvm_cpu_t* cpu, kqvm_val_t v, char* out, size_t cap) {
    if (v.tag != KQVM_TYPE_STRING) {
        return 0;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, v.as.u64, &len);
    if (bytes == NULL || len == 0 || len >= cap) {
        return 0;
    }
    memcpy(out, bytes, len);
    out[len] = '\0';
    return 1;
}

static int kqvm_native_io_redirect_output(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t out_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t err_v = kqvm_native_read_stack(cpu, d0, &d1);
    char out_path[4096];
    char err_path[4096];
    int ok = 0;
    pal_mutex_lock(g_kqvm_io_redirect_mutex);
    if (g_kqvm_io_saved_out < 0 && kqvm_io_path_of(cpu, out_v, out_path, sizeof out_path) &&
        kqvm_io_path_of(cpu, err_v, err_path, sizeof err_path)) {
        int out_fd = pal_fd_create(out_path);
        int err_fd = out_fd >= 0 ? pal_fd_create(err_path) : -1;
        if (err_fd >= 0) {
            pal_flush_stdout();
            fflush(stderr);
            int saved_out = pal_fd_dup_private(1);
            int saved_err = pal_fd_dup_private(2);
            if (saved_out >= 0 && saved_err >= 0 && pal_fd_redirect(out_fd, 1) && pal_fd_redirect(err_fd, 2)) {
                g_kqvm_io_saved_out = saved_out;
                g_kqvm_io_saved_err = saved_err;
                ok = 1;
            } else {
                if (saved_out >= 0) { pal_fd_redirect(saved_out, 1); pal_fd_close(saved_out); }
                if (saved_err >= 0) { pal_fd_redirect(saved_err, 2); pal_fd_close(saved_err); }
            }
        }
        if (out_fd >= 0) pal_fd_close(out_fd);
        if (err_fd >= 0) pal_fd_close(err_fd);
    }
    pal_mutex_unlock(g_kqvm_io_redirect_mutex);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(ok));
    return 1;
}

static int kqvm_native_io_restore_output(kqvm_cpu_t* cpu) {
    int ok = 0;
    pal_mutex_lock(g_kqvm_io_redirect_mutex);
    if (g_kqvm_io_saved_out >= 0) {
        pal_flush_stdout();
        fflush(stderr);
        ok = pal_fd_redirect(g_kqvm_io_saved_out, 1) && pal_fd_redirect(g_kqvm_io_saved_err, 2);
        pal_fd_close(g_kqvm_io_saved_out);
        pal_fd_close(g_kqvm_io_saved_err);
        g_kqvm_io_saved_out = -1;
        g_kqvm_io_saved_err = -1;
    }
    pal_mutex_unlock(g_kqvm_io_redirect_mutex);
    kqvm_native_write_stack(cpu, 0, kqvm_val_bool(ok));
    return 1;
}

/* io.original_stdout()'s write: to the standard output as it was before io.redirect_output
 * while the output is redirected -- written at once, not buffered, so that a tool streaming
 * a running entry's captured output (koloq-repl --json) gets it out as it comes; to the standard
 * output otherwise, after what io.print buffered, in order. The lock keeps a restore from
 * closing the saved descriptor under a write of another thread (an actor). */
static int kqvm_native_io_original_write(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t arg = kqvm_native_read_stack(cpu, 0, &d0);
    uint32_t len = 0;
    const uint8_t* bytes = arg.tag == KQVM_TYPE_STRING ? kqvm_string_bytes(cpu->mem, arg.as.u64, &len) : NULL;
    if (bytes == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    int ok = 1;
    pal_mutex_lock(g_kqvm_io_redirect_mutex);
    if (g_kqvm_io_saved_out >= 0) {
        ok = len == 0 || pal_fd_write_all(g_kqvm_io_saved_out, bytes, len);
    } else {
        pal_write_stdout(bytes, len);
        pal_flush_stdout();
    }
    pal_mutex_unlock(g_kqvm_io_redirect_mutex);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(ok));
    return 1;
}

int kqvm_native_dispatch_io(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_IO_PRINT: return kqvm_native_io_write(cpu, 0, 0);
        case KQVM_NATIVE_ID_IO_PRINTLN: return kqvm_native_io_write(cpu, 0, 1);
        case KQVM_NATIVE_ID_IO_READ_LINE: return kqvm_native_io_read_line(cpu);
        case KQVM_NATIVE_ID_IO_FORMAT: return kqvm_native_io_format(cpu);
        case KQVM_NATIVE_ID_IO_EPRINT: return kqvm_native_io_write(cpu, 1, 0);
        case KQVM_NATIVE_ID_IO_EPRINTLN: return kqvm_native_io_write(cpu, 1, 1);
        case KQVM_NATIVE_ID_IO_READ_CHAR: return kqvm_native_io_read_char(cpu);
        case KQVM_NATIVE_ID_IO_FLUSH:
            pal_flush_stdout();
            return 1;
        case KQVM_NATIVE_ID_IO_FILE_OPEN: return kqvm_native_io_file_open(cpu);
        case KQVM_NATIVE_ID_IO_FILE_READ: return kqvm_native_io_file_read(cpu);
        case KQVM_NATIVE_ID_IO_FILE_WRITE: return kqvm_native_io_file_write(cpu);
        case KQVM_NATIVE_ID_IO_FILE_FLUSH: return kqvm_native_io_file_flush(cpu);
        case KQVM_NATIVE_ID_IO_FILE_CLOSE: return kqvm_native_io_file_close(cpu);
        case KQVM_NATIVE_ID_IO_READ_BYTES: return kqvm_native_io_read_bytes(cpu);
        case KQVM_NATIVE_ID_IO_WRITE_BYTES: return kqvm_native_io_write_bytes(cpu);
        case KQVM_NATIVE_ID_IO_FILE_WRITE_BYTES: return kqvm_native_io_file_write_bytes(cpu);
        case KQVM_NATIVE_ID_IO_FILE_READ_BYTES: return kqvm_native_io_file_read_bytes(cpu);
        case KQVM_NATIVE_ID_IO_FILE_READ_AT: return kqvm_native_io_file_read_at(cpu);
        case KQVM_NATIVE_ID_IO_FILE_WRITE_AT: return kqvm_native_io_file_write_at(cpu);
        case KQVM_NATIVE_ID_IO_FILE_SYNC: return kqvm_native_io_file_sync(cpu);
        case KQVM_NATIVE_ID_IO_DIR_SYNC: return kqvm_native_io_dir_sync(cpu);
        case KQVM_NATIVE_ID_IO_STDIN_READ: return kqvm_native_io_stdin_read(cpu);
        case KQVM_NATIVE_ID_IO_REDIRECT_OUTPUT: return kqvm_native_io_redirect_output(cpu);
        case KQVM_NATIVE_ID_IO_RESTORE_OUTPUT: return kqvm_native_io_restore_output(cpu);
        case KQVM_NATIVE_ID_IO_ORIGINAL_WRITE: return kqvm_native_io_original_write(cpu);
        case KQVM_NATIVE_ID_IO_FILE_IS_OPEN: return kqvm_native_io_file_is_open(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_IO */

void kqvm_io_flush_outputs(void) {
    pal_flush_stdout();
    fflush(stderr);
#if KQVM_ENABLE_IO
    if (g_kqvm_io_table_mutex == NULL) {
        return;
    }
    /* The table lock only: g_kqvm_io_file_mutex may be held by an actor waiting in a read of a
     * pipe for as long as nothing comes. Only a stream whose last transfer was a write can hold
     * output (a turn to a read flushes it first): one being read is left alone, its lock is the
     * reader's. */
    pal_mutex_lock(g_kqvm_io_table_mutex);
    for (size_t i = 0; i < g_kqvm_io_file_slot_count; i++) {
        if (g_kqvm_io_file_slots[i] != NULL && g_kqvm_io_file_last[i] == KQVM_IO_WRITE) {
            pal_os_error_clear();
            if (fflush(g_kqvm_io_file_slots[i]) != 0 && g_kqvm_io_file_error[i].kind == PAL_OSERR_NONE) {
                pal_output_lost(pal_os_error_take().code);
            }
        }
    }
    pal_mutex_unlock(g_kqvm_io_table_mutex);
#endif
}
