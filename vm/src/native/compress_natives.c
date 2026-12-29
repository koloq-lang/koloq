/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `compress` (12 ids, `0x1401`-`0x140C`; 0x1409-0x140C inflate by pieces): gzip/zlib/
 * raw-DEFLATE one-shot compression, backed by the SYSTEM zlib library
 * (`-lz`) rather than a hand-rolled DEFLATE codec (no pure-Koloq
 * DEFLATE implementation exists anywhere in this whole runtime). `array<uint8,0>` is the binary payload carrier
 * throughout, matching `serialize`'s own byte-array conventions
 * (`kqvm_find_dynamic_array_type`/`kqvm_array_create`/`kqvm_array_load`).
 *
 * Natives never throw a Koloq-visible exception here either: every
 * compress/decompress function returns a sentinel on failure (an empty
 * `array<uint8,0>` for a corrupt/truncated stream; an out-of-range
 * compression level is clamped to 0..9, not an error) and the pure-Koloq
 * wrapper in compress.kq checks the sentinel
 * and throws CompressException itself -- the same convention as
 * `serialize` and `hash`.
 *
 * `COMPRESS_READ_FILE`/`COMPRESS_WRITE_FILE` (0x1407/0x1408) ARE
 * implemented here too, despite being raw binary file I/O rather than
 * in-memory (de)compression: both real conformance programs' own zip/
 * tar sections (`ZipReader.open`/`ZipWriter.close`/`add_file`,
 * `zip_extract_all`, the `TarReader`/`TarWriter` equivalents,
 * compress.kq) call straight through to these two, and skipping them
 * leaves EVERY program-level statement after the first zip/tar call
 * unreachable -- not just the archive-specific output, the whole rest
 * of `main()` including the tar section and the final `done` line, since
 * an unimplemented native FAULTS THE WHOLE VM rather than raising a
 * catchable Koloq exception. Unlike `fs`'s own still-deferred 16 ids
 * (fs_natives.c's own top comment), a one-shot whole-file read/write is
 * just as bounded/synchronous as `fs_mkdir`/`_rmdir` already implemented
 * there -- `read_file` reuses `pal_read_file` (already used elsewhere in
 * this codebase for the loader's own `.kqx` reading); `write_file` is a
 * plain `fopen`/`fwrite`/`fclose`.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_COMPRESS
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include <stdio.h>
#include <string.h>
#include <zlib.h>

#define KQVM_NATIVE_ID_COMPRESS_GZIP 0x1401u
#define KQVM_NATIVE_ID_COMPRESS_GUNZIP 0x1402u
#define KQVM_NATIVE_ID_COMPRESS_DEFLATE 0x1403u
#define KQVM_NATIVE_ID_COMPRESS_INFLATE 0x1404u
#define KQVM_NATIVE_ID_COMPRESS_ZLIB_DEFLATE 0x1405u
#define KQVM_NATIVE_ID_COMPRESS_ZLIB_INFLATE 0x1406u
#define KQVM_NATIVE_ID_COMPRESS_READ_FILE 0x1407u
#define KQVM_NATIVE_ID_COMPRESS_WRITE_FILE 0x1408u
#define KQVM_NATIVE_ID_COMPRESS_INFLATER_NEW 0x1409u
#define KQVM_NATIVE_ID_COMPRESS_INFLATER_INFLATE 0x140Au
#define KQVM_NATIVE_ID_COMPRESS_INFLATER_STATE 0x140Bu
#define KQVM_NATIVE_ID_COMPRESS_INFLATER_FREE 0x140Cu

/* ---- Growable output buffer (same shape as serialize_natives.c's own
 * kqvm_sbuf_t -- not shared across files, each native module stays self-
 * contained by this whole codebase's own established convention).
 */
typedef struct {
    uint8_t* buf;
    size_t len;
    size_t cap;
} kqvm_cbuf_t;

static void kqvm_cbuf_init(kqvm_cbuf_t* b) {
    b->buf = NULL;
    b->len = 0;
    b->cap = 0;
}

static void kqvm_cbuf_free(kqvm_cbuf_t* b) {
    if (b->buf != NULL) {
        pal_free(b->buf);
    }
    b->buf = NULL;
}

static int kqvm_cbuf_append(kqvm_cbuf_t* b, const uint8_t* data, size_t n) {
    if (n == 0) {
        return 1;
    }
    if (b->len + n > b->cap) {
        size_t new_cap = (b->cap > 0) ? b->cap * 2 : 4096;
        while (new_cap < b->len + n) {
            new_cap *= 2;
        }
        uint8_t* nb = (uint8_t*)pal_alloc(new_cap);
        if (nb == NULL) {
            return 0;
        }
        if (b->buf != NULL) {
            memcpy(nb, b->buf, b->len);
            pal_free(b->buf);
        }
        b->buf = nb;
        b->cap = new_cap;
    }
    memcpy(b->buf + b->len, data, n);
    b->len += n;
    return 1;
}

static int kqvm_compress_clamp_level(int64_t level) {
    if (level < 0) {
        return 0;
    }
    if (level > 9) {
        return 9;
    }
    return (int)level;
}

/* One-shot deflate into `out`, with `window_bits` selecting the wire
 * format through zlib's own `windowBits` parameter, the one switch
 * that picks among the three formats:
 * 15 = zlib (RFC 1950, header+Adler-32), -15 = raw DEFLATE
 * (RFC 1951, no header/trailer), 15+16 = gzip (RFC 1952, header+CRC-32).
 * Returns 0 (out left however far it got, caller discards it) on any
 * zlib-level failure -- shouldn't happen for a well-formed input/level,
 * but never assumed -- and -1 when the message ran past its longest
 * (kqvm_native_past_deadline, tested between slices of the input: one call
 * given the whole of a very compressible input would hold the actor).
 */
static int kqvm_compress_deflate_buf(kqvm_cpu_t* cpu, int window_bits, int level, const uint8_t* data, size_t len,
                                    kqvm_cbuf_t* out) {
    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    if (deflateInit2(&strm, level, Z_DEFLATED, window_bits, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return 0;
    }
    const size_t slice = (size_t)1 << 20;
    size_t given = len < slice ? len : slice;
    strm.next_in = (Bytef*)(uintptr_t)data;
    strm.avail_in = (uInt)given;
    uint8_t chunk[8192];
    int ok = 1;
    int ret;
    do {
        if (strm.avail_in == 0 && given < len) {
            if (kqvm_native_past_deadline(cpu)) {
                deflateEnd(&strm);
                return -1;
            }
            size_t next = len - given < slice ? len - given : slice;
            strm.next_in = (Bytef*)(uintptr_t)(data + given);
            strm.avail_in = (uInt)next;
            given += next;
        }
        strm.next_out = chunk;
        strm.avail_out = sizeof(chunk);
        ret = deflate(&strm, given < len ? Z_NO_FLUSH : Z_FINISH);
        if (ret == Z_STREAM_ERROR) {
            ok = 0;
            break;
        }
        size_t have = sizeof(chunk) - strm.avail_out;
        if (have > 0 && !kqvm_cbuf_append(out, chunk, have)) {
            ok = 0;
            break;
        }
    } while (ret != Z_STREAM_END);
    deflateEnd(&strm);
    return ok && ret == Z_STREAM_END;
}

/* One-shot inflate, symmetric window_bits convention to the deflate
 * helper above. Succeeds only if the stream is fully, validly consumed
 * (reaches Z_STREAM_END) -- a corrupt or truncated stream returns 0
 * (an empty result is the failure signal: a truncated stream is as
 * unusable as a corrupt one, so the two are not told apart); -1 when the
 * message ran past its longest (kqvm_native_past_deadline, tested every
 * 128 output chunks: a small input may inflate to a great deal).
 */
static int kqvm_compress_inflate_buf(kqvm_cpu_t* cpu, int window_bits, const uint8_t* data, size_t len,
                                    kqvm_cbuf_t* out) {
    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    if (inflateInit2(&strm, window_bits) != Z_OK) {
        return 0;
    }
    strm.next_in = (Bytef*)(uintptr_t)data;
    strm.avail_in = (uInt)len;
    uint8_t chunk[8192];
    int ok = 1;
    int ret = Z_OK;
    uint32_t turns = 0;
    do {
        if ((++turns & 127u) == 0 && kqvm_native_past_deadline(cpu)) {
            inflateEnd(&strm);
            return -1;
        }
        strm.next_out = chunk;
        strm.avail_out = sizeof(chunk);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret == Z_NEED_DICT || ret == Z_DATA_ERROR || ret == Z_MEM_ERROR || ret == Z_STREAM_ERROR) {
            ok = 0;
            break;
        }
        size_t have = sizeof(chunk) - strm.avail_out;
        if (have > 0 && !kqvm_cbuf_append(out, chunk, have)) {
            ok = 0;
            break;
        }
    } while (ret != Z_STREAM_END && (strm.avail_in > 0 || strm.avail_out == 0));
    int reached_end = (ret == Z_STREAM_END);
    inflateEnd(&strm);
    return ok && reached_end;
}

/* Reads (data: array<uint8,0>, level: int32), returns array<uint8,0> --
 * the shared argument/result shape for all three compress-family
 * natives (gzip/deflate/zlib_deflate).
 */
static int kqvm_native_compress_deflate_family(kqvm_cpu_t* cpu, int window_bits) {
    size_t d0;
    kqvm_val_t data_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t level_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    kqvm_array_view_t view;
    const uint8_t* data = NULL;
    uint32_t len = 0;
    if (kqvm_array_load(cpu, data_v.as.u64, &view)) {
        data = kqvm_mem_ptr(cpu->mem, view.elements_off);
        len = view.size;
    }
    int level = kqvm_compress_clamp_level(level_v.as.i64);

    kqvm_cbuf_t out;
    kqvm_cbuf_init(&out);
    int ok = kqvm_compress_deflate_buf(cpu, window_bits, level, data, len, &out);
    if (ok < 0) {
        kqvm_cbuf_free(&out);
        return 0;   /* past its longest: the actor faulted */
    }

    /* `data` (the argument's elements) is no longer read: the result, in a C
     * buffer, may compact the heap to fit. */
    kqvm_val_t result;
    int created = kqvm_native_new_byte_array(cpu, out.buf, ok ? out.len : 0, &result);
    kqvm_cbuf_free(&out);
    if (!created) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* Reads (data: array<uint8,0>), returns array<uint8,0> -- the shared
 * argument/result shape for all three decompress-family natives
 * (gunzip/inflate/zlib_inflate).
 */
static int kqvm_native_compress_inflate_family(kqvm_cpu_t* cpu, int window_bits) {
    size_t d0;
    kqvm_val_t data_v = kqvm_native_read_stack(cpu, 0, &d0);

    kqvm_array_view_t view;
    const uint8_t* data = NULL;
    uint32_t len = 0;
    if (kqvm_array_load(cpu, data_v.as.u64, &view)) {
        data = kqvm_mem_ptr(cpu->mem, view.elements_off);
        len = view.size;
    }

    kqvm_cbuf_t out;
    kqvm_cbuf_init(&out);
    int ok = len > 0 ? kqvm_compress_inflate_buf(cpu, window_bits, data, len, &out) : 0;
    if (ok < 0) {
        kqvm_cbuf_free(&out);
        return 0;   /* past its longest: the actor faulted */
    }

    /* `data` (the argument's elements) is no longer read: the result, in a C
     * buffer, may compact the heap to fit. */
    kqvm_val_t result;
    int created = kqvm_native_new_byte_array(cpu, out.buf, ok ? out.len : 0, &result);
    kqvm_cbuf_free(&out);
    if (!created) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, result);
    return 1;
}

/* compress_read_file(path: string) -> array<uint8,0> -- the file's raw
 * bytes, or an empty array on any error (missing file, permission, ...).
 */
static int kqvm_native_compress_read_file(kqvm_cpu_t* cpu) {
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
    int ok = have_path && pal_read_file(path, &data, &len);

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

/* compress_write_file(path: string, data: array<uint8,0>) -> bool --
 * whether the write succeeded (overwrites, binary mode).
 */
static int kqvm_native_compress_write_file(kqvm_cpu_t* cpu) {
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
    if (have_path) {
        FILE* f = pal_fopen(path, "wb");
        if (f != NULL) {
            ok = (len == 0) || (fwrite(data, 1, len, f) == len);
            if (fclose(f) != 0) {
                ok = 0;   /* the bytes did not reach the file (a full disk shows here) */
            }
        }
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_bool(ok));
    return 1;
}

/* ---- Inflate by pieces ------------------------------------------------------
 *
 * An inflater is a zlib stream on a handle, as a file is: its input given piece
 * by piece, its output taken at most `max` bytes at a time -- what is left of the
 * input is kept (copied) for the next call, so the memory held is the piece the
 * caller gave plus zlib's window, never the whole output (a gzip bomb of 512 MiB
 * of zeros in 509 KB ran the one-shot natives out of heap). The one-shot natives
 * above do not change.
 *
 * A handle is an integer the collector does not see: the VM has no finalisers,
 * so an inflater is freed by compress_inflater_free (a `close` of the Koloq
 * class, the caller's `finally`), and all of them at exit
 * (kqvm_compress_module_destroy). A freed slot is reused. */

enum {
    KQVM_INFLATER_RUNNING = 0,    /* more output may come (from kept or new input) */
    KQVM_INFLATER_FINISHED = 1,   /* Z_STREAM_END: the stream is whole */
    KQVM_INFLATER_INVALID = -1,   /* not a valid stream for its window bits */
    KQVM_INFLATER_UNKNOWN = -2    /* no such handle (never made, or freed) */
};

typedef struct {
    int in_use;
    int state;
    z_stream strm;
    uint8_t* pending;            /* input given but not consumed yet */
    size_t pending_len;
    size_t pending_off;
} kqvm_inflater_t;

/* One allocation per inflater, never moved: zlib's state points back at its z_stream
 * (inflateStateCheck), so a z_stream copied elsewhere is refused. */
static kqvm_inflater_t** g_kqvm_inflaters = NULL;
static size_t g_kqvm_inflater_count = 0;
static pal_mutex_t* g_kqvm_inflater_mutex = NULL;

void kqvm_compress_module_init(void) {
    if (g_kqvm_inflater_mutex == NULL) {
        g_kqvm_inflater_mutex = pal_mutex_create();
    }
}

static void kqvm_inflater_release(kqvm_inflater_t* z) {
    inflateEnd(&z->strm);
    pal_free(z->pending);
    z->pending = NULL;
    z->pending_len = 0;
    z->pending_off = 0;
    z->in_use = 0;
}

void kqvm_compress_module_destroy(void) {
    for (size_t i = 0; i < g_kqvm_inflater_count; i++) {
        if (g_kqvm_inflaters[i]->in_use) {
            kqvm_inflater_release(g_kqvm_inflaters[i]);
        }
        pal_free(g_kqvm_inflaters[i]);
    }
    pal_free(g_kqvm_inflaters);
    g_kqvm_inflaters = NULL;
    g_kqvm_inflater_count = 0;
    if (g_kqvm_inflater_mutex != NULL) {
        pal_mutex_destroy(g_kqvm_inflater_mutex);
        g_kqvm_inflater_mutex = NULL;
    }
}

/* The table is shared by every actor's worker; a test binary that never ran the
 * module init is single-threaded. */
static void kqvm_inflater_lock(void) {
    if (g_kqvm_inflater_mutex != NULL) {
        pal_mutex_lock(g_kqvm_inflater_mutex);
    }
}

static void kqvm_inflater_unlock(void) {
    if (g_kqvm_inflater_mutex != NULL) {
        pal_mutex_unlock(g_kqvm_inflater_mutex);
    }
}

/* Caller holds the lock. */
static kqvm_inflater_t* kqvm_inflater_get_locked(int64_t handle) {
    if (handle < 1 || (uint64_t)handle > (uint64_t)g_kqvm_inflater_count) {
        return NULL;
    }
    kqvm_inflater_t* z = g_kqvm_inflaters[handle - 1];
    return z->in_use ? z : NULL;
}

/* compress_inflater_new(window_bits: int32) -> int64: a handle (1 and up), -1 on
 * failure. `window_bits` as zlib's: 15 + 16 gzip, 15 zlib, -15 raw deflate (and
 * 15 + 32 to detect gzip or zlib). */
static int kqvm_native_compress_inflater_new(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t bits_v = kqvm_native_read_stack(cpu, 0, &d0);
    int window_bits = (int)bits_v.as.i64;
    int64_t handle = -1;
    kqvm_inflater_lock();
    size_t at = g_kqvm_inflater_count;
    for (size_t i = 0; i < g_kqvm_inflater_count; i++) {
        if (!g_kqvm_inflaters[i]->in_use) {
            at = i;
            break;
        }
    }
    if (at == g_kqvm_inflater_count) {
        kqvm_inflater_t* fresh = (kqvm_inflater_t*)pal_alloc_zeroed(sizeof(kqvm_inflater_t));
        kqvm_inflater_t** grown = (kqvm_inflater_t**)pal_alloc((g_kqvm_inflater_count + 1) * sizeof(kqvm_inflater_t*));
        if (fresh != NULL && grown != NULL) {
            if (g_kqvm_inflater_count > 0) {
                memcpy(grown, g_kqvm_inflaters, g_kqvm_inflater_count * sizeof(kqvm_inflater_t*));
            }
            pal_free(g_kqvm_inflaters);
            g_kqvm_inflaters = grown;
            g_kqvm_inflaters[at] = fresh;
            g_kqvm_inflater_count++;
        } else {
            pal_free(fresh);
            pal_free(grown);
        }
    }
    if (at < g_kqvm_inflater_count) {
        kqvm_inflater_t* z = g_kqvm_inflaters[at];
        memset(z, 0, sizeof(*z));
        if (inflateInit2(&z->strm, window_bits) == Z_OK) {
            z->in_use = 1;
            z->state = KQVM_INFLATER_RUNNING;
            handle = (int64_t)at + 1;
        }
    }
    kqvm_inflater_unlock();
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

/* compress_inflater_inflate(handle: int64, input: array<uint8,0>, max: int32)
 * -> array<uint8,0>: `input` joins what was kept, and at most `max` bytes come out
 * (an empty input drains what is kept). An empty result with the state still
 * RUNNING means the inflater wants more input. Past the end of the stream, or on
 * invalid data, the result is empty and the state says which. */
static int kqvm_native_compress_inflater_inflate(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t input_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;
    size_t max = (max_v.as.i64 > 0) ? (size_t)max_v.as.i64 : 0;

    kqvm_array_view_t view;
    const uint8_t* input = NULL;
    uint32_t input_len = 0;
    if (kqvm_array_load(cpu, input_v.as.u64, &view)) {
        input = kqvm_mem_ptr(cpu->mem, view.elements_off);
        input_len = view.size;
    }

    uint8_t* out = NULL;
    size_t out_len = 0;
    kqvm_inflater_lock();
    kqvm_inflater_t* z = kqvm_inflater_get_locked(handle_v.as.i64);
    if (z != NULL && z->state == KQVM_INFLATER_RUNNING) {
        /* The input is copied: `input` is in the heap, and the result's allocation
         * may compact the heap. What was kept goes first. */
        if (input_len > 0) {
            size_t kept = z->pending_len - z->pending_off;
            uint8_t* joined = (uint8_t*)pal_alloc(kept + input_len);
            if (joined == NULL) {
                z->state = KQVM_INFLATER_INVALID;
            } else {
                if (kept > 0) {
                    memcpy(joined, z->pending + z->pending_off, kept);
                }
                memcpy(joined + kept, input, input_len);
                pal_free(z->pending);
                z->pending = joined;
                z->pending_len = kept + input_len;
                z->pending_off = 0;
            }
        }
        if (z->state == KQVM_INFLATER_RUNNING && max > 0) {
            out = (uint8_t*)pal_alloc(max);
            if (out == NULL) {
                z->state = KQVM_INFLATER_INVALID;
            } else {
                /* `pending` is NULL when nothing is kept: no offset on a NULL pointer, undefined
                 * behaviour that Apple clang 17's UBSan reports */
                z->strm.next_in = z->pending != NULL ? z->pending + z->pending_off : NULL;
                z->strm.avail_in = (uInt)(z->pending_len - z->pending_off);
                z->strm.next_out = out;
                z->strm.avail_out = (uInt)max;
                int ret = inflate(&z->strm, Z_NO_FLUSH);
                out_len = max - z->strm.avail_out;
                z->pending_off = z->pending_len - z->strm.avail_in;
                if (ret == Z_STREAM_END) {
                    z->state = KQVM_INFLATER_FINISHED;
                } else if (ret == Z_NEED_DICT || ret == Z_DATA_ERROR || ret == Z_MEM_ERROR || ret == Z_STREAM_ERROR) {
                    z->state = KQVM_INFLATER_INVALID;
                    out_len = 0;
                }
                /* Z_BUF_ERROR: no progress possible, more input wanted -- RUNNING. */
                if (z->pending_off == z->pending_len) {
                    pal_free(z->pending);
                    z->pending = NULL;
                    z->pending_len = 0;
                    z->pending_off = 0;
                }
            }
        }
    }
    kqvm_inflater_unlock();

    kqvm_val_t result;
    int created = kqvm_native_new_byte_array(cpu, out, out_len, &result);
    pal_free(out);
    if (!created) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* compress_inflater_state(handle: int64) -> int32: 0 running, 1 finished, -1
 * invalid stream, -2 unknown handle. */
static int kqvm_native_compress_inflater_state(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_inflater_lock();
    kqvm_inflater_t* z = kqvm_inflater_get_locked(handle_v.as.i64);
    int state = (z != NULL) ? z->state : KQVM_INFLATER_UNKNOWN;
    kqvm_inflater_unlock();
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, state));
    return 1;
}

/* compress_inflater_free(handle: int64): its zlib stream and kept input released,
 * its slot reused; an unknown handle is a no-op. */
static int kqvm_native_compress_inflater_free(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    (void)d0;
    kqvm_inflater_lock();
    kqvm_inflater_t* z = kqvm_inflater_get_locked(handle_v.as.i64);
    if (z != NULL) {
        kqvm_inflater_release(z);
    }
    kqvm_inflater_unlock();
    return 1;
}

int kqvm_native_dispatch_compress(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_COMPRESS_GZIP: return kqvm_native_compress_deflate_family(cpu, 15 + 16);
        case KQVM_NATIVE_ID_COMPRESS_GUNZIP: return kqvm_native_compress_inflate_family(cpu, 15 + 16);
        case KQVM_NATIVE_ID_COMPRESS_DEFLATE: return kqvm_native_compress_deflate_family(cpu, -15);
        case KQVM_NATIVE_ID_COMPRESS_INFLATE: return kqvm_native_compress_inflate_family(cpu, -15);
        case KQVM_NATIVE_ID_COMPRESS_ZLIB_DEFLATE: return kqvm_native_compress_deflate_family(cpu, 15);
        case KQVM_NATIVE_ID_COMPRESS_ZLIB_INFLATE: return kqvm_native_compress_inflate_family(cpu, 15);
        case KQVM_NATIVE_ID_COMPRESS_READ_FILE: return kqvm_native_compress_read_file(cpu);
        case KQVM_NATIVE_ID_COMPRESS_WRITE_FILE: return kqvm_native_compress_write_file(cpu);
        case KQVM_NATIVE_ID_COMPRESS_INFLATER_NEW: return kqvm_native_compress_inflater_new(cpu);
        case KQVM_NATIVE_ID_COMPRESS_INFLATER_INFLATE: return kqvm_native_compress_inflater_inflate(cpu);
        case KQVM_NATIVE_ID_COMPRESS_INFLATER_STATE: return kqvm_native_compress_inflater_state(cpu);
        case KQVM_NATIVE_ID_COMPRESS_INFLATER_FREE: return kqvm_native_compress_inflater_free(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_COMPRESS */
