/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The runtime's strings and casts.
 * Part of the runtime (runtime.c and the rt_*.c beside it); what the parts share is in
 * runtime_internal.h. */
#include "kqvm/cpu.h"
#include "kqvm/profile.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h> /* INT64_MIN, for kqvm_int_binop's own DIV/MOD guard */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/compact.h"
#include "kqvm/debug.h"
#include "kqvm/dynlib.h"
#include "kqvm/native.h"
#include "kqvm/actor_glue.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "runtime_internal.h"

/* ---- String helpers ------------------------------------------------------
 * A STRING register holds a heap address into a STR_VALUE block:
 * [4-byte length][UTF-8 bytes].
 * The block starts with the same uniform object header every heap
 * allocation gets (types.h's kqvm_obj_header_t doc comment), not a
 * string-specific one: only the STR_VALUE payload shape itself
 * (length + bytes) is fixed by the format.
 *
 * STR_SET/STR_COPY are deferred to the memory-allocation family
 * sub-slice: both need a destination string with spare CAPACITY beyond
 * its logical length (ALLOC_STRING_REG_IMM/REG_REG's job, not yet
 * implemented), so there is nothing meaningful to grow into here yet.
 */
const uint8_t* kqvm_string_bytes(kqvm_mem_t* mem, uint64_t str_addr, uint32_t* out_len) {
    /* kqvm_mem_ptr, not a plain `mem->buf + str_addr`: a string constant
     * read via a POOL-tagged immediate (ACTOR_SPAWN_POOL's own poolName,
     * ACTOR_SCHEDULE_TIMER/_ONCE's own name, vm/dev 15.15) is GLOBALS-
     * resident for any REAL compiled program calling one of these from
     * inside an actor's own message handler -- every actor shares the
     * SAME constant pool bytes via kqvm_globals_t (vm/dev 2.6), never a private
     * copy. A bare `mem->buf + str_addr` would silently read that
     * actor's own PRIVATE heap at the SAME low offset instead (garbage)
     * -- kqvm_mem_ptr redirects correctly when `str_addr` is global,
     * and is a pure no-op pass-through (identical to the old direct
     * arithmetic, confirmed against every existing caller/test) whenever
     * it isn't (root's own mem, or any heap-resident STR_VALUE, the
     * overwhelmingly common case already exercised elsewhere).
     */
    /* Address 0 is the null reference (the linker keeps it free of data):
     * a string that was never assigned, which reads as the empty string. */
    if (str_addr == 0) {
        static const uint8_t empty[1] = { 0 };
        *out_len = 0;
        return empty;
    }
    /* A length prefix that would run past the region the string lives in
     * (the shared globals or this arena) is not a string: it reads as the
     * empty one, so a register that holds some other value (bad bytecode)
     * gives an index error, not a read far outside the arena. */
    uint64_t limit = (mem->globals != NULL && str_addr < (uint64_t)mem->globals->total_size)
                         ? (uint64_t)mem->globals->total_size
                         : (uint64_t)mem->size;
    static const uint8_t none[1] = { 0 };
    if (str_addr + 4 > limit) {
        *out_len = 0;
        return none;
    }
    uint8_t* ptr = kqvm_mem_ptr(mem, str_addr);
    memcpy(out_len, ptr, sizeof(*out_len));
    if ((uint64_t)*out_len > limit - str_addr - 4) {
        *out_len = 0;
        return none;
    }
    return ptr + 4;
}

/* UTF-8 sequence length from a lead byte (1-4), or 0 if not a valid
 * lead byte (treated defensively as a single raw byte by callers). */
static int kqvm_utf8_seq_len(uint8_t lead) {
    if ((lead & 0x80) == 0x00) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 0;
}

size_t kqvm_utf8_codepoint_count(const uint8_t* bytes, uint32_t byte_len) {
    size_t count = 0;
    uint32_t i = 0;
    while (i < byte_len) {
        int len = kqvm_utf8_seq_len(bytes[i]);
        if (len == 0 || i + (uint32_t)len > byte_len) {
            len = 1;
        }
        i += (uint32_t)len;
        count++;
    }
    return count;
}

/* Byte offset of the `index`-th codepoint (0-based); byte_len itself
 * (one-past-end) if index == codepoint_count (valid for slice ends);
 * (uint32_t)-1 if index is out of range.
 */
uint32_t kqvm_utf8_byte_offset(const uint8_t* bytes, uint32_t byte_len, size_t index) {
    size_t count = 0;
    uint32_t i = 0;
    while (i < byte_len) {
        if (count == index) {
            return i;
        }
        int len = kqvm_utf8_seq_len(bytes[i]);
        if (len == 0 || i + (uint32_t)len > byte_len) {
            len = 1;
        }
        i += (uint32_t)len;
        count++;
    }
    if (count == index) {
        return i;
    }
    return (uint32_t)-1;
}

/* Current sum of every generation's own collection counter -- see
 * cpu.h's doc comment on str_cache's `gc_epoch` for why this is the
 * invalidation signal for kqvm_cpu_utf8_byte_offset_cached below: any
 * collection at all could have freed-and-recycled the cached address.
 */
static uint64_t kqvm_cpu_gc_epoch(const kqvm_cpu_t* cpu) {
    const kqvm_gc_stats_t* s = &cpu->mem->gc.stats;
    /* compaction_count too: a compaction moves strings, so an address the
     * caches below remember may name another string afterwards. */
    return s->gc_young_count + s->gc_mature_count + s->gc_old_count + s->gc_full_count + s->compaction_count;
}

/* Self-validating cached wrapper around kqvm_utf8_byte_offset -- see
 * cpu.h's own doc comment on str_cache for the full design. `str_addr` is
 * the string's own payload address (stable identity for its whole
 * lifetime, immutability guarantees its bytes never change under it),
 * used purely as a cache key -- never dereferenced here.
 */
/* The byte offset `steps` code points past the code point at byte `from`,
 * counted as kqvm_utf8_byte_offset counts from byte 0 (an invalid lead byte
 * or a truncated sequence is one code point of one byte), or -1 past the
 * end: counting from any boundary that count reached gives its result. */
uint32_t kqvm_utf8_advance(const uint8_t* bytes, uint32_t byte_len, uint32_t from, size_t steps) {
    uint32_t at = from;
    while (steps > 0 && at < byte_len) {
        int len = kqvm_utf8_seq_len(bytes[at]);
        if (len == 0 || at + (uint32_t)len > byte_len) {
            len = 1;
        }
        at += (uint32_t)len;
        steps--;
    }
    return (steps == 0 && at <= byte_len) ? at : (uint32_t)-1;
}

uint32_t kqvm_cpu_utf8_byte_offset_cached(kqvm_cpu_t* cpu, uint64_t str_addr,
                                          const uint8_t* bytes, uint32_t byte_len, size_t index) {
    uint64_t epoch = kqvm_cpu_gc_epoch(cpu);
    unsigned i;
    for (i = 0; i < 8u; i++) {
        if (cpu->str_cache[i].addr != str_addr || cpu->str_cache[i].gc_epoch != epoch) {
            continue;
        }
        if (index < (size_t)cpu->str_cache[i].ascii_end) {
            return (uint32_t)index;                 /* all ASCII up to there: the index is the offset */
        }
        /* Any FORWARD index continues from where this string last stopped,
         * not just index + 1: the fallback rescans from byte 0, so a stride
         * of 2 or a lexer peeking ahead would pay O(index) per access. */
        if (index >= (size_t)cpu->str_cache[i].index) {
            uint32_t off = kqvm_utf8_advance(bytes, byte_len, cpu->str_cache[i].byte_off,
                                            index - (size_t)cpu->str_cache[i].index);
            if (off != (uint32_t)-1) {
                /* an advance from the end of the ASCII prefix that met only ASCII extends it */
                if (cpu->str_cache[i].byte_off == cpu->str_cache[i].ascii_end &&
                    cpu->str_cache[i].index == cpu->str_cache[i].byte_off &&
                    (size_t)(off - cpu->str_cache[i].byte_off) == index - (size_t)cpu->str_cache[i].index) {
                    cpu->str_cache[i].ascii_end = off;
                }
                cpu->str_cache[i].index = (uint32_t)index;
                cpu->str_cache[i].byte_off = off;
                return off;
            }
        } else {
            /* A step back counts from the closest known boundary at or below
             * the index: the last backward accesses, or byte 0. `split`
             * searches forward from a piece's start to its end, then slices
             * back to the start: from byte 0 that would be O(position) per
             * piece, quadratic in all. One anchor is not enough either: a
             * reader that looks back twice (a parser back to the line start,
             * then further) would rescan from byte 0 at every second step back. Every
             * checkpoint is a boundary the count from byte 0 reached, so
             * counting on from it is right whatever the bytes are. The
             * checkpoint counted from moves to the new position (each reader
             * looking back keeps its own); a count from byte 0 replaces the
             * lowest. Replacing the lowest every time evicted the checkpoint
             * of the reader that looks back furthest, which needed it next. */
            unsigned a, best = 4u, low = 0u;
            for (a = 0; a < 4u; a++) {
                if ((size_t)cpu->str_cache[i].anchor_index[a] <= index &&
                    (best == 4u || cpu->str_cache[i].anchor_index[a] > cpu->str_cache[i].anchor_index[best])) {
                    best = a;
                }
                if (cpu->str_cache[i].anchor_index[a] < cpu->str_cache[i].anchor_index[low]) {
                    low = a;
                }
            }
            uint32_t from_index = best == 4u ? 0u : cpu->str_cache[i].anchor_index[best];
            uint32_t from_off = best == 4u ? 0u : cpu->str_cache[i].anchor_off[best];
            uint32_t off = kqvm_utf8_advance(bytes, byte_len, from_off, index - (size_t)from_index);
            if (off != (uint32_t)-1) {
                if (from_index != (uint32_t)index) {
                    unsigned slot = best == 4u ? low : best;
                    cpu->str_cache[i].anchor_index[slot] = (uint32_t)index;
                    cpu->str_cache[i].anchor_off[slot] = off;
                }
                cpu->str_cache[i].index = (uint32_t)index;
                cpu->str_cache[i].byte_off = off;
                return off;
            }
        }
        break; /* found the string but cannot serve it: fall through */
    }

    {
        uint32_t off = kqvm_utf8_byte_offset(bytes, byte_len, index);
        if (off != (uint32_t)-1) {
            /* The entry replaced: this string's own, an empty one, or the one
             * cheapest to rebuild -- the smallest byte offset, the length of
             * the rescan its loss costs. Round-robin would let a handful of short
             * strings evict a long text read deep inside, which would then be
             * rescanned from byte 0 at every access: thousands of markdown
             * reference definitions in a row would be quadratic, the rule
             * slicing a few new strings per definition between two reads of
             * the text. An entry of an earlier
             * GC epoch is free too: it can never be served again, and its large
             * offset would keep it forever -- after seven long texts read one after
             * the other, each dead, they would hold seven slots, and the eighth
             * text would be rescanned from byte 0 at every access (a file read in
             * 6 ms took 180 ms from the eighth read on). */
            unsigned slot = 0;
            for (i = 0; i < 8u; i++) {
                if (cpu->str_cache[i].addr == str_addr || cpu->str_cache[i].addr == 0 ||
                    cpu->str_cache[i].gc_epoch != epoch) {
                    slot = i;
                    break;
                }
                if (cpu->str_cache[i].byte_off < cpu->str_cache[slot].byte_off) {
                    slot = i;
                }
            }
            cpu->str_cache[slot].addr = str_addr;
            cpu->str_cache[slot].index = (uint32_t)index;
            cpu->str_cache[slot].byte_off = off;
            cpu->str_cache[slot].anchor_index[0] = (uint32_t)index;
            cpu->str_cache[slot].anchor_off[0] = off;
            cpu->str_cache[slot].ascii_end = (size_t)off == index ? off : 0u;   /* counted from byte 0: as many bytes as code points */
            for (unsigned a = 1; a < 4u; a++) {
                cpu->str_cache[slot].anchor_index[a] = 0;
                cpu->str_cache[slot].anchor_off[a] = 0;
            }
            cpu->str_cache[slot].gc_epoch = epoch;
        }
        return off;
    }
}

/* Self-validating cached wrapper around kqvm_utf8_codepoint_count -- see
 * cpu.h's own doc comment on len_cache for the full design (a plain
 * memoization, kept in its own entries apart from the sequential-access
 * cache above).
 */
uint32_t kqvm_cpu_utf8_codepoint_count_cached(kqvm_cpu_t* cpu, uint64_t str_addr,
                                              const uint8_t* bytes, uint32_t byte_len) {
    uint64_t epoch = kqvm_cpu_gc_epoch(cpu);
    unsigned i;
    for (i = 0; i < 4u; i++) {
        if (cpu->len_cache[i].addr == str_addr && cpu->len_cache[i].gc_epoch == epoch) {
            return cpu->len_cache[i].value;
        }
    }
    uint32_t count = (uint32_t)kqvm_utf8_codepoint_count(bytes, byte_len);
    /* As in the offset cache: this string's entry, an empty one or one of an
     * earlier GC epoch, or the cheapest to rebuild (the smallest count, the
     * length of its recount). */
    unsigned slot = 0;
    for (i = 0; i < 4u; i++) {
        if (cpu->len_cache[i].addr == str_addr || cpu->len_cache[i].addr == 0 ||
            cpu->len_cache[i].gc_epoch != epoch) {
            slot = i;
            break;
        }
        if (cpu->len_cache[i].value < cpu->len_cache[slot].value) {
            slot = i;
        }
    }
    cpu->len_cache[slot].addr = str_addr;
    cpu->len_cache[slot].value = count;
    cpu->len_cache[slot].gc_epoch = epoch;
    return count;
}

void kqvm_cpu_forget_string_caches(kqvm_cpu_t* cpu, uint64_t str_addr) {
    for (size_t i = 0; i < sizeof cpu->str_cache / sizeof cpu->str_cache[0]; i++) {
        if (cpu->str_cache[i].addr == str_addr) cpu->str_cache[i].addr = 0;
    }
    for (size_t i = 0; i < sizeof cpu->len_cache / sizeof cpu->len_cache[0]; i++) {
        if (cpu->len_cache[i].addr == str_addr) cpu->len_cache[i].addr = 0;
    }
    for (size_t i = 0; i < sizeof cpu->utf8_valid_cache / sizeof cpu->utf8_valid_cache[0]; i++) {
        if (cpu->utf8_valid_cache[i].addr == str_addr) cpu->utf8_valid_cache[i].addr = 0;
    }
}

int kqvm_cpu_utf8_valid_cached(kqvm_cpu_t* cpu, uint64_t str_addr, const uint8_t* bytes, uint32_t byte_len) {
    uint64_t epoch = kqvm_cpu_gc_epoch(cpu);
    for (unsigned i = 0; i < 2u; i++) {
        if (cpu->utf8_valid_cache[i].addr == str_addr && str_addr != 0 &&
            cpu->utf8_valid_cache[i].len == byte_len && cpu->utf8_valid_cache[i].gc_epoch == epoch) {
            return 1;
        }
    }
    if (!kqvm_text_utf8_is_valid(bytes, byte_len)) {
        return 0;
    }
    /* The older entry goes: two texts searched in turn keep both. */
    cpu->utf8_valid_cache[0] = cpu->utf8_valid_cache[1];
    cpu->utf8_valid_cache[1].addr = str_addr;
    cpu->utf8_valid_cache[1].len = byte_len;
    cpu->utf8_valid_cache[1].gc_epoch = epoch;
    return 1;
}

uint32_t kqvm_utf8_decode_at(const uint8_t* bytes, uint32_t byte_len, uint32_t offset, int* out_seq_len) {
    uint8_t lead = bytes[offset];
    int len = kqvm_utf8_seq_len(lead);
    if (len == 0 || offset + (uint32_t)len > byte_len) {
        *out_seq_len = 1;
        return lead;
    }
    uint32_t cp;
    if (len == 1) {
        cp = lead;
    } else {
        cp = (uint32_t)(lead & (0xFF >> (len + 1)));
        for (int k = 1; k < len; k++) {
            cp = (cp << 6) | (uint32_t)(bytes[offset + (uint32_t)k] & 0x3F);
        }
    }
    *out_seq_len = len;
    return cp;
}

/* Encodes one Unicode code point as 1-4 UTF-8 bytes into `out` (caller
 * guarantees >= 4 bytes of room) and returns the byte count -- used by
 * kqvm_cast_value's STRING destination for a CHAR/WCHAR source (see that
 * function's own doc comment). `cp` is not range/surrogate-validated: a
 * CHAR/WCHAR register's own value was itself already produced by a valid
 * cast/literal earlier in a real program, so this encodes it
 * unconditionally rather than re-deriving
 * validation this VM has no other reason to need here.
 */
int kqvm_utf8_encode_codepoint(uint32_t cp, char* out) {
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

/* Forward-declared: defined later in this file (needs kqvm_raise_or_
 * propagate, itself defined further down near THROW_REG), but
 * kqvm_cast_value's own STRING-source branches (below) need to call it
 * on a parse failure. See its own definition for the full doc comment.
 */
int kqvm_cpu_throw_standard_exception_by_name(kqvm_cpu_t* cpu, uint8_t opcode, const char* mangled_name); /* exported: cpu.h */

/* ---- Cast helpers ---------------------------------------------------------
 * Covers the numeric/bool/char primitive cast matrix (KQVM_FUNCTIONAL_
 * SCOPE.md section 2.9): int<->int (saturating clamp, not wrapping),
 * int<->float, int/float<->bool, int<->char/wchar, enum<->int (an
 * enum's OWN source direction retags to plain int32 up front in
 * kqvm_cast_value; int -> enum is its own explicit branch there), and
 * a STRING source to an int/float destination (parsed via `convert`'s
 * own `kqvm_convert_parse_int_core`/`_float_core`, base 10). kqvm_cast_
 * value's own return is a TRI-STATE, not a plain bool: 1 = success
 * (`*out` valid), 0 = genuinely unsupported combination (caller
 * faults), 2 = a STRING source failed to parse and a real, catchable
 * `root.TypeCastException` was already thrown via kqvm_cpu_throw_
 * standard_exception_by_name (caller checks cpu->status: FAULTED if
 * that itself failed to find a handler, otherwise cpu->pc already
 * points at one -- see TARGET(CAST_REG_REG_IMM)'s own doc comment for
 * the full three-way dispatch). A raw STR_VALUE source (as opposed to
 * a STRING-tagged reference to one), and ADDRESS/POOL as a
 * DESTINATION, are still not supported (POOL needs more than this
 * rewrite has built yet) -- kqvm_cast_value returns 0 for those so the
 * caller can fault cleanly instead of silently returning the wrong
 * value.
 */
/* Same-width reinterpretation, the one family of casts that is NOT a numeric
 * conversion: an integer and its unsigned counterpart of the same width. A
 * float and an integer always convert by value (guide 8.2) -- the bits of a
 * float are `math.float32_bits` / `float64_bits`. `cast<int32>(u)` on a u32 whose
 * top bit is set is two's complement, not a clamp -- the guide's
 * "narrowing conversions truncate" (doc/lang/guide/08-conversions.md 8.2):
 * the same bits, read back with the other signedness, in both directions
 * (signed to unsigned and back).
 *
 * Getting this wrong is NOT theoretical: `encoding.binary.read_i32` is
 * `cast<int32>(read_u32(...))`, so a clamp here turns EVERY negative 32-bit
 * value a program decodes from bytes into INT32_MAX (the disassembler then
 * prints `[FP+2147483647]` in place of local names, every negative frame
 * offset it decoded having saturated).
 *
 * Conversions between DIFFERENT widths keep the saturating clamp below,
 * the rule for every other integer conversion.
 *
 * Returns 0 when the pair is not one of these; `out` is then untouched.
 */
static int kqvm_cast_bit_pair(kqvm_val_t src, kqvm_type_id_t dst_type, kqvm_val_t* out) {
    unsigned width = 0;
    switch (src.tag) {
        case KQVM_TYPE_INT8:  if (dst_type != KQVM_TYPE_UINT8)  return 0; width = 8;  break;
        case KQVM_TYPE_UINT8: if (dst_type != KQVM_TYPE_INT8)   return 0; width = 8;  break;
        case KQVM_TYPE_INT16: if (dst_type != KQVM_TYPE_UINT16) return 0; width = 16; break;
        case KQVM_TYPE_UINT16:if (dst_type != KQVM_TYPE_INT16)  return 0; width = 16; break;
        case KQVM_TYPE_INT32: if (dst_type != KQVM_TYPE_UINT32) return 0; width = 32; break;
        case KQVM_TYPE_INT64: if (dst_type != KQVM_TYPE_UINT64) return 0; width = 64; break;
        case KQVM_TYPE_UINT32: if (dst_type != KQVM_TYPE_INT32)  return 0; width = 32; break;
        case KQVM_TYPE_UINT64: if (dst_type != KQVM_TYPE_INT64)  return 0; width = 64; break;
        default:
            return 0;
    }

    /* Integer <-> integer of the same width: keep the bits, retag. */
    uint64_t mask = (width == 64) ? ~(uint64_t)0 : (((uint64_t)1 << width) - 1u);
    uint64_t bits = src.as.u64 & mask;
    out->tag = dst_type;
    if (kqvm_type_is_signed_int(dst_type)) {
        uint64_t sign_bit = (uint64_t)1 << (width - 1);
        out->as.i64 = (bits & sign_bit) ? (int64_t)(bits | ~mask) : (int64_t)bits;
    } else {
        out->as.u64 = bits;
    }
    return 1;
}

static kqvm_val_t kqvm_cast_int_to_int(kqvm_val_t src, kqvm_type_id_t dst_type) {
    kqvm_val_t result;
    result.tag = dst_type;
    size_t dst_size = kqvm_primitive_size(dst_type);

    if (kqvm_type_is_signed_int(dst_type)) {
        int64_t dst_min, dst_max;
        switch (dst_size) {
            case 1: dst_min = INT8_MIN;  dst_max = INT8_MAX;  break;
            case 2: dst_min = INT16_MIN; dst_max = INT16_MAX; break;
            case 4: dst_min = INT32_MIN; dst_max = INT32_MAX; break;
            default: dst_min = INT64_MIN; dst_max = INT64_MAX; break;
        }
        int64_t v;
        if (kqvm_type_is_unsigned_int(src.tag)) {
            v = (src.as.u64 > (uint64_t)INT64_MAX) ? INT64_MAX : (int64_t)src.as.u64;
        } else {
            v = src.as.i64;
        }
        if (v < dst_min) v = dst_min;
        if (v > dst_max) v = dst_max;
        result.as.i64 = v;
    } else {
        uint64_t dst_max;
        switch (dst_size) {
            case 1: dst_max = UINT8_MAX;  break;
            case 2: dst_max = UINT16_MAX; break;
            case 4: dst_max = UINT32_MAX; break;
            default: dst_max = UINT64_MAX; break;
        }
        uint64_t v;
        if (kqvm_type_is_unsigned_int(src.tag)) {
            v = src.as.u64;
        } else {
            v = (src.as.i64 < 0) ? 0 : (uint64_t)src.as.i64;
        }
        if (v > dst_max) v = dst_max;
        result.as.u64 = v;
    }
    return result;
}

static kqvm_val_t kqvm_cast_to_float(kqvm_val_t src, kqvm_type_id_t dst_type) {
    double v;
    if (kqvm_type_is_float(src.tag)) {
        v = (src.tag == KQVM_TYPE_FLOAT32) ? (double)src.as.f32 : src.as.f64;
    } else if (kqvm_type_is_signed_int(src.tag)) {
        v = (double)src.as.i64;
    } else if (kqvm_type_is_unsigned_int(src.tag)) {
        v = (double)src.as.u64;
    } else if (src.tag == KQVM_TYPE_BOOL) {
        v = src.as.u64 ? 1.0 : 0.0;
    } else {
        v = (double)src.as.u64; /* CHAR/WCHAR: numeric codepoint value */
    }
    kqvm_val_t result;
    if (dst_type == KQVM_TYPE_FLOAT32) {
        result.tag = KQVM_TYPE_FLOAT32;
        result.as.f32 = (float)v;
    } else {
        result.tag = KQVM_TYPE_FLOAT64;
        result.as.f64 = v;
    }
    return result;
}

/* Truncates toward zero, then saturates into the destination int range
 * (via kqvm_cast_int_to_int) -- not explicitly pinned to a rounding mode
 * by the VM's documented semantics, this is the conventional C
 * choice and should be revisited against a real conformance test.
 */
static kqvm_val_t kqvm_cast_float_to_int(kqvm_val_t src, kqvm_type_id_t dst_type) {
    double v = (src.tag == KQVM_TYPE_FLOAT32) ? (double)src.as.f32 : src.as.f64;
    /* A NaN gives 0 (specification 3.14). It fails every comparison below and
     * reached `(int64_t)v`, which C leaves undefined -- UBSan, vmlang/300. */
    if (v != v) {
        return kqvm_cast_int_to_int(kqvm_val_i64(KQVM_TYPE_INT64, 0), dst_type);
    }
    /* A uint64 holds what int64 cannot: saturating through int64 first gave
     * cast<uint64>(1e19) as 2^63 - 1. 18446744073709551616.0 is 2^64. */
    if (dst_type == KQVM_TYPE_UINT64) {
        uint64_t u;
        if (v <= 0.0) {
            u = 0;
        } else if (v >= 18446744073709551616.0) {
            u = UINT64_MAX;
        } else {
            u = (uint64_t)v;
        }
        return kqvm_val_u64(KQVM_TYPE_UINT64, u);
    }
    int64_t truncated;
    if (v >= (double)INT64_MAX) {
        truncated = INT64_MAX;
    } else if (v <= (double)INT64_MIN) {
        truncated = INT64_MIN;
    } else {
        truncated = (int64_t)v;
    }
    kqvm_val_t as_i64 = kqvm_val_i64(KQVM_TYPE_INT64, truncated);
    return kqvm_cast_int_to_int(as_i64, dst_type);
}

static kqvm_val_t kqvm_cast_to_bool(kqvm_val_t src) {
    kqvm_val_t result;
    result.tag = KQVM_TYPE_BOOL;
    if (kqvm_type_is_float(src.tag)) {
        double v = (src.tag == KQVM_TYPE_FLOAT32) ? (double)src.as.f32 : src.as.f64;
        result.as.u64 = (v != 0.0) ? 1u : 0u;
    } else {
        result.as.u64 = (src.as.u64 != 0) ? 1u : 0u;
    }
    return result;
}

static kqvm_val_t kqvm_cast_bool_to_int(kqvm_val_t src, kqvm_type_id_t dst_type) {
    kqvm_val_t as_i64 = kqvm_val_i64(KQVM_TYPE_INT64, src.as.u64 ? 1 : 0);
    return kqvm_cast_int_to_int(as_i64, dst_type);
}

static kqvm_val_t kqvm_cast_char_like_to_int(kqvm_val_t src, kqvm_type_id_t dst_type) {
    kqvm_val_t as_u64 = kqvm_val_u64(KQVM_TYPE_UINT64, src.as.u64);
    return kqvm_cast_int_to_int(as_u64, dst_type);
}

static kqvm_val_t kqvm_cast_int_to_char_like(kqvm_val_t src, kqvm_type_id_t dst_type) {
    uint64_t v = kqvm_type_is_unsigned_int(src.tag)
                      ? src.as.u64
                      : (src.as.i64 < 0 ? 0u : (uint64_t)src.as.i64);
    kqvm_val_t result;
    result.tag = dst_type;
    result.as.u64 = v & kqvm_type_bit_mask(dst_type);
    return result;
}

static int kqvm_is_char_like(kqvm_type_id_t tag) {
    return tag == KQVM_TYPE_CHAR || tag == KQVM_TYPE_WCHAR;
}

/* Decimal formatting of an integer, byte-identical to snprintf's own
 * "%llu"/"%lld" but without going through the C library's format-string
 * machinery. Worth hand-writing for exactly one reason: `cast<string>`
 * on an integer is NOT a rare conversion in this language -- the compiler
 * routes EVERY map key through it, so a `map<int32, V>`
 * pays one of these per get, put, contains and remove. Profiling the
 * `map` benchmark row found ~12 % of its non-GC time inside
 * __vfprintf/__ultoa/_vsnprintf for that reason alone.
 *
 * Digits are generated least-significant first into a scratch buffer
 * and copied back reversed; `out` needs 21 bytes for the longest
 * result (20 digits of UINT64_MAX, or "-" plus 19 digits of INT64_MIN).
 * INT64_MIN is negated in UNSIGNED arithmetic on purpose: -(-2^63) is
 * not representable as an int64_t and negating it would be undefined.
 */
int kqvm_format_u64(uint64_t v, char* out) {
    char tmp[20];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0);
    for (int i = 0; i < n; i++) {
        out[i] = tmp[n - 1 - i];
    }
    return n;
}

int kqvm_format_i64(int64_t v, char* out) {
    if (v < 0) {
        out[0] = '-';
        return 1 + kqvm_format_u64(~(uint64_t)v + 1u, out + 1);
    }
    return kqvm_format_u64((uint64_t)v, out);
}

/* Shortest decimal string that round-trips back to `v` exactly via
 * `strtod` -- the outcome of a shortest-round-trip algorithm such as
 * David Gay's dtoa, reached by brute-force precision
 * search rather than porting that specific algorithm: try `%.*g` at
 * increasing significant-digit precision (1..17 -- 17 always round-trips
 * any finite double exactly, per IEEE754), stopping at the FIRST that
 * parses back to the exact same bits -- guaranteed to terminate by
 * precision 17 at the latest, so this always succeeds for a finite
 * input. Not fast (up to 17 snprintf+strtod round trips), but never on
 * a hot path -- this exists purely for CAST_REG_REG_IMM's own STRING
 * destination (compiled `.kq` string interpolation needs it). A float
 * always shows at least one fractional digit ("4.0", never
 * "4") -- `%g` strips a bare integer's own trailing ".0", so that's
 * restored explicitly whenever the search's own output has neither a
 * '.' nor an exponent marker already.
 */
/* `single`: `v` is a float32, written as the shortest text that reads back
 * as the same float32 -- `0.1`, not the float64 digits of its value,
 * `0.10000000149011612`. */
static int kqvm_float_reads_back(const char* text, double v, int single) {
    double back = strtod(text, NULL);
    return single ? (float)back == (float)v : back == v;
}

static int kqvm_format_float(double v, int single, char* out, size_t out_cap) {
    if (isnan(v)) {
        return snprintf(out, out_cap, "nan");
    }
    if (isinf(v)) {
        return snprintf(out, out_cap, v < 0 ? "-inf" : "inf");
    }
    if (v == 0.0) {
        return snprintf(out, out_cap, signbit(v) ? "-0.0" : "0.0");
    }

    /* `%.*g`'s OWN choice of fixed-vs-exponential notation is driven by
     * the requested PRECISION (significant-digit count), not the
     * value's own magnitude -- searching increasing precision with `%g`
     * can stop at a LOW precision
     * that happens to round-trip via SCIENTIFIC notation even for a
     * perfectly ordinary value like 10.0 ("1e+01" round-trips at
     * precision 1, so the search would stop there; the `math` module's
     * conformance program `extras.kq` covers it). So the choice of
     * notation is a MAGNITUDE
     * threshold instead, independent of how many digits end up needed:
     * fixed for `1e-4 <= |v| < 1e16`, scientific outside that range --
     * decided FIRST, then the shortest-round-trip search happens within
     * whichever notation was already chosen (`%.*f`'s own precision
     * only ever extends the FRACTIONAL part, so it can never flip to
     * scientific notation on its own the way `%g` can).
     */
    double av = fabs(v);
    if (av >= 1e-4 && av < 1e16) {
        /* The bound is on FRACTIONAL digits, and 17 is the bound on
         * SIGNIFICANT ones: below 1, the zeros between the point and the
         * first significant digit are fractional digits too. 0.017453292
         * 519943295 needs 17 significant digits, so 18 fractional ones;
         * a search giving up at 17 would fall through to the
         * scientific loop below -- printing `1.7453292519943295e-02`
         * instead of `0.017453292519943295`. `av >= 1e-4`
         * allows at most three such leading zeros, so 20 always suffices;
         * the loop stops at the first precision that round-trips, so a
         * higher bound costs nothing for the values that do not need it.
         */
        for (int frac = 0; frac <= 20; frac++) {
            int n = snprintf(out, out_cap, "%.*f", frac, v);
            if (n > 0 && (size_t)n < out_cap && kqvm_float_reads_back(out, v, single)) {
                if (frac == 0 && (size_t)(n + 2) < out_cap) {
                    out[n++] = '.';
                    out[n++] = '0';
                    out[n] = '\0';
                }
                return n;
            }
        }
    }
    for (int prec = 0; prec <= 17; prec++) {
        int n = snprintf(out, out_cap, "%.*e", prec, v);
        if (n > 0 && (size_t)n < out_cap && kqvm_float_reads_back(out, v, single)) {
            return n;
        }
    }
    return snprintf(out, out_cap, "%.17e", v); /* unreachable for a finite double, kept as a defensive fallback */
}

/* Materializes a fresh Koloq STR_VALUE (length-prefixed, never NUL-
 * terminated on its own) on `cpu`'s own heap holding `bytes`/`len`, and
 * returns its address -- the shared allocation shape every other
 * string-producing piece of this codebase already uses (kqvm_syscall_
 * write_string, cpu.c's admin-SYSCALLs section, is the same pattern).
 * Shared by CAST_REG_REG_IMM's own STRING destination (just below) and
 * every native that returns a fresh string (`convert_to_radix`) -- not
 * cast-specific despite where it happens to be defined.
 */
int kqvm_cpu_root_push(kqvm_cpu_t* cpu, uint64_t addr) {
    if (cpu->native_root_count >= KQVM_MAX_NATIVE_ROOTS) {
        return -1;
    }
    cpu->native_roots[cpu->native_root_count] = addr;
    return (int)cpu->native_root_count++;
}

uint64_t kqvm_cpu_root_get(const kqvm_cpu_t* cpu, int slot) {
    return (slot >= 0 && (size_t)slot < cpu->native_root_count) ? cpu->native_roots[slot] : 0;
}

void kqvm_cpu_root_pop(kqvm_cpu_t* cpu, size_t n) {
    cpu->native_root_count = (n >= cpu->native_root_count) ? 0 : cpu->native_root_count - n;
}

uint64_t kqvm_cpu_alloc_string_result(kqvm_cpu_t* cpu, const char* bytes, size_t len) {
    size_t addr = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_STR_VALUE, 4 + len);
    if (addr == 0) {
        return 0; /* heap exhausted: kqvm_cpu_heap_alloc returns 0, and `buf + 0` is the DATA/POOL section at the very front of the arena -- writing there corrupts constants that surface much later as an unrelated fault (see kqvm_array_grow's own comment, which documents this exact failure mode from a real workload) */
    }
    uint32_t len32 = (uint32_t)len;
    memcpy(cpu->mem->buf + addr, &len32, sizeof(len32));
    if (len > 0) {
        memcpy(cpu->mem->buf + addr + 4, bytes, len);
    }
    return (uint64_t)addr;
}


/* The runtime's conversion, for kqvm: a string made of a number or a character, a
 * number read from a string, the conversions the frame-register core does not
 * do itself. 1 with `out` written, 0 for a conversion that does not exist. */
int kqvm_cpu_cast_value(kqvm_cpu_t* cpu, kqvm_val_t src, kqvm_type_id_t dst_type, kqvm_val_t* out) {
    return kqvm_cast_value(cpu, src, dst_type, out);
}

void kqvm_actor_cast_refusal(kqvm_cpu_t* cpu, uint64_t actor_id, kqvm_type_id_t target, char* out, size_t cap) {
    kqvm_type_id_t spawned = 0;
    int known = cpu->actor_registry != NULL && kqvm_actor_class_of(cpu->actor_registry, actor_id, &spawned);
    const kqvm_type_desc_t* sd = known ? kqvm_rtti_get(cpu->rtti, spawned) : NULL;
    const kqvm_type_desc_t* td = kqvm_rtti_get(cpu->rtti, target);
    char sname[128], tname[128];
    kqvm_rtti_display_type(cpu->rtti, sd, sname, sizeof sname);
    kqvm_rtti_display_type(cpu->rtti, td, tname, sizeof tname);
    if (!known) {
        snprintf(out, cap, "cast: no actor to cast to %s", tname);
    } else if (td != NULL && td->is_interface) {
        snprintf(out, cap, "cast: the actor's class, %s, does not implement %s", sname, tname);
    } else {
        snprintf(out, cap, "cast: the actor's class is %s, not %s", sname, tname);
    }
}

int kqvm_actor_cast_unchecked(kqvm_cpu_t* cpu, uint64_t actor_id) {
    return (actor_id & KQVM_ACTOR_REMOTE_BIT) != 0 && cpu->actor_registry != NULL &&
           kqvm_actor_proxy_describe(cpu->actor_registry, actor_id, NULL, 0, NULL);
}

int kqvm_cast_value(kqvm_cpu_t* cpu, kqvm_val_t src, kqvm_type_id_t dst_type, kqvm_val_t* out) {
    const kqvm_type_desc_t* src_actor = src.tag >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get(cpu->rtti, src.tag) : NULL;
    if (src.tag == KQVM_TYPE_ACTOR_REF || (src_actor != NULL && src_actor->kind == KQVM_TDK_CLASS && src_actor->is_actor)) {
        /* `cast<Peer>(a)` on an actor reference: the same reference, once the
         * actor is checked to be of that class (or of one that extends it). */
        const kqvm_type_desc_t* dst_desc = kqvm_rtti_get(cpu->rtti, dst_type);
        kqvm_type_id_t spawned;
        if (dst_desc != NULL && dst_desc->kind == KQVM_TDK_CLASS) {
            if (cpu->actor_registry != NULL && kqvm_actor_class_of(cpu->actor_registry, src.as.u64, &spawned)
                && kqvm_rtti_is_from(cpu->rtti, spawned, dst_type)) {
                *out = src;
                return 1;
            }
            if (kqvm_actor_cast_unchecked(cpu, src.as.u64)) {
                *out = src;
                return 1;
            }
            char why[300];
            kqvm_actor_cast_refusal(cpu, src.as.u64, dst_type, why, sizeof why);
            return kqvm_throw_msg(cpu, KQVM_OP_CAST, "koloq_type_cast_exception", why) ? 2 : 0;
        }
    }
    /* An ENUM-tagged source is retagged to plain INT32 here, BEFORE any
     * of the dispatch below -- the single, general fix for casting an
     * enum value REGARDLESS of how it arrived in the register (unlike
     * the narrower MOV_REG_MEM/kqvm_val_decode_scalar_aware retag,
     * which only covers a NAMED-
     * LOCAL load/store; a value coming back from a FUNCTION RETURN --
     * RESV'd reply slot, decoded via kqvm_slot_decode, never touching
     * either of those two opcodes -- reaches CAST still enum-tagged).
     * An enum source casts exactly as its underlying int does, to
     * every numeric destination and to a STRING destination too, as
     * lang.rtti's own basics.kq checks (the enum's underlying int,
     * never its name):
     * `"vis={f.visibility()}"` interpolates a `enum Visibility` value,
     * and its own `.ref` file expects the plain underlying int ("0"),
     * never a symbolic name -- an enum's runtime value IS its
     * underlying int, string interpolation included.
     */
    /* A TYPEDEF-tagged source is the type it names for casting purposes.
     * A value coming back from a FUNCTION RETURN keeps the type id of its
     * RESV'd reply slot -- `fn f() -> MyInt` gives a MyInt-tagged value --
     * and `"{f()}"` would reach the dispatch below with that id and match no
     * branch (`typedef MyInt int8`). Resolved here,
     * before the enum and pointer retags, so that a typedef of either is
     * retagged by them in turn. */
    if (src.tag >= KQVM_USER_TYPE_ID_START) {
        const kqvm_type_desc_t* td = kqvm_rtti_get(cpu->rtti, src.tag);
        if (td != NULL && td->kind == KQVM_TDK_TYPEDEF) {
            src.tag = kqvm_rtti_true_type_id(cpu->rtti, src.tag);
        }
    }
    /* The destination likewise: `cast<MyInt>(a)` names the TYPEDEF, which
     * would match no branch below, one level or several: resolved the
     * same way. */
    if (dst_type >= KQVM_USER_TYPE_ID_START) {
        const kqvm_type_desc_t* td = kqvm_rtti_get(cpu->rtti, dst_type);
        if (td != NULL && td->kind == KQVM_TDK_TYPEDEF) {
            dst_type = kqvm_rtti_true_type_id(cpu->rtti, dst_type);
        }
    }
    if (src.tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_enum(cpu->rtti, src.tag)) {
        /* (range guard: only a user type id can be an enum -- P2 skips the
         * two-call RTTI lookup for the primitive-to-primitive casts that
         * dominate arithmetic code) */
        src.tag = KQVM_TYPE_INT32;
    }
    /* A POINTER-tagged source is a plain address for casting purposes:
     * it casts exactly as an ADDRESS does. Without it, `cast<string>(@p)`
     * would carry the `pointer<int16>` type id into the dispatch below,
     * match no branch
     * and fault (vm/lang/07_pointer). Retagged here, once, for the same
     * reason the enum retag above is here rather than in each branch.
     */
    if (src.tag >= KQVM_USER_TYPE_ID_START) {
        const kqvm_type_desc_t* src_desc = kqvm_rtti_get(cpu->rtti, src.tag);
        if (src_desc != NULL && src_desc->kind == KQVM_TDK_POINTER) {
            src.tag = KQVM_TYPE_ADDRESS;
        }
    }
    /* Integer -> integer, the cast compiled code emits most (widening a
     * loop index, narrowing a result): ids 0-7 are exactly the eight
     * integer types, so this is the same kqvm_cast_int_to_int the generic
     * dispatch below reaches after ruling out float/bool/char/string
     * sources -- reached here in two compares instead. An enum
     * destination (a user id) never matches, so it still takes its own
     * branch below. */
    if (src.tag <= KQVM_TYPE_UINT64 && dst_type <= KQVM_TYPE_UINT64) {
        /* Same-width signed <-> unsigned is a reinterpretation, not a
         * conversion (kqvm_cast_bit_pair). Tested here, inside the integer fast
         * path, rather than before it: this path carries the casts compiled
         * code actually runs, and putting the bit-pair switch in front of it
         * cost 3% on the `loop` benchmark, whose body casts once per
         * iteration. The two sizes come from a table lookup each. */
        if (kqvm_primitive_size(src.tag) == kqvm_primitive_size(dst_type)
            && kqvm_type_is_signed_int(src.tag) != kqvm_type_is_signed_int(dst_type)) {
            kqvm_cast_bit_pair(src, dst_type, out);
            return 1;
        }
        *out = kqvm_cast_int_to_int(src, dst_type);
        return 1;
    }
    /* Int -> enum (`datetime`'s `Date.weekday()` returns a plain int32
     * that the caller `cast<Weekday>`s): no numeric
     * conversion is needed, only the register's type tag changes. An
     * enum's storage IS a plain int32 (rtti.c's own
     * KQVM_TDK_ENUM -> 4u), so this reuses kqvm_cast_int_to_int's own
     * int32 saturation (this whole file's already-established
     * saturating-clamp choice for every OTHER int destination: a value
     * out of int32 range saturates rather than
     * wrapping) and just overrides the tag with the
     * enum's own type id instead of KQVM_TYPE_INT32. Only an int-like
     * source is handled: a float/bool/char/string source has no
     * `-> enum` conversion, and returns 0 (unsupported cast) rather
     * than guessing one. An enum value is produced from its underlying
     * int and nothing else, so an int is the one source this needs
     * to accept.
     */
    if (dst_type >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_enum(cpu->rtti, dst_type)) {
        if (kqvm_val_is_int(src)) {
            kqvm_val_t as_i32 = kqvm_cast_int_to_int(src, KQVM_TYPE_INT32);
            out->tag = dst_type;
            out->as = as_i32.as;
            return 1;
        }
        return 0;
    }
    if (kqvm_type_is_signed_int(dst_type) || kqvm_type_is_unsigned_int(dst_type)) {
        if (kqvm_type_is_float(src.tag)) {
            *out = kqvm_cast_float_to_int(src, dst_type);
        } else if (src.tag == KQVM_TYPE_BOOL) {
            *out = kqvm_cast_bool_to_int(src, dst_type);
        } else if (kqvm_is_char_like(src.tag)) {
            *out = kqvm_cast_char_like_to_int(src, dst_type);
        } else if (kqvm_val_is_int(src)) {
            *out = kqvm_cast_int_to_int(src, dst_type);
        } else if (src.tag == KQVM_TYPE_STRING) {
            /* string -> int, e.g. `cast<int32>(s)` -- found needed by
             * root/errors.kq's own explicit `catch (e:
             * TypeCastException)` test (`cast<int32>("not-a-number")`).
             * Reuses convert's own kqvm_convert_parse_int_core (base 10
             * by default -- no 0x/0b/0o
             * prefix auto-detection when a radix is explicitly given,
             * see kqvm_convert_parse_int_core's own doc comment) rather
             * than a second parser. A failed parse throws a real,
             * catchable `root.TypeCastException` -- see this
             * function's own tri-state return contract below.
             */
            uint32_t len;
            const uint8_t* bytes = kqvm_string_bytes(cpu->mem, src.as.u64, &len);
            int neg;
            uint64_t magnitude;
            if (bytes != NULL && kqvm_convert_parse_int_core(bytes, len, 10, &neg, &magnitude)) {
                /* The number must fit the destination: `cast<int8>("300")`
                 * raises like `cast<int8>("abc")` does, rather than saturate
                 * to 127 as a cast between two integers does. */
                int fits;
                if (kqvm_type_is_signed_int(dst_type)) {
                    unsigned bits = (unsigned)(kqvm_primitive_size(dst_type) * 8u);
                    uint64_t max_pos = ((uint64_t)1 << (bits - 1u)) - 1u;
                    fits = neg ? magnitude <= max_pos + 1u : magnitude <= max_pos;
                } else {
                    unsigned bits = (unsigned)(kqvm_primitive_size(dst_type) * 8u);
                    uint64_t max_u = bits >= 64u ? ~(uint64_t)0 : (((uint64_t)1 << bits) - 1u);
                    fits = (!neg || magnitude == 0) && magnitude <= max_u;
                }
                if (fits) {
                    kqvm_val_t as_i64 = kqvm_val_i64(KQVM_TYPE_INT64, neg ? (int64_t)(0u - magnitude) : (int64_t)magnitude);
                    if (!neg && dst_type == KQVM_TYPE_UINT64) {
                        as_i64 = kqvm_val_u64(KQVM_TYPE_UINT64, magnitude);
                    }
                    *out = kqvm_cast_int_to_int(as_i64, dst_type);
                    return 1;
                }
                return kqvm_throw_msg(cpu, KQVM_OP_CAST, "koloq_type_cast_exception",
                                     "cannot cast '%.*s' to %s: out of range", (int)len, (const char*)bytes,
                                     kqvm_type_name(dst_type))
                           ? 2
                           : 0;
            }
            return kqvm_throw_msg(cpu, KQVM_OP_CAST, "koloq_type_cast_exception",
                                 "cannot cast '%.*s' to an integer type", (int)(bytes != NULL ? len : 0),
                                 bytes != NULL ? (const char*)bytes : "")
                       ? 2
                       : 0;
        } else {
            return 0;
        }
        return 1;
    }
    if (dst_type == KQVM_TYPE_FLOAT32 || dst_type == KQVM_TYPE_FLOAT64) {
        if (kqvm_val_is_int(src) || kqvm_type_is_float(src.tag) ||
            src.tag == KQVM_TYPE_BOOL || kqvm_is_char_like(src.tag)) {
            *out = kqvm_cast_to_float(src, dst_type);
            return 1;
        }
        if (src.tag == KQVM_TYPE_STRING) {
            /* string -> float, e.g. `cast<float64>(s)` -- same rationale
             * and same tri-state contract as the string -> int branch
             * above: a failed parse throws a catchable
             * TypeCastException.
             */
            uint32_t len;
            const uint8_t* bytes = kqvm_string_bytes(cpu->mem, src.as.u64, &len);
            double value;
            if (bytes != NULL && kqvm_convert_parse_float_core(bytes, len, &value)) {
                out->tag = dst_type;
                if (dst_type == KQVM_TYPE_FLOAT32) {
                    out->as.f32 = (float)value;
                } else {
                    out->as.f64 = value;
                }
                return 1;
            }
            return kqvm_throw_msg(cpu, KQVM_OP_CAST, "koloq_type_cast_exception",
                                 "cannot cast '%.*s' to a float type", (int)(bytes != NULL ? len : 0),
                                 bytes != NULL ? (const char*)bytes : "")
                       ? 2
                       : 0;
        }
        return 0;
    }
    if (dst_type == KQVM_TYPE_BOOL) {
        if (kqvm_val_is_int(src) || kqvm_type_is_float(src.tag) || src.tag == KQVM_TYPE_BOOL) {
            *out = kqvm_cast_to_bool(src);
            return 1;
        }
        return 0;
    }
    if (kqvm_is_char_like(dst_type)) {
        if (kqvm_val_is_int(src)) {
            /* An integer that is not a code point -- negative, above
             * U+10FFFF, or a surrogate -- raises: -1 would give the char 0,
             * and the others a char that no string can hold. */
            int64_t cp = kqvm_type_is_unsigned_int(src.tag) && src.as.u64 > 0x10FFFFu ? INT64_MAX : src.as.i64;
            if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                return kqvm_throw_msg(cpu, KQVM_OP_CAST, "koloq_type_cast_exception",
                                     "%lld is not a code point", (long long)cp)
                           ? 2
                           : 0;
            }
        }
        if (kqvm_val_is_int(src) || kqvm_is_char_like(src.tag)) {
            *out = kqvm_cast_int_to_char_like(src, dst_type);
            return 1;
        }
        if (src.tag == KQVM_TYPE_STRING) {
            /* string -> char/wchar: its first code point (guide 8). An
             * empty string has none: a catchable TypeCastException
             * ("cannot cast an empty string to a char type"), not a
             * fault. */
            uint32_t len = 0;
            const uint8_t* bytes = kqvm_string_bytes(cpu->mem, src.as.u64, &len);
            if (bytes != NULL && len > 0) {
                int seq_len = 0;
                uint32_t cp = kqvm_utf8_decode_at(bytes, len, 0, &seq_len);
                *out = kqvm_cast_int_to_char_like(kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)cp), dst_type);
                return 1;
            }
            static const char empty[] = "cannot cast an empty string to a char type";
            return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CAST, "koloq_type_cast_exception",
                                                       empty, sizeof(empty) - 1)
                       ? 2
                       : 0;
        }
        return 0;
    }
    if (dst_type == KQVM_TYPE_STRING) {
        /* Every source kind actually reachable from a real program's own
         * string interpolation ("{expr}") plus explicit `cast<string>`
         * calls -- every numeric type, ADDRESS (formatted as an
         * unsigned integer),
         * BOOL ("true"/"false", never "1"/"0"), and CHAR/WCHAR (UTF-8-
         * encode the code point -- needed by the `text`
         * module's own stdlib source, text.kq, whose surface
         * `char` keyword always compiles to WCHAR, never the 1-byte
         * CHAR; both get the identical treatment here, since either
         * tag may hold a code point). How each kind is formatted is
         * part of every program's observable output, so it must stay
         * byte-stable.
         * A STRING source (cast<string> on a value that's already a
         * string) IS handled too, as its own special case right below,
         * separately from the numeric/BOOL/CHAR sources' shared
         * snprintf-into-a-64-byte-stack-buffer path just under it -- a
         * string's own content can be far longer than 64 bytes, unlike
         * any of those. It re-boxes the SAME content into a
         * FRESH string allocation (a real, independent copy, not
         * merely returning the same address), an identity conversion.
         * Real compiled programs reach it: `collections`'s own
         * `Set<T>`/`OrderedMap<K,V>` and `stdext`'s own `maps.kq` all
         * route every map key through `cast<string>(key)` (the compiler
         * does so for every map key)
         * even when the key's declared type is ALREADY
         * `string` -- a compiler-emitted redundant cast, not a user-
         * written one, but CAST must still handle it. A raw STR_VALUE
         * source (as opposed to this STRING-tagged reference to one)
         * remains unsupported, falling through to the same "not yet
         * supported" fault as POOL/enum destinations below.
         */
        if (src.tag == KQVM_TYPE_STRING) {
            uint32_t byte_len;
            const uint8_t* bytes = kqvm_string_bytes(cpu->mem, src.as.u64, &byte_len);
            uint64_t addr = kqvm_cpu_alloc_string_result(cpu, (const char*)bytes, (size_t)byte_len);
            *out = kqvm_val_address(KQVM_TYPE_STRING, addr);
            return 1;
        }
        char buf[64];
        int len;
        if (kqvm_type_is_signed_int(src.tag)) {
            len = kqvm_format_i64(src.as.i64, buf);
        } else if (kqvm_type_is_unsigned_int(src.tag) || src.tag == KQVM_TYPE_ADDRESS || src.tag == KQVM_TYPE_INTERIOR ||
                   src.tag == KQVM_TYPE_OBJREF) {
            len = kqvm_format_u64(src.as.u64, buf);
        } else if (src.tag == KQVM_TYPE_FLOAT32) {
            len = kqvm_format_float((double)src.as.f32, 1, buf, sizeof(buf));
        } else if (src.tag == KQVM_TYPE_FLOAT64) {
            len = kqvm_format_float(src.as.f64, 0, buf, sizeof(buf));
        } else if (src.tag == KQVM_TYPE_BOOL) {
            len = src.as.u64 ? 4 : 5;
            memcpy(buf, src.as.u64 ? "true" : "false", (size_t)len);
        } else if (src.tag == KQVM_TYPE_CHAR || src.tag == KQVM_TYPE_WCHAR) {
            len = kqvm_utf8_encode_codepoint((uint32_t)src.as.u64, buf);
        } else {
            return 0;
        }
        if (len < 0) {
            return 0;
        }
        uint64_t addr = kqvm_cpu_alloc_string_result(cpu, buf, (size_t)len);
        *out = kqvm_val_address(KQVM_TYPE_STRING, addr);
        return 1;
    }
    /* POOL/ADDRESS(as a destination)/enum destinations: not yet supported. */
    return 0;
}
