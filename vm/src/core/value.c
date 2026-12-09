/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include "kqvm/types.h"

#include <stdio.h>
#include <string.h>

/* kqvm_primitive_size / kqvm_primitive_slot_size are static inline table lookups
 * in types.h. */

/* kqvm_read_le/kqvm_write_le/kqvm_val_decode/kqvm_val_encode are static inline
 * in types.h. */

kqvm_val_t kqvm_val_none(void) {
    kqvm_val_t v;
    v.tag = KQVM_TYPE_NONE;
    v.as.u64 = 0;
    return v;
}

kqvm_val_t kqvm_val_bool(int b) {
    kqvm_val_t v;
    v.tag = KQVM_TYPE_BOOL;
    v.as.u64 = b ? 1u : 0u;
    return v;
}

kqvm_val_t kqvm_val_i64(kqvm_type_id_t exact_int_tag, int64_t val) {
    kqvm_val_t v;
    v.tag = exact_int_tag;
    v.as.i64 = val;
    return v;
}

kqvm_val_t kqvm_val_u64(kqvm_type_id_t exact_uint_tag, uint64_t val) {
    kqvm_val_t v;
    v.tag = exact_uint_tag;
    v.as.u64 = val;
    return v;
}

kqvm_val_t kqvm_val_f32(float val) {
    kqvm_val_t v;
    v.tag = KQVM_TYPE_FLOAT32;
    v.as.f32 = val;
    return v;
}

kqvm_val_t kqvm_val_f64(double val) {
    kqvm_val_t v;
    v.tag = KQVM_TYPE_FLOAT64;
    v.as.f64 = val;
    return v;
}

kqvm_val_t kqvm_val_address(kqvm_type_id_t tag, uint64_t offset) {
    kqvm_val_t v;
    v.tag = tag;
    v.as.u64 = offset;
    return v;
}

/* kqvm_type_is_signed_int / _unsigned_int / _float are static inline in
 * types.h. */

const char* kqvm_type_name(kqvm_type_id_t type_id) {
    static char user_buf[32];

    switch (type_id) {
        case KQVM_TYPE_INT8:      return "int8";
        case KQVM_TYPE_INT16:     return "int16";
        case KQVM_TYPE_INT32:     return "int32";
        case KQVM_TYPE_INT64:     return "int64";
        case KQVM_TYPE_UINT8:     return "uint8";
        case KQVM_TYPE_UINT16:    return "uint16";
        case KQVM_TYPE_UINT32:    return "uint32";
        case KQVM_TYPE_UINT64:    return "uint64";
        case KQVM_TYPE_FLOAT32:   return "float32";
        case KQVM_TYPE_FLOAT64:   return "float64";
        case KQVM_TYPE_BOOL:      return "bool";
        case KQVM_TYPE_CHAR:      return "char";
        case KQVM_TYPE_STRING:    return "string";
        case KQVM_TYPE_STR_VALUE: return "str_value";
        case KQVM_TYPE_POOL:      return "pool";
        case KQVM_TYPE_ADDRESS:   return "address";
        case KQVM_TYPE_INTERIOR:  return "interior";
        case KQVM_TYPE_OBJREF:    return "objref";
        case KQVM_TYPE_WCHAR:     return "wchar";
        case KQVM_TYPE_ACTOR_REF: return "actor_ref";
        case KQVM_TYPE_FUTURE:    return "future";
        case KQVM_TYPE_NONE:      return "none";
        default:
            snprintf(user_buf, sizeof(user_buf), "user#%u", (unsigned)type_id);
            return user_buf;
    }
}
