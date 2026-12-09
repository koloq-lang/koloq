/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `math` (38 ids, 0x0001-0x0027): pure float64
 * computation, no allocation, no blocking (unary, binary and nullary
 * shapes). `math_round`
 * is deliberately `floor(x + 0.5)`, NOT libm's own `round()` (round-half-
 * away-from-zero) -- they disagree for a negative half, e.g. `round(-0.5)`:
 * `floor(-0.5+0.5) == 0` (the module's convention) vs libm's `-1`.
 * `math_gamma`/`math_log1p` need an explicit domain check the rest don't:
 * the contract is NaN at a pole/domain edge, but C's libm
 * `tgamma`/`log1p` do NOT produce NaN for the same
 * inputs -- `tgamma(0)` returns `+-HUGE_VAL` (a pole, not a domain error,
 * per the C standard), and `log1p` only naturally returns NaN for
 * `x < -1`, not `x == -1` (`log1p(-1)` is `-inf`, a legitimate result, not
 * a domain error) -- so both need their own explicit NaN check to match
 * the documented contract ("NaN at a
 * pole (0, negative integer)" / "NaN if x <= -1") rather than whatever
 * plain libm happens to produce. `math_abs` (id `0x0010`) is
 * DELIBERATELY not wired here: abs is computed in pure Koloq in
 * `math.kq` and never reaches a native at all.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_MATH
#include "kqvm/opcode.h"

#include <math.h>
#include <string.h>

#define KQVM_NATIVE_ID_MATH_SQRT 0x0001u
#define KQVM_NATIVE_ID_MATH_POW 0x0002u
#define KQVM_NATIVE_ID_MATH_SIN 0x0003u
#define KQVM_NATIVE_ID_MATH_COS 0x0004u
#define KQVM_NATIVE_ID_MATH_TAN 0x0005u
#define KQVM_NATIVE_ID_MATH_ASIN 0x0006u
#define KQVM_NATIVE_ID_MATH_ACOS 0x0007u
#define KQVM_NATIVE_ID_MATH_ATAN 0x0008u
#define KQVM_NATIVE_ID_MATH_ATAN2 0x0009u
#define KQVM_NATIVE_ID_MATH_EXP 0x000Au
#define KQVM_NATIVE_ID_MATH_LOG 0x000Bu
#define KQVM_NATIVE_ID_MATH_LOG10 0x000Cu
#define KQVM_NATIVE_ID_MATH_FLOOR 0x000Du
#define KQVM_NATIVE_ID_MATH_CEIL 0x000Eu
#define KQVM_NATIVE_ID_MATH_ROUND 0x000Fu
/* 0x0010 MATH_ABS -- deliberately unregistered, see doc comment above. */
#define KQVM_NATIVE_ID_MATH_CBRT 0x0011u
#define KQVM_NATIVE_ID_MATH_HYPOT 0x0012u
#define KQVM_NATIVE_ID_MATH_LOG2 0x0013u
#define KQVM_NATIVE_ID_MATH_TRUNC 0x0014u
#define KQVM_NATIVE_ID_MATH_INF 0x0015u
#define KQVM_NATIVE_ID_MATH_NAN 0x0016u
#define KQVM_NATIVE_ID_MATH_SINH 0x0017u
#define KQVM_NATIVE_ID_MATH_COSH 0x0018u
#define KQVM_NATIVE_ID_MATH_TANH 0x0019u
#define KQVM_NATIVE_ID_MATH_ASINH 0x001Au
#define KQVM_NATIVE_ID_MATH_ACOSH 0x001Bu
#define KQVM_NATIVE_ID_MATH_ATANH 0x001Cu
#define KQVM_NATIVE_ID_MATH_FMOD 0x001Du
#define KQVM_NATIVE_ID_MATH_REMAINDER 0x001Eu
#define KQVM_NATIVE_ID_MATH_COPYSIGN 0x001Fu
#define KQVM_NATIVE_ID_MATH_GAMMA 0x0020u
#define KQVM_NATIVE_ID_MATH_ERF 0x0021u
#define KQVM_NATIVE_ID_MATH_EXPM1 0x0022u
#define KQVM_NATIVE_ID_MATH_LOG1P 0x0023u
#define KQVM_NATIVE_ID_MATH_FLOAT64_BITS 0x0024u
#define KQVM_NATIVE_ID_MATH_FLOAT64_FROM_BITS 0x0025u
#define KQVM_NATIVE_ID_MATH_FLOAT32_BITS 0x0026u
#define KQVM_NATIVE_ID_MATH_FLOAT32_FROM_BITS 0x0027u

static int kqvm_native_math_unary(kqvm_cpu_t* cpu, double (*fn)(double)) {
    size_t d0;
    kqvm_val_t arg = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_native_write_stack(cpu, d0, kqvm_val_f64(fn(arg.as.f64)));
    return 1;
}

static int kqvm_native_math_binary(kqvm_cpu_t* cpu, double (*fn)(double, double)) {
    size_t d0, d1;
    kqvm_val_t a = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t b = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_f64(fn(a.as.f64, b.as.f64)));
    return 1;
}

static int kqvm_native_math_nullary(kqvm_cpu_t* cpu, double value) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_f64(value));
    return 1;
}

static double kqvm_math_round(double x) {
    return floor(x + 0.5);
}

static double kqvm_math_gamma(double x) {
    if (x == 0.0 || (x < 0.0 && x == floor(x))) {
        return NAN; /* a pole (0, a negative integer): NaN, the documented result */
    }
    return tgamma(x);
}

static double kqvm_math_log1p(double x) {
    if (x <= -1.0) {
        return NAN; /* documented as NaN for x <= -1 -- log1p(-1) alone is -inf in plain libm, not NaN */
    }
    return log1p(x);
}

/* IEEE-754 bit patterns: `cast` between a float and an integer converts the
 * value (guide 8.2); these give and take the raw bits. */
static int kqvm_native_math_float64_bits(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t arg = kqvm_native_read_stack(cpu, 0, &d0);
    uint64_t bits;
    memcpy(&bits, &arg.as.f64, sizeof(bits));
    kqvm_native_write_stack(cpu, d0, kqvm_val_u64(KQVM_TYPE_UINT64, bits));
    return 1;
}

static int kqvm_native_math_float64_from_bits(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t arg = kqvm_native_read_stack(cpu, 0, &d0);
    double d;
    memcpy(&d, &arg.as.u64, sizeof(d));
    kqvm_native_write_stack(cpu, d0, kqvm_val_f64(d));
    return 1;
}

static int kqvm_native_math_float32_bits(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t arg = kqvm_native_read_stack(cpu, 0, &d0);
    float f = arg.as.f32;
    uint32_t bits;
    memcpy(&bits, &f, sizeof(bits));
    kqvm_native_write_stack(cpu, d0, kqvm_val_u64(KQVM_TYPE_UINT32, (uint64_t)bits));
    return 1;
}

static int kqvm_native_math_float32_from_bits(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t arg = kqvm_native_read_stack(cpu, 0, &d0);
    uint32_t bits = (uint32_t)arg.as.u64;
    float f;
    memcpy(&f, &bits, sizeof(f));
    kqvm_native_write_stack(cpu, d0, kqvm_val_f32(f));
    return 1;
}

int kqvm_native_dispatch_math(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_MATH_SQRT: return kqvm_native_math_unary(cpu, sqrt);
        case KQVM_NATIVE_ID_MATH_POW: return kqvm_native_math_binary(cpu, pow);
        case KQVM_NATIVE_ID_MATH_SIN: return kqvm_native_math_unary(cpu, sin);
        case KQVM_NATIVE_ID_MATH_COS: return kqvm_native_math_unary(cpu, cos);
        case KQVM_NATIVE_ID_MATH_TAN: return kqvm_native_math_unary(cpu, tan);
        case KQVM_NATIVE_ID_MATH_ASIN: return kqvm_native_math_unary(cpu, asin);
        case KQVM_NATIVE_ID_MATH_ACOS: return kqvm_native_math_unary(cpu, acos);
        case KQVM_NATIVE_ID_MATH_ATAN: return kqvm_native_math_unary(cpu, atan);
        case KQVM_NATIVE_ID_MATH_ATAN2: return kqvm_native_math_binary(cpu, atan2);
        case KQVM_NATIVE_ID_MATH_EXP: return kqvm_native_math_unary(cpu, exp);
        case KQVM_NATIVE_ID_MATH_LOG: return kqvm_native_math_unary(cpu, log);
        case KQVM_NATIVE_ID_MATH_LOG10: return kqvm_native_math_unary(cpu, log10);
        case KQVM_NATIVE_ID_MATH_FLOOR: return kqvm_native_math_unary(cpu, floor);
        case KQVM_NATIVE_ID_MATH_CEIL: return kqvm_native_math_unary(cpu, ceil);
        case KQVM_NATIVE_ID_MATH_ROUND: return kqvm_native_math_unary(cpu, kqvm_math_round);
        case KQVM_NATIVE_ID_MATH_CBRT: return kqvm_native_math_unary(cpu, cbrt);
        case KQVM_NATIVE_ID_MATH_HYPOT: return kqvm_native_math_binary(cpu, hypot);
        case KQVM_NATIVE_ID_MATH_LOG2: return kqvm_native_math_unary(cpu, log2);
        case KQVM_NATIVE_ID_MATH_TRUNC: return kqvm_native_math_unary(cpu, trunc);
        case KQVM_NATIVE_ID_MATH_INF: return kqvm_native_math_nullary(cpu, HUGE_VAL);
        case KQVM_NATIVE_ID_MATH_NAN: return kqvm_native_math_nullary(cpu, NAN);
        case KQVM_NATIVE_ID_MATH_SINH: return kqvm_native_math_unary(cpu, sinh);
        case KQVM_NATIVE_ID_MATH_COSH: return kqvm_native_math_unary(cpu, cosh);
        case KQVM_NATIVE_ID_MATH_TANH: return kqvm_native_math_unary(cpu, tanh);
        case KQVM_NATIVE_ID_MATH_ASINH: return kqvm_native_math_unary(cpu, asinh);
        case KQVM_NATIVE_ID_MATH_ACOSH: return kqvm_native_math_unary(cpu, acosh);
        case KQVM_NATIVE_ID_MATH_ATANH: return kqvm_native_math_unary(cpu, atanh);
        case KQVM_NATIVE_ID_MATH_FMOD: return kqvm_native_math_binary(cpu, fmod);
        case KQVM_NATIVE_ID_MATH_REMAINDER: return kqvm_native_math_binary(cpu, remainder);
        case KQVM_NATIVE_ID_MATH_COPYSIGN: return kqvm_native_math_binary(cpu, copysign);
        case KQVM_NATIVE_ID_MATH_GAMMA: return kqvm_native_math_unary(cpu, kqvm_math_gamma);
        case KQVM_NATIVE_ID_MATH_ERF: return kqvm_native_math_unary(cpu, erf);
        case KQVM_NATIVE_ID_MATH_EXPM1: return kqvm_native_math_unary(cpu, expm1);
        case KQVM_NATIVE_ID_MATH_LOG1P: return kqvm_native_math_unary(cpu, kqvm_math_log1p);
        case KQVM_NATIVE_ID_MATH_FLOAT64_BITS: return kqvm_native_math_float64_bits(cpu);
        case KQVM_NATIVE_ID_MATH_FLOAT64_FROM_BITS: return kqvm_native_math_float64_from_bits(cpu);
        case KQVM_NATIVE_ID_MATH_FLOAT32_BITS: return kqvm_native_math_float32_bits(cpu);
        case KQVM_NATIVE_ID_MATH_FLOAT32_FROM_BITS: return kqvm_native_math_float32_from_bits(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_MATH */
