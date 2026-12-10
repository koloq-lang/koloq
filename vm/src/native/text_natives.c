/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `text` (12 ids, 0x0701-0x070C): UTF-8 codec, advanced
 * casing, and efficient string construction (`StringBuilder`, `join`,
 * `repeat`). A Koloq STRING's own
 * raw heap bytes already ARE its UTF-8 encoding (this VM never decodes a
 * string into a separate code-point representation), so `encode_utf8`/`decode_utf8` are a plain
 * byte copy plus a validity check, not an actual codec transform.
 *
 * `title_case`/`capitalize`/`swap_case` are the one deliberate, documented
 * narrowing of scope here: no full Unicode case folding; they are
 * ASCII-only (bytes outside 'a'-'z'/'A'-'Z' are
 * left untouched). This is safe against multi-byte UTF-8 (every
 * continuation/lead byte of a multi-byte sequence has its high bit set,
 * outside the ASCII letter ranges, so a non-ASCII character always passes
 * through unmodified rather than being corrupted) and matches
 * `text`'s own real stdlib conformance program
 * (`tests/lang/modules/text/programs/extensions.kq`), which only exercises
 * ASCII casing -- full Unicode case folding needs Unicode data such as
 * the `unicode` module's own tables, not a decision to make piecemeal
 * here.
 *
 * `wrap`/`fill`/`dedent`/`indent`/`shorten` (the usual
 * text-wrapping helpers) and `rune_len`/`len`/`clear` on `StringBuilder` need NO
 * native at all -- the real `text.kq` implements them in pure Koloq on top
 * of the primitives here (confirmed by reading text.kq directly: not
 * guessed). `TEXT_JOIN`/`TEXT_REPEAT` (ids `0x0708`/`0x070C`) are ported
 * per the catalog's own documented contract even though `text.kq` itself
 * currently calls neither (its own paragraph-layout code builds strings via
 * `StringBuilder` instead) -- exercised here by direct native-ABI tests,
 * not an end-to-end `.kq` conformance program, since none exists yet for
 * these two ids specifically.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_TEXT
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_TEXT_BYTE_LEN 0x0701u
#define KQVM_NATIVE_ID_TEXT_TITLE_CASE 0x0702u
#define KQVM_NATIVE_ID_TEXT_CAPITALIZE 0x0703u
#define KQVM_NATIVE_ID_TEXT_SWAP_CASE 0x0704u
#define KQVM_NATIVE_ID_TEXT_ENCODE_UTF8 0x0705u
#define KQVM_NATIVE_ID_TEXT_DECODE_UTF8 0x0706u
#define KQVM_NATIVE_ID_TEXT_IS_VALID_UTF8 0x0707u
#define KQVM_NATIVE_ID_TEXT_JOIN 0x0708u
#define KQVM_NATIVE_ID_TEXT_REPEAT 0x070Cu
#define KQVM_NATIVE_ID_TEXT_FIND 0x070Du
#define KQVM_NATIVE_ID_TEXT_TRIM 0x070Eu
#define KQVM_NATIVE_ID_TEXT_BUF_NEW 0x070Fu
#define KQVM_NATIVE_ID_TEXT_BUF_APPEND 0x0710u
#define KQVM_NATIVE_ID_TEXT_BUF_BUILD 0x0711u

/* ---- StringBuilder: its bytes in the heap (0x070F-0x0711) --------------------
 * A builder's bytes are an `array<uint8>` of the VM's heap, held by the
 * StringBuilder object (text.kq): `buf_new` makes it empty, `buf_append` copies
 * a string's bytes onto its end (the array grown as a push grows it), `buf_build`
 * makes a string of them. The collector frees the array with its builder, and
 * an actor's builder lives in the actor's own heap: no lock.
 *
 * Not a slot of a table in C: such a table, shared by every actor behind one
 * mutex, is never told when a builder dies, so it would keep every builder's
 * bytes for the whole run, and the mutex alone costs a measurable share of a
 * program that appends in a loop.
 *
 * Each returns 0, the array untouched, when the heap has no room even after
 * the collections kqvm_array_grow tries: a pure native, called again by CALLN
 * after a full collection (rt_natives.c, kqvm_native_is_pure).
 */
static int kqvm_text_buf_fault(kqvm_cpu_t* cpu) {
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

static int kqvm_native_text_buf_new(kqvm_cpu_t* cpu) {
    kqvm_val_t out;
    if (!kqvm_native_new_byte_array(cpu, NULL, 0, &out)) {
        return 0;
    }
    kqvm_native_write_stack(cpu, 0, out);
    return 1;
}

/* The view of the builder's byte array `buf`: an INDIRECT array of 1-byte
 * elements, or 0. kqvm_array_load resolves the array's type through the RTTI
 * table at each call (three lookups), and this runs once per `append` -- 10 M
 * times in the string compare program, where those lookups are a visible
 * share of the natives' time. The type
 * this CPU last checked in full is kept in the CPU (text_buf_*): a header that
 * stores it is read directly, with the same bounds as kqvm_array_load. */
static int kqvm_text_buf_view(kqvm_cpu_t* cpu, uint64_t buf, kqvm_array_view_t* view) {
    const kqvm_mem_t* mem = cpu->mem;
    uint32_t type_raw = 0;
    if (buf != 0 && buf <= (uint64_t)mem->size && (uint64_t)mem->size - buf >= KQVM_ARR_INLINE_HEADER_SIZE &&
        mem->buf[buf + KQVM_ARR_OFF_LAYOUT] == KQVM_ARR_LAYOUT_INDIRECT) {
        memcpy(&type_raw, mem->buf + buf + KQVM_ARR_OFF_TYPE_ID, sizeof(type_raw));
        if (type_raw != 0 && type_raw == cpu->text_buf_type_raw) {
            memcpy(&view->size, mem->buf + buf + KQVM_ARR_OFF_SIZE, sizeof(view->size));
            memcpy(&view->capacity, mem->buf + buf + KQVM_ARR_OFF_CAPACITY, sizeof(view->capacity));
            memcpy(&view->elements_off, mem->buf + buf + KQVM_ARR_OFF_ELEMENTS_PTR, sizeof(view->elements_off));
            view->array_type = cpu->text_buf_array_type;
            view->element_type = cpu->text_buf_element_type;
            view->elem_size = 1;
            view->is_indirect = 1;
            return view->size <= view->capacity && view->elements_off <= (uint64_t)mem->size &&
                   (uint64_t)view->capacity <= (uint64_t)mem->size - view->elements_off;
        }
    }
    if (!kqvm_array_load(cpu, buf, view) || view->elem_size != 1 || !view->is_indirect) {
        return 0;
    }
    cpu->text_buf_type_raw = type_raw;
    cpu->text_buf_array_type = view->array_type;
    cpu->text_buf_element_type = view->element_type;
    return 1;
}

/* Appends the bytes of the string `s` to the byte array `buf`. Both are values
 * of slots (roots): the growth may collect, never compact (kqvm_array_grow), so
 * neither moves; the string's bytes are read again after a growth all the same.
 * 1 when appended, 0 on exhaustion (the array untouched) or a fault
 * (cpu->status says which). */
static int kqvm_text_buf_append_to(kqvm_cpu_t* cpu, kqvm_val_t buf, kqvm_val_t s) {
    if (s.tag != KQVM_TYPE_STRING || buf.as.u64 == 0) {
        return kqvm_text_buf_fault(cpu);
    }
    kqvm_array_view_t view;
    if (!kqvm_text_buf_view(cpu, buf.as.u64, &view)) {
        return kqvm_text_buf_fault(cpu);
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, s.as.u64, &len);
    if (len == 0) {
        return 1;
    }
    if ((uint64_t)view.size + len > UINT32_MAX) {
        return kqvm_text_buf_fault(cpu);
    }
    uint32_t want = view.size + len;
    if (view.capacity < want) {
        do {
            if (!kqvm_array_grow(cpu, buf.as.u64, &view)) {
                return 0;
            }
        } while (view.capacity < want);
        bytes = kqvm_string_bytes(cpu->mem, s.as.u64, &len);
    }
    uint8_t* dest = kqvm_obj_at(cpu->mem, view.elements_off + view.size);
    if (len == 1) {
        *dest = *bytes;
    } else {
        memcpy(dest, bytes, len);
    }
    memcpy(cpu->mem->buf + buf.as.u64 + KQVM_ARR_OFF_SIZE, &want, sizeof want);
    return 1;
}

/* StringBuilder.append's direct path: the array and the string
 * read from the VM's slots, no native stack laid out (the string compare program
 * appends 10 M times). */
int kqvm_text_buf_append_values(kqvm_cpu_t* cpu, kqvm_val_t buf_v, kqvm_val_t s) {
    return kqvm_text_buf_append_to(cpu, buf_v, s);
}

/* (buf: array<uint8>, s: string) -> void -- no RESV_IMM at the call site (see
 * io_natives.c's own doc comment for why a void-returning native gets none).
 */
static int kqvm_native_text_buf_append(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t buf_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t s = kqvm_native_read_stack(cpu, d0, &d1);
    return kqvm_text_buf_append_to(cpu, buf_v, s);
}

/* Non-destructive: a string of the bytes so far; the builder can keep growing
 * and be built again. */
static int kqvm_native_text_buf_build(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t buf_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_array_view_t view;
    if (buf_v.as.u64 == 0 || !kqvm_array_load(cpu, buf_v.as.u64, &view) || view.elem_size != 1) {
        return kqvm_text_buf_fault(cpu);
    }
    /* the allocation may collect, never move: the array's bytes stay where they are */
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, (const char*)(kqvm_obj_at(cpu->mem, view.elements_off)), view.size);
    if (addr == 0) {
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* ---- casing / measurement --------------------------------------------- */

static int kqvm_text_is_ascii_space(uint8_t b) {
    return b == ' ' || (b >= 9 && b <= 13); /* space, \t \n \v \f \r -- matches text.kq's own __is_ws */
}

static uint8_t kqvm_text_ascii_upper(uint8_t b) {
    return (b >= 'a' && b <= 'z') ? (uint8_t)(b - 'a' + 'A') : b;
}

static uint8_t kqvm_text_ascii_lower(uint8_t b) {
    return (b >= 'A' && b <= 'Z') ? (uint8_t)(b - 'A' + 'a') : b;
}

static uint8_t kqvm_text_ascii_swap(uint8_t b) {
    if (b >= 'a' && b <= 'z') return (uint8_t)(b - 'a' + 'A');
    if (b >= 'A' && b <= 'Z') return (uint8_t)(b - 'A' + 'a');
    return b;
}

/* Shared STRING-argument reader -- mirrors io_natives.c's/convert_natives.c's
 * own established "fault on a non-STRING argument" convention.
 */
static int kqvm_native_text_read_string(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_delta,
                                        const uint8_t** out_bytes, uint32_t* out_len) {
    kqvm_val_t arg = kqvm_native_read_stack(cpu, sp_delta, out_delta);
    if (arg.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    *out_bytes = kqvm_string_bytes(cpu->mem, arg.as.u64, out_len);
    return 1;
}

static int kqvm_native_text_byte_len(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_text_read_string(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    (void)bytes;
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, (int64_t)len));
    return 1;
}

/* Scratch buffer for the three ASCII case mappers below: one byte out per
 * byte in, freed by the caller once the result string is built. Not a VLA
 * (`uint8_t out[len]`): MSVC has no VLAs, and a string-sized
 * VLA could overflow the C stack on POSIX too. NULL when out of memory, after
 * reporting it the way a failed heap allocation is reported (the call is then
 * retried after a compaction, or the program stops loudly) -- never a
 * silently empty result. */
static uint8_t* kqvm_text_case_buffer(kqvm_cpu_t* cpu, uint32_t len) {
    uint8_t* out = (uint8_t*)malloc(len > 0 ? len : 1);
    if (out == NULL) {
        kqvm_cpu_signal_heap_exhausted(cpu);
    }
    return out;
}

static int kqvm_native_text_title_case(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_text_read_string(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    uint8_t* out = kqvm_text_case_buffer(cpu, len);
    if (out == NULL) {
        return 1;
    }
    int at_word_start = 1;
    for (uint32_t i = 0; i < len; i++) {
        uint8_t b = bytes[i];
        if (kqvm_text_is_ascii_space(b)) {
            out[i] = b;
            at_word_start = 1;
        } else {
            out[i] = at_word_start ? kqvm_text_ascii_upper(b) : kqvm_text_ascii_lower(b);
            at_word_start = 0;
        }
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, (const char*)out, len);
    free(out);
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

static int kqvm_native_text_capitalize(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_text_read_string(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    uint8_t* out = kqvm_text_case_buffer(cpu, len);
    if (out == NULL) {
        return 1;
    }
    for (uint32_t i = 0; i < len; i++) {
        out[i] = (i == 0) ? kqvm_text_ascii_upper(bytes[i]) : kqvm_text_ascii_lower(bytes[i]);
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, (const char*)out, len);
    free(out);
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

static int kqvm_native_text_swap_case(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_text_read_string(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    uint8_t* out = kqvm_text_case_buffer(cpu, len);
    if (out == NULL) {
        return 1;
    }
    for (uint32_t i = 0; i < len; i++) {
        out[i] = kqvm_text_ascii_swap(bytes[i]);
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, (const char*)out, len);
    free(out);
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

#endif /* KQVM_ENABLE_TEXT */

/* The validator below is the core's too (runtime.c, regex): built with the module off
 * too, since the core calls it whatever the build. */
/* ---- UTF-8 codec -------------------------------------------------------
 * A Koloq STRING's own raw bytes already ARE UTF-8 -- see this file's own
 * top-of-file doc comment. `encode_utf8` is therefore a plain copy into a
 * fresh array<uint8>; `decode_utf8` is a validity check plus a plain copy
 * into a fresh STRING. Only the validator below does real UTF-8 work: a
 * strict, RFC 3629-conformant check (rejects overlong encodings,
 * surrogate code points, and out-of-range code points), unlike this
 * file's more lenient kqvm_utf8_seq_len sibling in rt_values.c (used for
 * string-indexing, which must keep advancing even through malformed
 * input rather than reject it outright).
 */
int kqvm_text_utf8_is_valid(const uint8_t* bytes, uint32_t len) {
    uint32_t i = 0;
    while (i < len) {
        uint8_t b0 = bytes[i];
        uint32_t need, min_cp, cp;
        if (b0 < 0x80u) {
            i += 1;
            continue;
        }
        if ((b0 & 0xE0u) == 0xC0u) {
            need = 1;
            min_cp = 0x80u;
            cp = b0 & 0x1Fu;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            need = 2;
            min_cp = 0x800u;
            cp = b0 & 0x0Fu;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            need = 3;
            min_cp = 0x10000u;
            cp = b0 & 0x07u;
        } else {
            return 0; /* a stray continuation byte, or 0xF8-0xFF (never valid UTF-8) */
        }
        if (i + 1 + need > len) {
            return 0; /* truncated at the end of the buffer */
        }
        for (uint32_t k = 1; k <= need; k++) {
            uint8_t bk = bytes[i + k];
            if ((bk & 0xC0u) != 0x80u) {
                return 0;
            }
            cp = (cp << 6) | (uint32_t)(bk & 0x3Fu);
        }
        if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return 0; /* overlong encoding, out of Unicode range, or a surrogate */
        }
        i += 1 + need;
    }
    return 1;
}

#if KQVM_ENABLE_TEXT

static int kqvm_native_text_encode_utf8(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_text_read_string(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }

    kqvm_type_id_t array_type;
    if (!kqvm_find_dynamic_array_type(cpu->rtti, KQVM_TYPE_UINT8, &array_type)) {
        /* A graceful degrade: the type is
         * guaranteed to exist in any program that uses string.encode_utf8,
         * so this is a defensive fallback, not the
         * expected path for a real caller.
         */
        kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }
    kqvm_val_t arr_val;
    if (!kqvm_array_create(cpu, array_type, len, len, 1, &arr_val)) {
        /* out of heap: failed, so the caller collects and calls again (a pure native) -- the
         * array of a failed creation was returned as the result, and an empty hex alphabet
         * made `abc[high]` throw in the compiler run on kqvm */
        return 0;
    }
    kqvm_array_view_t view;
    kqvm_array_load(cpu, arr_val.as.u64, &view);
    if (len > 0) {
        memcpy(kqvm_obj_at(cpu->mem, view.elements_off), bytes, len);
    }
    kqvm_native_write_stack(cpu, d0, arr_val);
    return 1;
}

/* (bytes: array<uint8,0>) -> (bytes, delta) -- a null array ref (address 0,
 * an empty `[]` literal or default value) reads as zero elements, matching
 * `_read_byte_array`'s own "empty for a null ref" contract.
 */
static int kqvm_native_text_read_uint8_array(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_delta,
                                             const uint8_t** out_bytes, uint32_t* out_len) {
    kqvm_val_t arr_v = kqvm_native_read_stack(cpu, sp_delta, out_delta);
    if (arr_v.as.u64 == 0) {
        *out_bytes = NULL;
        *out_len = 0;
        return 1;
    }
    kqvm_array_view_t view;
    if (!kqvm_array_load(cpu, arr_v.as.u64, &view)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    *out_bytes = kqvm_obj_at(cpu->mem, view.elements_off);
    *out_len = view.size;
    return 1;
}

static int kqvm_native_text_decode_utf8(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_text_read_uint8_array(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    uint64_t addr = kqvm_text_utf8_is_valid(bytes, len) ? kqvm_cpu_alloc_string_result(cpu, (const char*)bytes, len)
                                                         : kqvm_cpu_alloc_string_result(cpu, "", 0);
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

static int kqvm_native_text_is_valid_utf8(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_text_read_uint8_array(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(kqvm_text_utf8_is_valid(bytes, len)));
    return 1;
}

/* ---- join / repeat ------------------------------------------------------
 * Both exist to avoid the O(total^2) copying of accumulating with `+`
 * (STR_CAT) in a loop: one size pass, one allocation, one copy pass.
 */

static int kqvm_native_text_join(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t arr_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t sep_v = kqvm_native_read_stack(cpu, d0, &d1);
    if (sep_v.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t sep_len;
    const uint8_t* sep_bytes = kqvm_string_bytes(cpu->mem, sep_v.as.u64, &sep_len);
    size_t delta = d0 + d1;

    if (arr_v.as.u64 == 0) {
        uint64_t addr = kqvm_cpu_alloc_string_result(cpu, "", 0);
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
        return 1;
    }
    kqvm_array_view_t view;
    if (!kqvm_array_load(cpu, arr_v.as.u64, &view)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }

    size_t total = 0;
    for (uint32_t i = 0; i < view.size; i++) {
        uint64_t str_addr;
        memcpy(&str_addr, kqvm_obj_at(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size), sizeof(str_addr));
        if (str_addr != 0) {
            uint32_t part_len;
            kqvm_string_bytes(cpu->mem, str_addr, &part_len);
            total += part_len;
        }
        if (i + 1 < view.size) {
            total += sep_len;
        }
    }

    char* out = (char*)malloc(total > 0 ? total : 1);
    size_t pos = 0;
    for (uint32_t i = 0; i < view.size; i++) {
        uint64_t str_addr;
        memcpy(&str_addr, kqvm_obj_at(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size), sizeof(str_addr));
        if (str_addr != 0) {
            uint32_t part_len;
            const uint8_t* part_bytes = kqvm_string_bytes(cpu->mem, str_addr, &part_len);
            memcpy(out + pos, part_bytes, part_len);
            pos += part_len;
        }
        if (i + 1 < view.size && sep_len > 0) {
            memcpy(out + pos, sep_bytes, sep_len);
            pos += sep_len;
        }
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, out, pos);
    free(out);
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

static int kqvm_native_text_repeat(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_text_read_string(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    kqvm_val_t n_v = kqvm_native_read_stack(cpu, d0, &d1);
    int64_t n = n_v.as.i64;
    size_t delta = d0 + d1;

    if (n <= 0 || len == 0) {
        uint64_t addr = kqvm_cpu_alloc_string_result(cpu, "", 0);
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
        return 1;
    }
    size_t total = (size_t)len * (size_t)n;
    char* out = (char*)malloc(total);
    for (int64_t i = 0; i < n; i++) {
        memcpy(out + (size_t)i * len, bytes, len);
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, out, total);
    free(out);
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* __text_find(s, v, start, end) -> int32: the first index, in code points, of
 * `v` in s[start, end), or -1. The semantics of the KQA routine it replaces
 * (__koloq_string_find, base/string.kqa): an empty `v` or `s` gives -1, an
 * `end` of 0 or past the length means the length, a negative `start` means 0,
 * a `start` at or past the length or the end gives -1. Comparing code point
 * by code point through str_get, in the interpreter, cost 21 % of the
 * instructions of koloq-doc on a module and 12.8 % of kqc's. Comparing
 * bytes is the same thing on valid UTF-8: a match starts on the lead byte of
 * `v`, which a continuation byte never equals.
 *
 * Positions are code points counted as the string opcodes count them, and
 * cost the distance moved, not the position (converting `start`, and
 * counting the result, from byte 0 would make a loop of find(v, start)
 * over a long text quadratic, as a line table over a big file does).
 * `start` goes through the CPU's string cache, and the result is
 * counted from `start`. An `end` at or past the length (`split` passes it) is
 * the last byte, from the cached length; only a shorter window is walked,
 * from `start`: walking to the length cost the rest of the string at every
 * call. */
static int kqvm_native_text_find(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3;
    const uint8_t* s;
    const uint8_t* v;
    uint32_t slen, vlen;
    uint64_t s_addr = kqvm_native_read_stack(cpu, 0, &d0).as.u64;
    if (!kqvm_native_text_read_string(cpu, 0, &d0, &s, &slen) ||
        !kqvm_native_text_read_string(cpu, d0, &d1, &v, &vlen)) {
        return 0;
    }
    int64_t start = kqvm_native_read_stack(cpu, d0 + d1, &d2).as.i64;
    int64_t end = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3).as.i64;
    size_t delta = d0 + d1 + d2 + d3;
    int64_t found = -1;
    if (vlen > 0 && slen > 0) {
        if (start < 0) {
            start = 0;
        }
        uint32_t b_start = kqvm_cpu_utf8_byte_offset_cached(cpu, s_addr, s, slen, (size_t)start);
        uint32_t b_end = slen;
        if (b_start == (uint32_t)-1) {
            b_start = slen;
        } else if (end != 0 && end < (int64_t)kqvm_cpu_utf8_codepoint_count_cached(cpu, s_addr, s, slen)) {
            b_end = end <= start ? b_start : kqvm_utf8_advance(s, slen, b_start, (size_t)(end - start));
            if (b_end == (uint32_t)-1) {
                b_end = slen;
            }
        }
        if (b_start < slen && b_start < b_end && vlen <= b_end - b_start) {
            const uint8_t* p = s + b_start;
            const uint8_t* last = s + b_end - vlen;
            while (p <= last) {
                const uint8_t* hit = (const uint8_t*)memchr(p, v[0], (size_t)(last - p) + 1);
                if (hit == NULL) {
                    break;
                }
                if (memcmp(hit, v, vlen) == 0) {
                    found = start + (int64_t)kqvm_utf8_codepoint_count(s + b_start, (uint32_t)(hit - s) - b_start);
                    break;
                }
                p = hit + 1;
            }
        }
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, found));
    return 1;
}

/* The blanks of the KQA routines __text_trim replaces: space, tab, LF, CR --
 * not \v and \f, which kqvm_text_is_ascii_space also takes. */
static int kqvm_text_is_trim_blank(uint8_t b) {
    return b == ' ' || b == '\t' || b == '\n' || b == '\r';
}

/* __text_trim(s, mode) -> string: `s` without its leading (mode 0 or 1) and
 * trailing (mode 0 or 2) blanks, always a new string -- the KQA routines it
 * replaces (__koloq_string_trim, _ltrim, _rtrim, base/string.kqa) answer a
 * slice, or "" when nothing is left. Walking code points through str_get
 * in the interpreter, from the right too, each read locating its byte again,
 * cost 16.8 % of the instructions of kqa. Walking bytes is the same
 * thing on valid UTF-8: a continuation byte is never one of the four blanks.
 * The kept bytes are copied out before the result is allocated, which may
 * move `s`. */
static int kqvm_native_text_trim(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_text_read_string(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    int64_t mode = kqvm_native_read_stack(cpu, d0, &d1).as.i64;
    size_t delta = d0 + d1;
    uint32_t start = 0;
    uint32_t end = len;
    if (mode != 2) {
        while (start < end && kqvm_text_is_trim_blank(bytes[start])) {
            start++;
        }
    }
    if (mode != 1) {
        while (end > start && kqvm_text_is_trim_blank(bytes[end - 1])) {
            end--;
        }
    }
    uint32_t n = end - start;
    char* out = (char*)malloc(n > 0 ? n : 1);
    if (out == NULL) {
        kqvm_cpu_signal_heap_exhausted(cpu);
        return 1;
    }
    memcpy(out, bytes + start, n);
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, out, n);
    free(out);
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

int kqvm_native_dispatch_text(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_TEXT_BYTE_LEN: return kqvm_native_text_byte_len(cpu);
        case KQVM_NATIVE_ID_TEXT_TITLE_CASE: return kqvm_native_text_title_case(cpu);
        case KQVM_NATIVE_ID_TEXT_CAPITALIZE: return kqvm_native_text_capitalize(cpu);
        case KQVM_NATIVE_ID_TEXT_SWAP_CASE: return kqvm_native_text_swap_case(cpu);
        case KQVM_NATIVE_ID_TEXT_ENCODE_UTF8: return kqvm_native_text_encode_utf8(cpu);
        case KQVM_NATIVE_ID_TEXT_DECODE_UTF8: return kqvm_native_text_decode_utf8(cpu);
        case KQVM_NATIVE_ID_TEXT_IS_VALID_UTF8: return kqvm_native_text_is_valid_utf8(cpu);
        case KQVM_NATIVE_ID_TEXT_JOIN: return kqvm_native_text_join(cpu);
        case KQVM_NATIVE_ID_TEXT_BUF_NEW: return kqvm_native_text_buf_new(cpu);
        case KQVM_NATIVE_ID_TEXT_BUF_APPEND: return kqvm_native_text_buf_append(cpu);
        case KQVM_NATIVE_ID_TEXT_BUF_BUILD: return kqvm_native_text_buf_build(cpu);
        case KQVM_NATIVE_ID_TEXT_REPEAT: return kqvm_native_text_repeat(cpu);
        case KQVM_NATIVE_ID_TEXT_FIND: return kqvm_native_text_find(cpu);
        case KQVM_NATIVE_ID_TEXT_TRIM: return kqvm_native_text_trim(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_TEXT */
