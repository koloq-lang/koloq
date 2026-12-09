/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `convert` (8 ids, 0x0601-0x0608): string<->number
 * parsing and radix formatting -- pure computation, no blocking, no
 * module-global state. `can_parse_*`/`parse_*` pairs follow the
 * "never throw from a native; validity is a separate
 * predicate the pure-Koloq `convert` module wraps into a real exception"
 * convention -- a failed
 * parse simply writes 0/0.0/false, never faults (a bad ARGUMENT TYPE,
 * e.g. a non-STRING where a string is expected, is a different,
 * "shouldn't happen" case that DOES fault, matching io_natives.c's own
 * established convention for the same situation).
 *
 * Two deliberate, documented limits (C has no arbitrary-precision
 * integer, and neither is exercised by convert's own
 * stdlib test suite, tests/lang/modules/convert/programs/basics.kq):
 *  1. A magnitude that would overflow uint64_t is treated as an
 *     immediate parse failure here, instead of "parses fine (as a
 *     bignum), then fails a later int64/uint64 range check" -- the two
 *     are behaviorally equivalent for every caller in this file, since a
 *     magnitude that large already exceeds every range this file checks
 *     afterward (both INT64_MAX and UINT64_MAX fit in 64 bits).
 *  2. PEP 515 underscore digit separators (e.g. "1_000") are NOT
 *     supported, for both `parse_int`/`parse_uint` and `parse_float`.
 */
#include "kqvm/native.h"

#include "kqvm/opcode.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_CONVERT_CAN_PARSE_INT 0x0601u
#define KQVM_NATIVE_ID_CONVERT_PARSE_INT 0x0602u
#define KQVM_NATIVE_ID_CONVERT_CAN_PARSE_UINT 0x0603u
#define KQVM_NATIVE_ID_CONVERT_PARSE_UINT 0x0604u
#define KQVM_NATIVE_ID_CONVERT_CAN_PARSE_FLOAT 0x0605u
#define KQVM_NATIVE_ID_CONVERT_PARSE_FLOAT 0x0606u
#define KQVM_NATIVE_ID_CONVERT_TO_RADIX 0x0607u
#define KQVM_NATIVE_ID_CONVERT_PARSE_BOOL 0x0608u


#define KQVM_CONVERT_INT64_MIN_MAGNITUDE 9223372036854775808ULL

/* CORE, not module: the CPU's own string-to-float CAST calls
 * kqvm_convert_parse_float_core (cpu.c), so it and its one helper live OUTSIDE
 * the KQVM_ENABLE_CONVERT guard. They happen to live in this file because that
 * is where the parsing rules are written down, not because they belong to the
 * `convert` native module. With the guard over them, KQVM_ENABLE_CONVERT=0 did
 * not link at all -- measured 2026-09-28 while auditing every module flag.
 */
/* Magnitude of INT64_MIN (2^63) -- the one negative magnitude that is
 * valid for a signed 64-bit destination despite exceeding INT64_MAX.
 */

static int kqvm_convert_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

/* Parses a decimal float via strtod --
 * explicitly rejects 'x'/'X' (excludes C's own hex-float syntax, which
 * `convert` does not accept) and requires the WHOLE trimmed
 * string to be consumed (rejects trailing garbage strtod would otherwise
 * silently stop before).
 */
int kqvm_convert_parse_float_core(const uint8_t* text, uint32_t len, double* out_value) {
    size_t i = 0, end = len;
    while (i < end && kqvm_convert_is_space((char)text[i])) {
        i++;
    }
    while (end > i && kqvm_convert_is_space((char)text[end - 1])) {
        end--;
    }
    if (i >= end) {
        return 0;
    }
    for (size_t k = i; k < end; k++) {
        if (text[k] == 'x' || text[k] == 'X') {
            return 0;
        }
    }
    /* strtod needs a NUL-terminated copy. A fixed stack buffer covers every
     * number written by hand or by a formatter (a double needs at most ~25
     * characters); longer input -- digits padded out on purpose -- takes the
     * heap. Not a VLA (`char buf[seg_len + 1]`): MSVC has no VLAs, and the
     * length comes from the caller's string, so a VLA could overflow the C
     * stack on POSIX too. Out of memory reads as "not a
     * number": this parser has no CPU to report it through. */
    size_t seg_len = end - i;
    char small[64];
    char* buf = small;
    if (seg_len + 1 > sizeof(small)) {
        buf = (char*)malloc(seg_len + 1);
        if (buf == NULL) {
            return 0;
        }
    }
    memcpy(buf, text + i, seg_len);
    buf[seg_len] = '\0';
    char* endptr = NULL;
    double v = strtod(buf, &endptr);
    int consumed_all = (endptr == buf + seg_len);
    if (buf != small) {
        free(buf);
    }
    if (!consumed_all) {
        return 0;
    }
    *out_value = v;
    return 1;
}

static int kqvm_convert_digit_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'Z') return 10 + (c - 'A');
    return -1;
}

/* Parses an integer: sign, then an
 * optional 0x/0b/0o prefix (honoured when `radix_in` is 0/auto or already
 * matches the prefix's own radix), then radix-2..36 digit accumulation.
 * See this file's own top-of-file doc comment for the overflow/
 * underscore-separator limits.
 */
int kqvm_convert_parse_int_core(const uint8_t* text, uint32_t len, int64_t radix_in,
                                int* out_neg, uint64_t* out_magnitude) {
    size_t i = 0, end = len;
    while (i < end && kqvm_convert_is_space((char)text[i])) {
        i++;
    }
    while (end > i && kqvm_convert_is_space((char)text[end - 1])) {
        end--;
    }
    if (i >= end) {
        return 0;
    }

    int neg = 0;
    if (text[i] == '+' || text[i] == '-') {
        neg = (text[i] == '-');
        i++;
    }
    if (i >= end) {
        return 0;
    }

    int64_t radix = radix_in;
    if (end - i >= 2 && text[i] == '0' &&
        (text[i + 1] == 'x' || text[i + 1] == 'X' || text[i + 1] == 'b' || text[i + 1] == 'B' ||
         text[i + 1] == 'o' || text[i + 1] == 'O')) {
        char c = (char)(text[i + 1] | 0x20);
        int64_t pref = (c == 'x') ? 16 : (c == 'b') ? 2 : 8;
        if (radix == 0 || radix == pref) {
            radix = pref;
            i += 2;
        }
    }
    if (radix == 0) {
        radix = 10;
    }
    if (radix < 2 || radix > 36 || i >= end) {
        return 0;
    }

    uint64_t magnitude = 0;
    for (; i < end; i++) {
        int d = kqvm_convert_digit_value((char)text[i]);
        if (d < 0 || (int64_t)d >= radix) {
            return 0;
        }
        if (magnitude > (UINT64_MAX - (uint64_t)d) / (uint64_t)radix) {
            return 0; /* overflow -- fails every range check below anyway */
        }
        magnitude = magnitude * (uint64_t)radix + (uint64_t)d;
    }
    *out_neg = neg;
    *out_magnitude = magnitude;
    return 1;
}

#if KQVM_ENABLE_CONVERT
static int kqvm_convert_ci_equals(const uint8_t* a, const char* b, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char ca = (char)a[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = (char)(ca - 'A' + 'a');
        }
        if (ca != b[i]) {
            return 0;
        }
    }
    return 1;
}

/* Reads a STRING-tagged argument at stack offset `sp_delta` -- shared by
 * every convert native below, mirroring io_natives.c's own
 * kqvm_native_io_write: a non-STRING argument is a "shouldn't happen"
 * case (the compiler already type-checks every real call site), faulted
 * cleanly rather than raised as a Koloq exception: no program can
 * reach it.
 */
static int kqvm_convert_read_string_arg(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_delta,
                                        const uint8_t** out_bytes, uint32_t* out_len) {
    kqvm_val_t arg = kqvm_native_read_stack(cpu, sp_delta, out_delta);
    if (arg.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    *out_bytes = kqvm_string_bytes(cpu->mem, arg.as.u64, out_len);
    if (*out_bytes == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    return 1;
}


/* Writes `value` in base `radix`. `out` must be at least
 * 70 bytes (64 binary digits + sign + slack) -- every caller's own stack
 * buffer already is.
 */
static void kqvm_convert_to_radix_core(int64_t value, int64_t radix, char* out, size_t* out_len) {
    static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    if (value == 0) {
        out[0] = '0';
        *out_len = 1;
        return;
    }
    int neg = value < 0;
    uint64_t v = neg ? (uint64_t)(-(value + 1)) + 1u : (uint64_t)value;
    char tmp[70];
    size_t tn = 0;
    while (v > 0) {
        tmp[tn++] = digits[v % (uint64_t)radix];
        v /= (uint64_t)radix;
    }
    size_t pos = 0;
    if (neg) {
        out[pos++] = '-';
    }
    while (tn > 0) {
        out[pos++] = tmp[--tn];
    }
    *out_len = pos;
}

static int kqvm_native_convert_can_parse_int(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_convert_read_string_arg(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    kqvm_val_t radix_v = kqvm_native_read_stack(cpu, d0, &d1);
    int neg;
    uint64_t mag;
    int ok = kqvm_convert_parse_int_core(bytes, len, radix_v.as.i64, &neg, &mag);
    int in_range = ok && (neg ? mag <= KQVM_CONVERT_INT64_MIN_MAGNITUDE : mag <= (uint64_t)INT64_MAX);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(in_range));
    return 1;
}

static int kqvm_native_convert_parse_int(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_convert_read_string_arg(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    kqvm_val_t radix_v = kqvm_native_read_stack(cpu, d0, &d1);
    int neg;
    uint64_t mag;
    int ok = kqvm_convert_parse_int_core(bytes, len, radix_v.as.i64, &neg, &mag);
    int64_t value = 0;
    if (ok) {
        if (neg && mag <= KQVM_CONVERT_INT64_MIN_MAGNITUDE) {
            value = (mag == KQVM_CONVERT_INT64_MIN_MAGNITUDE) ? INT64_MIN : -(int64_t)mag;
        } else if (!neg && mag <= (uint64_t)INT64_MAX) {
            value = (int64_t)mag;
        } else {
            value = 0;
        }
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT64, value));
    return 1;
}

static int kqvm_native_convert_can_parse_uint(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_convert_read_string_arg(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    kqvm_val_t radix_v = kqvm_native_read_stack(cpu, d0, &d1);
    int neg;
    uint64_t mag;
    int ok = kqvm_convert_parse_int_core(bytes, len, radix_v.as.i64, &neg, &mag);
    int in_range = ok && (!neg || mag == 0);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(in_range));
    return 1;
}

static int kqvm_native_convert_parse_uint(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_convert_read_string_arg(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    kqvm_val_t radix_v = kqvm_native_read_stack(cpu, d0, &d1);
    int neg;
    uint64_t mag;
    int ok = kqvm_convert_parse_int_core(bytes, len, radix_v.as.i64, &neg, &mag);
    uint64_t value = (ok && (!neg || mag == 0)) ? mag : 0;
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_u64(KQVM_TYPE_UINT64, value));
    return 1;
}

static int kqvm_native_convert_can_parse_float(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_convert_read_string_arg(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    double value;
    int ok = kqvm_convert_parse_float_core(bytes, len, &value);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(ok));
    return 1;
}

static int kqvm_native_convert_parse_float(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_convert_read_string_arg(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    double value = 0.0;
    kqvm_convert_parse_float_core(bytes, len, &value);
    kqvm_native_write_stack(cpu, d0, kqvm_val_f64(value));
    return 1;
}

static int kqvm_native_convert_parse_bool(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_convert_read_string_arg(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    size_t i = 0, end = len;
    while (i < end && kqvm_convert_is_space((char)bytes[i])) {
        i++;
    }
    while (end > i && kqvm_convert_is_space((char)bytes[end - 1])) {
        end--;
    }
    size_t trimmed_len = end - i;
    int64_t kind = -1;
    if (trimmed_len == 4 && kqvm_convert_ci_equals(bytes + i, "true", 4)) {
        kind = 1;
    } else if (trimmed_len == 5 && kqvm_convert_ci_equals(bytes + i, "false", 5)) {
        kind = 0;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, kind));
    return 1;
}

static int kqvm_native_convert_to_radix(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t value_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t radix_v = kqvm_native_read_stack(cpu, d0, &d1);
    int64_t radix = radix_v.as.i64;
    char buf[70];
    size_t out_len = 0;
    if (radix >= 2 && radix <= 36) {
        kqvm_convert_to_radix_core(value_v.as.i64, radix, buf, &out_len);
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, buf, out_len);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

int kqvm_native_dispatch_convert(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_CONVERT_CAN_PARSE_INT: return kqvm_native_convert_can_parse_int(cpu);
        case KQVM_NATIVE_ID_CONVERT_PARSE_INT: return kqvm_native_convert_parse_int(cpu);
        case KQVM_NATIVE_ID_CONVERT_CAN_PARSE_UINT: return kqvm_native_convert_can_parse_uint(cpu);
        case KQVM_NATIVE_ID_CONVERT_PARSE_UINT: return kqvm_native_convert_parse_uint(cpu);
        case KQVM_NATIVE_ID_CONVERT_CAN_PARSE_FLOAT: return kqvm_native_convert_can_parse_float(cpu);
        case KQVM_NATIVE_ID_CONVERT_PARSE_FLOAT: return kqvm_native_convert_parse_float(cpu);
        case KQVM_NATIVE_ID_CONVERT_TO_RADIX: return kqvm_native_convert_to_radix(cpu);
        case KQVM_NATIVE_ID_CONVERT_PARSE_BOOL: return kqvm_native_convert_parse_bool(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_CONVERT */
