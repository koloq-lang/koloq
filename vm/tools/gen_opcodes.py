#!/usr/bin/env python3
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
"""The opcode table of kqvm, one source: this file.

It renders doc/format/opcodes.md, the table the user reads, and writes opcode.h
(--c-header) and kqtc.format.opcode (--koloq), so that the VM, the assembler, the
disassembler and the compiler's emitter never disagree.

    python3 vm/tools/gen_opcodes.py > doc/format/opcodes.md
    python3 vm/tools/gen_opcodes.py --c-header > vm/include/kqvm/opcode.h

Each entry: (mnemonic, typed name, form, operands, what it does). Forms: iABC, iABk
(C is a signed 8-bit constant), iABx, iAsBx, iAx (extension word of the instruction
before). Operand letters: s = slot, k = small constant, K = constant index, f =
function index, g = global index, F = field index, t = type index, J = jump offset,
n = count, i = import index.
"""
import sys

# family name, first opcode, entries
FAMILIES = [
    ("Moves and loads", 0x00, [
        ("move", "MOVE", "iABC", "s s", "R[A] = R[B]; a composite copies all its slots"),
        ("mov", "LOADI", "iAsBx", "s sBx", "R[A] = sBx (an integer in -32767..32768), tagged int64 when R[A] holds an int64, int32 otherwise"),
        ("mov", "LOADK", "iABx", "s K", "R[A] = K[Bx] (an integer, a float, a string of the pool, a function)"),
        ("loadg", "LOADG", "iABx", "s g", "R[A] = global Bx of the running module's globals table"),
        ("storeg", "STOREG", "iABx", "s g", "global Bx = R[A]"),
        ("loadfn", "LOADFN", "iABx", "s f", "R[A] = a reference to function Bx"),
        ("lea", "LEA", "iABC", "s s", "R[A] = the address of slot B's payload (a composite's fields)"),
        ("leag", "LEAG", "iABx", "s g", "R[A] = the address of global Bx"),
        ("exc", "EXC", "iABC", "s", "R[A] = the current exception (EXC)"),
        ("narrow", "NARROW", "iABC", "s s t", "R[A] = R[B] wrapped into the narrow type t (int8, int16, uint8, uint16, uint32, float32)"),
    ]),
    ("Wide constant forms (as the instruction of the same mnemonic, its K index above 255 in the iAx extension word that follows; B holds what C holds in the short form)", 0x10, [
        ("newarr", "NEWARRX", "iABC", "s s", "+ iAx: as newarr, the array type's K index; B the length slot (0: the fixed size)"),
        ("actor_spawn", "ASPAWNX", "iABC", "s n", "+ iAx: as actor_spawn, the type's K index"),
        ("actor_spawn_pool", "ASPAWNPX", "iABC", "s n", "+ iAx: as actor_spawn_pool, the type's K index"),
        ("actor_spawn_with", "ASPAWNWX", "iABC", "s n", "+ iAx: as actor_spawn_with, the type's K index"),
        ("actor_call", "ACALLX", "iABC", "s n", "+ iAx: as actor_call, the method's K index"),
        ("actor_call_wait", "ACALLWX", "iABC", "s n", "+ iAx: as actor_call_wait, the method's K index"),
        ("actor_call_async", "ACALLAX", "iABC", "s n", "+ iAx: as actor_call_async, the method's K index"),
        ("actor_call_wait_within", "ACALLWWX", "iABC", "s n", "+ iAx: as actor_call_wait_within, the method's K index"),
        ("actor_emit", "AEMITX", "iABC", "s n", "+ iAx: as actor_emit, the signal's K index"),
        ("actor_subscribe", "ASUBX", "iABC", "s", "+ iAx: as actor_subscribe, the signal's K index"),
        ("actor_subscribe_from", "ASUBFROMX", "iABC", "s", "+ iAx: as actor_subscribe_from, the signal's K index"),
        ("actor_unsubscribe", "AUNSUBX", "iABC", "s", "+ iAx: as actor_unsubscribe, the signal's K index"),
    ]),
    ("Integer arithmetic, int32 (wraps at 32 bits; also uint32, int8/16 and uint8/16 followed by narrow)", 0x20, [
        ("add", "ADDI", "iABC", "s s s", "R[A] = R[B] + R[C]"),
        ("add", "ADDIK", "iABk", "s s k", "R[A] = R[B] + k"),
        ("sub", "SUBI", "iABC", "s s s", ""), ("sub", "SUBIK", "iABk", "s s k", ""),
        ("mul", "MULI", "iABC", "s s s", ""), ("mul", "MULIK", "iABk", "s s k", ""),
        ("div", "DIVI", "iABC", "s s s", "truncating; a zero divisor throws DivisionByZeroException"),
        ("div", "DIVIK", "iABk", "s s k", ""),
        ("mod", "MODI", "iABC", "s s s", ""), ("mod", "MODIK", "iABk", "s s k", ""),
        ("floordiv", "FDIVI", "iABC", "s s s", "floor division"),
        ("neg", "NEGI", "iABC", "s s", "R[A] = -R[B]"),
        ("divu", "DIVU32", "iABC", "s s s", "unsigned 32-bit; a zero divisor is a fault"), ("modu", "MODU32", "iABC", "s s s", "a zero divisor is a fault"),
    ]),
    ("Integer arithmetic, int64 (also uint64)", 0x30, [
        ("add", "ADDL", "iABC", "s s s", ""), ("add", "ADDLK", "iABk", "s s k", ""),
        ("sub", "SUBL", "iABC", "s s s", ""), ("sub", "SUBLK", "iABk", "s s k", ""),
        ("mul", "MULL", "iABC", "s s s", ""), ("mul", "MULLK", "iABk", "s s k", ""),
        ("div", "DIVL", "iABC", "s s s", ""), ("div", "DIVLK", "iABk", "s s k", ""),
        ("mod", "MODL", "iABC", "s s s", ""), ("mod", "MODLK", "iABk", "s s k", ""),
        ("floordiv", "FDIVL", "iABC", "s s s", ""),
        ("neg", "NEGL", "iABC", "s s", ""),
        ("divu", "DIVU64", "iABC", "s s s", "a zero divisor is a fault"), ("modu", "MODU64", "iABC", "s s s", "a zero divisor is a fault"),
    ]),
    ("Float arithmetic (float64; float32 computes here and narrows)", 0x40, [
        ("add", "ADDF", "iABC", "s s s", ""), ("sub", "SUBF", "iABC", "s s s", ""),
        ("mul", "MULF", "iABC", "s s s", ""), ("div", "DIVF", "iABC", "s s s", ""),
        ("mod", "MODF", "iABC", "s s s", "fmod (spec 5.4)"), ("floordiv", "FDIVF", "iABC", "s s s", ""),
        ("neg", "NEGF", "iABC", "s s", ""),
        ("cast", "I2F", "iABC", "s s", "R[A] = (float64) R[B], an int64"),
        ("cast", "F2I", "iABC", "s s", "R[A] = (int64) R[B], truncating; out of range is a fault (the tools emit `cast` as CAST, which saturates)"),
    ]),
    ("Bits, int32", 0x50, [
        ("and", "ANDI", "iABC", "s s s", ""), ("and", "ANDIK", "iABk", "s s k", ""),
        ("or", "ORI", "iABC", "s s s", ""), ("or", "ORIK", "iABk", "s s k", ""),
        ("xor", "XORI", "iABC", "s s s", ""), ("not", "NOTI", "iABC", "s s", "bitwise"),
        ("shl", "SHLI", "iABC", "s s s", ""), ("shl", "SHLIK", "iABk", "s s k", ""),
        ("shr", "SHRI", "iABC", "s s s", "arithmetic"), ("shr", "SHRIK", "iABk", "s s k", ""),
        ("shru", "SHRUI", "iABC", "s s s", "logical (unsigned)"),
    ]),
    ("Bits, int64", 0x60, [
        ("and", "ANDL", "iABC", "s s s", ""), ("and", "ANDLK", "iABk", "s s k", ""),
        ("or", "ORL", "iABC", "s s s", ""), ("or", "ORLK", "iABk", "s s k", ""),
        ("xor", "XORL", "iABC", "s s s", ""), ("not", "NOTL", "iABC", "s s", ""),
        ("shl", "SHLL", "iABC", "s s s", ""), ("shl", "SHLLK", "iABk", "s s k", ""),
        ("shr", "SHRL", "iABC", "s s s", ""), ("shr", "SHRLK", "iABk", "s s k", ""),
        ("shru", "SHRUL", "iABC", "s s s", ""),
    ]),
    ("Comparisons producing a bool (gt/ge are lt/le with the operands swapped by the assembler)", 0x70, [
        ("eq", "EQI", "iABC", "s s s", "int32 and int64 alike: a 64-bit compare of sign-extended values"),
        ("ne", "NEI", "iABC", "s s s", ""), ("lt", "LTI", "iABC", "s s s", "signed"), ("le", "LEI", "iABC", "s s s", ""),
        ("ltu", "LTU", "iABC", "s s s", "unsigned"), ("leu", "LEU", "iABC", "s s s", ""),
        ("eq", "EQF", "iABC", "s s s", "float"), ("ne", "NEF", "iABC", "s s s", ""), ("lt", "LTF", "iABC", "s s s", ""), ("le", "LEF", "iABC", "s s s", ""),
        ("eq", "EQR", "iABC", "s s s", "references, strings by content (spec 5.5), enums by number"),
        ("ne", "NER", "iABC", "s s s", ""),
        ("lt", "LTS", "iABC", "s s s", "strings, by code points"), ("le", "LES", "iABC", "s s s", ""),
        ("isnil", "ISNIL", "iABC", "s s", "R[A] = (R[B] is nil)"),
    ]),
    ("Jumps (the offset counts from the next instruction; C is a signed 8-bit offset, sBx 16-bit)", 0x80, [
        ("jmp", "JMP", "iAsBx", "J", "pc += sBx"),
        ("jz", "JZ", "iAsBx", "s J", "if not R[A] (a bool)"), ("jnz", "JNZ", "iAsBx", "s J", "if R[A]"),
        ("jeq", "JEQI", "iABC", "s s J", "integers"), ("jne", "JNEI", "iABC", "s s J", ""),
        ("jlt", "JLTI", "iABC", "s s J", "signed"), ("jle", "JLEI", "iABC", "s s J", ""),
        ("jltu", "JLTU", "iABC", "s s J", "unsigned"), ("jleu", "JLEU", "iABC", "s s J", ""),
        ("jeq", "JEQIK", "iABC", "s k J", "with a small constant"), ("jne", "JNEIK", "iABC", "s k J", ""),
        ("jlt", "JLTIK", "iABC", "s k J", ""), ("jle", "JLEIK", "iABC", "s k J", ""),
        ("jgt", "JGTIK", "iABC", "s k J", "the swap has no meaning against a constant: two more"), ("jge", "JGEIK", "iABC", "s k J", ""),
        ("jeq", "JEQF", "iABC", "s s J", "floats"), ("jne", "JNEF", "iABC", "s s J", ""), ("jlt", "JLTF", "iABC", "s s J", ""), ("jle", "JLEF", "iABC", "s s J", ""),
        ("jeq", "JEQR", "iABC", "s s J", "references and strings"), ("jne", "JNER", "iABC", "s s J", ""),
        ("jnil", "JNIL", "iAsBx", "s J", "if R[A] is nil"), ("jnnil", "JNNIL", "iAsBx", "s J", ""),
    ]),
    ("Calls (arguments in R[A+1..]; the callee's window starts at A+1; the result lands in R[A])", 0xA0, [
        ("callk", "CALLK", "iABx", "s f", "a known function"),
        ("callr", "CALLR", "iABC", "s s", "the function reference in R[B]"),
        ("callm", "CALLM", "iABx", "s m", "a virtual method (self in R[A+1]); Bx: method index of the class table"),
        ("callb", "CALLB", "iABx", "s f", "a base method (super<B>.m), no dispatch"),
        ("calln", "CALLN", "iABx", "s N", "a native, by id; + iAx: the argument count n (the arguments are in R[A+1..A+n])"),
        ("ret", "RET", "iABC", "s", "return R[A] (a composite: all its slots)"),
        ("ret", "RET0", "iABC", "", "return nothing"),
        ("callx", "CALLX", "iABx", "s i", "an imported function: entry Bx of the module's imports table, bound when the module is loaded (doc/format/kqd.md)"),
    ]),
    ("Objects, types and fields", 0xA8, [
        ("newobj", "NEWOBJ", "iABx", "s t", "allocate and initialise an instance of the type K[Bx] names (vtable, defaults)"),
        ("newstr", "NEWSTR", "iABC", "s s", "a string buffer of capacity R[B]"),
        ("clone", "CLONE", "iABC", "s s", "deep copy"),
        ("memcpy", "MEMCPY", "iABC", "s s s", "R[C] bytes from the address R[B] to the address R[A]"),
        ("cast", "CAST", "iABx", "s t", "R[A] = R[A] converted to type Bx (numeric, class up/down, variant read); may throw"),
        ("istype", "ISTYPE", "iABx", "s t", "R[A] = (R[A] is exactly type Bx) -- the assembler puts the operand in A first"),
        ("isfrom", "ISFROM", "iABx", "s t", "R[A] = (R[A] is or derives from type Bx)"),
        ("isa", "ISA", "iABC", "s s s", "R[A] = (R[B] is of the type id in R[C])"),
        ("getf", "GETF", "iABC", "s s F", "R[A] = field F of the object in R[B] (entry `field_base + F` of the fields table: offset, type)"),
        ("setf", "SETF", "iABC", "s F s", "field B of the object in R[A] = R[C]"),
        ("sgetf", "SGETF", "iABC", "s s F", "R[A] = field F of the by-value struct in slot B"),
        ("ssetf", "SSETF", "iABC", "s F s", "field B of the by-value struct in slot A = R[C]"),
        ("getfx", "GETFX", "iABC", "s s", "+ iAx: the field index above 255"),
        ("setfx", "SETFX", "iABC", "s s", "+ iAx"),
        ("sgetfx", "SGETFX", "iABC", "s s", "+ iAx: a field above 255 of the by-value struct in slot B (290's struct of 600 fields)"),
        ("ssetfx", "SSETFX", "iABC", "s s", "+ iAx: field above 255 of the by-value struct in slot A = R[B]"),
    ]),
    ("Arrays", 0xB8, [
        ("newarr", "NEWARR", "iABC", "s t s", "an array of the array type t (K index in B: array<T> is a registered type) with R[C] elements; C = 0 (no length slot) takes the array type's fixed size"),
        ("len", "LEN", "iABC", "s s", "R[A] = len of the array (or string, map) in R[B]"),
        ("cap", "CAP", "iABC", "s s", ""),
        ("geti", "GETI", "iABC", "s s s", "R[A] = R[B][R[C]]; out of range throws koloq_index_out_of_bounds_exception"),
        ("seti", "SETI", "iABC", "s s s", "R[A][R[B]] = R[C]"),
        ("push", "APUSH", "iABC", "s s", "append R[B] to R[A]"),
        ("pop", "APOP", "iABC", "s s", "R[A] = last of R[B], removed"),
        ("insert", "AINSERT", "iABC", "s s s", "insert R[C] at R[B] in R[A]; out of range is a fault"),
        ("remove", "AREMOVE", "iABC", "s s", "remove index R[B] of R[A]; out of range is a fault"),
        ("aclone", "ACLONE", "iABC", "s s", "a copy of the array in R[B] (its elements as they are)"),
        ("acopy", "ACOPY", "iABC", "s s", "copy the elements of R[B] into R[A]"),
        ("getrange", "AGETRANGE", "iABC", "s s s", "+ iAx: R[A] = R[B][R[C] : R[Ax]]"),
        ("setrange", "ASETRANGE", "iABC", "s s s", "+ iAx; out of range is a fault"),
        ("itemaddr", "AITEMADDR", "iABC", "s s s", "R[A] = the address of element R[C] of R[B] (composites by value)"),
        ("aown", "AOWN", "iABC", "s", "the arrays the value in R[A] holds, made its own: an array replaced by a copy (the arrays among its elements copied in turn), a struct or a tuple through its fields; anything else left as it is -- an array is a value wherever it is written (09-arrays.md 9.1). Arrays nested in arrays are copied however deep the data goes; a value whose inline composites nest more than 32 levels raises `CloneException`"),
    ]),
    ("Maps (`map<K, V>`: a key is an integer or a string; a null map raises koloq_null_pointer_exception)", 0xC8, [
        ("map_put", "MPUT", "iABC", "s s s", "R[A][R[B]] = R[C]: the map in A, the key in B, the value in C (kept with its tag)"),
        ("map_get", "MGET", "iABC", "s s s", "+ iAx: R[A] = R[B][R[C]], then made of type K[Ax] as `cast` does (Ax = 0xFFFFFF: the tag it was put with); a missing key throws koloq_key_not_found_exception"),
        ("map_has", "MHAS", "iABC", "s s s", "R[A] = whether the map R[B] holds the key R[C] (a bool)"),
    ]),
    ("Strings", 0xD0, [
        ("str_len", "SLEN", "iABC", "s s", "code points"), ("str_slice", "SSLICE", "iABC", "s s s", "+ iAx: R[A] = R[B][R[C] : R[Ax]]"),
        ("str_cat", "SCAT", "iABC", "s s s", ""), ("str_cmp", "SCMP", "iABC", "s s s", "R[A] = -1, 0, 1"),
        ("str_get", "SGET", "iABC", "s s s", "the code point at R[C]"), ("str_set", "SSET", "iABC", "s s s", "into a buffer"),
        ("str_copy", "SCOPY", "iABC", "s s", ""), ("str_mem", "SMEM", "iABC", "s s", "footprint in bytes"),
    ]),
    ("Actors", 0xD8, [
        ("actor_spawn", "ASPAWN", "iABC", "s t n", "spawn type t (K index in B) with R[A+1..A+n] as init arguments"),
        ("actor_spawn_pool", "ASPAWNP", "iABC", "s t n", "as actor_spawn, in the named pool whose name string is in R[A+1+n] (after the init arguments)"),
        ("actor_call", "ACALL", "iABC", "s m n", "fire-and-forget: method m on actor R[A], n arguments in R[A+1..]"),
        ("actor_call_wait", "ACALLW", "iABC", "s m n", "await: the reply in R[A]"),
        ("actor_call_async", "ACALLA", "iABC", "s m n", "async: the future in R[A]"),
        ("actor_self", "ASELF", "iABC", "s", ""), ("actor_sender", "ASENDER", "iABC", "s", ""),
        ("actor_schedule_timer", "ATIMER", "iABC", "s s s", "name R[A], every R[B] ms until cancelled, the first after R[C] ms"),
        ("actor_schedule_once", "AONCE", "iABC", "s s", ""),
        ("actor_cancel_timer", "ACANCEL", "iABC", "s", ""), ("actor_cancel_all_timers", "ACANCELALL", "iABC", "", ""),
        ("actor_has_timer", "AHASTIMER", "iABC", "s s", ""),
        ("future_wait", "FWAIT", "iABC", "s s", "R[A] = await the future R[B]"),
        ("future_wait_within", "FWAITW", "iABC", "s s s", "R[A] = await the future R[B] at most R[C] ms; past it, the timeout exception, the future still valid"),
        ("actor_call_wait_within", "ACALLWW", "iABC", "s m n", "as actor_call_wait, at most R[A+1+n] ms (after the arguments)"),
        ("actor_spawn_with", "ASPAWNW", "iABC", "s t n", "as actor_spawn, configured by R[A+1+n] (after the init arguments): an array of strings, name and value by pairs"),
        ("actor_emit", "AEMIT", "iABC", "s m n", "emit signal m of the current actor with R[A+1..A+n] (R[A] not read)"),
        ("actor_subscribe", "ASUB", "iABC", "s m", "subscribe the current actor to signal m of the actor R[A]"),
        ("actor_subscribe_from", "ASUBFROM", "iABC", "s m", "subscribe the current actor to signal m of the actor named R[A], there now or later"),
        ("actor_unsubscribe", "AUNSUB", "iABC", "s m", "remove the subscription to signal m of R[A] (an actor reference or a name)"),
        ("stream_next", "SNEXT", "iABC", "s s", "reserved: R[A] = the next value of the stream R[B] (`for await`), waiting for it; the end of the stream ends the loop"),
        ("stream_next_within", "SNEXTW", "iABC", "s s s", "reserved: as stream_next, waiting at most R[C] ms"),
        ("stream_yield", "SYIELD", "iABC", "s", "reserved: give R[A] to the reader of the stream the running actor method returns (`yield`)"),
    ]),
    ("Exceptions", 0xF0, [
        ("try", "TRY", "iABx", "T", "marks the start of try region Bx (nothing at run time: a raise reads the function's try table)"),
        ("try_end", "TRYEND", "iABC", "", ""),
        ("finally", "FINALLY", "iABx", "T", ""), ("finally_end", "FINALLYEND", "iABC", "", ""),
        ("throw", "THROW", "iABC", "s", "throw R[A]; with C = 1 (`throw a, h` in a handler) R[B] is the exception the handler handles, recorded as R[A]'s cause when it has none"), ("rethrow", "RETHROW", "iABC", "", ""),
    ]),
    ("System", 0xF8, [
        ("nop", "NOP", "iABC", "", ""), ("halt", "HALT", "iABC", "s", "exit with R[A]"),
        ("syscall", "SYSCALL", "iABC", "s s s", "call R[A] with R[B], R[C]"),
        ("syscall", "SYSCALLK", "iABC", "s k s", "call syscall k (byte B) with R[A] and R[C]"),
    ]),
]


TEMPLATE_KOLOQ = """// Copyright (c) 2026 Koloq contributors
// SPDX-License-Identifier: MIT OR Apache-2.0
/#
The opcode table and the codec of its 32-bit words.

GENERATED by vm/tools/gen_opcodes.py --koloq -- do not edit: edit the
generator (one source for doc/format/opcodes.md, vm/include/kqvm/opcode.h
and this module).

A word is `op (8) | A (8) | B (8) | C (8)` (iABC; iABk reads C as a signed 8-bit
constant), `op | A | Bx (16)` (iABx), `op | A | sBx (16, Bx - 32767)` (iAsBx), or
`op | Ax (24)` (iAx, the extension word of the instruction before). A jump offset
counts from the word after the jump. `doc/format/kqx.md`.

Each opcode has a generic MNEMONIC (what the assembler reads: `add`), a TYPED NAME
(`ADDI`, `ADDL`, `ADDF`: what the disassembler prints when the mnemonic is shared,
and the C VM's enum), a FORM and an operand description, one letter per operand:
`s` slot, `k` signed 8-bit constant, `K` constant index, `f` function index,
`m` method index, `N` native id, `g` global index, `F` field index, `t` type index,
`J` jump offset, `n` count, `T` try index, `sBx` a signed immediate.

@since 1.0
#/
module kqtc.format.opcode

/# The form of a word. #/
export enum Form {
    ABC = 0,
    ABK = 1,
    ABX = 2,
    ASBX = 3,
    AX = 4
}

/# One line per opcode byte: mnemonic, typed name, form letter (C k B S X), operands. #/
const _TABLE : string =
@TABLE@

const _RECORD : int32 = @RECORD@
const _MW : int32 = @MW@
const _TW : int32 = @TW@
const _OW : int32 = @OW@

fn _field(op : int32, start : int32, width : int32) -> string {
    var at : int32 = op * kqtc.format.opcode._RECORD + start
    return kqtc.format.opcode._TABLE.substring(at, at + width).trim()
}

/# A field without spaces inside (a mnemonic, a typed name): up to its first space, one slice. #/
fn _word(op : int32, start : int32, width : int32) -> string {
    var at : int32 = op * kqtc.format.opcode._RECORD + start
    var end : int32 = kqtc.format.opcode._TABLE.find(" ", at, at + width)
    if end < 0 {
        end = at + width
    }
    return kqtc.format.opcode._TABLE.substring(at, end)
}

/# Whether the byte is a defined opcode. #/
export fn is_defined(op : uint8) -> bool {
    return kqtc.format.opcode._TABLE.char_at(cast<int32>(op) * kqtc.format.opcode._RECORD) != ' '
}

/# The generic mnemonic of an opcode (`"db"` for an undefined byte). #/
export fn mnemonic(op : uint8) -> string {
    var m : string = kqtc.format.opcode._word(cast<int32>(op), 0, kqtc.format.opcode._MW)
    if m == "" {
        return "db"
    }
    return m
}

/# The typed name of an opcode (`ADDI`), empty for an undefined byte. #/
export fn typed_name(op : uint8) -> string {
    return kqtc.format.opcode._word(cast<int32>(op), kqtc.format.opcode._MW + 1, kqtc.format.opcode._TW)
}

/# The form of an opcode's word (ABC for an undefined byte). #/
export fn form(op : uint8) -> enum Form {
    var at : int32 = cast<int32>(op) * kqtc.format.opcode._RECORD + kqtc.format.opcode._MW + 1 + kqtc.format.opcode._TW + 1
    var c : char = kqtc.format.opcode._TABLE.char_at(at)
    if c == 'k' {
        return Form.ABK
    }
    if c == 'B' {
        return Form.ABX
    }
    if c == 'S' {
        return Form.ASBX
    }
    if c == 'X' {
        return Form.AX
    }
    return Form.ABC
}

/# The operand letters of an opcode, space-separated (`"s s s"`), empty when it has none. #/
export fn operands(op : uint8) -> string {
    return kqtc.format.opcode._field(cast<int32>(op), kqtc.format.opcode._MW + 1 + kqtc.format.opcode._TW + 3, kqtc.format.opcode._OW)
}

/# The opcode of a typed name (`"ADDI"`), -1 when there is none. #/
export fn lookup_typed(name : string) -> int32 {
    // the native search of the table, not a slice of each record (the compiler, kqa and kqdis
    // call it per instruction: 68 % of kqdis's time went to slicing records, 2026-11-06)
    if name == "" or name.find(" ") >= 0 {
        return -1
    }
    var column : int32 = kqtc.format.opcode._MW + 1
    var start : int32 = 0
    while true {
        var at : int32 = kqtc.format.opcode._TABLE.find(name, start)
        if at < 0 {
            return -1
        }
        var end : int32 = at - (at % kqtc.format.opcode._RECORD) + column + kqtc.format.opcode._TW
        if at % kqtc.format.opcode._RECORD == column and (at + name.len() == end or kqtc.format.opcode._TABLE.char_at(at + name.len()) == ' ') {
            return at / kqtc.format.opcode._RECORD
        }
        start = at + 1
    }
    return -1
}

/# The opcodes of a generic mnemonic, in opcode order (`add`: ADDI, ADDIK, ADDL, ...); empty when none. #/
export fn typed_forms(mnemonic : string) -> array<int32> {
    var out : array<int32> = []
    var op : int32 = 0
    while op < 256 {
        if mnemonic != "" and kqtc.format.opcode._field(op, 0, kqtc.format.opcode._MW) == mnemonic {
            out.append(op)
        }
        op = op + 1
    }
    return out
}

/# Every mnemonic of the table, in opcode order, once each. #/
export fn mnemonics() -> array<string> {
    var out : array<string> = []
    var seen : map<string, bool> = {}
    var op : int32 = 0
    while op < 256 {
        var m : string = kqtc.format.opcode._field(op, 0, kqtc.format.opcode._MW)
        if m != "" and not seen.contains(m) {
            seen[m] = true
            out.append(m)
        }
        op = op + 1
    }
    return out
}

/# The number of opcodes of the table. #/
export fn count() -> int32 {
    var n : int32 = 0
    var op : int32 = 0
    while op < 256 {
        if kqtc.format.opcode.is_defined(cast<uint8>(op)) {
            n = n + 1
        }
        op = op + 1
    }
    return n
}

// ---- the words ------------------------------------------------------------------

/# `op | A | B | C` (iABC, and iABk with `c` the constant's low 8 bits). #/
export fn abc(op : uint8, a : uint8, b : uint8, c : uint8) -> uint32 {
    return cast<uint32>(op) | (cast<uint32>(a) << 8) | (cast<uint32>(b) << 16) | (cast<uint32>(c) << 24)
}

/# iABk: `k` in -128..127 goes in C. #/
export fn abk(op : uint8, a : uint8, b : uint8, k : int32) -> uint32 {
    return kqtc.format.opcode.abc(op, a, b, cast<uint8>(k & 0xFF))
}

/# `op | A | Bx` (iABx, Bx in 0..65535). #/
export fn abx(op : uint8, a : uint8, bx : uint32) -> uint32 {
    return cast<uint32>(op) | (cast<uint32>(a) << 8) | ((bx & 0xFFFF) << 16)
}

/# `op | A | sBx` (iAsBx, sBx in -32767..32768 stored as sBx + 32767). #/
export fn asbx(op : uint8, a : uint8, sbx : int32) -> uint32 {
    return kqtc.format.opcode.abx(op, a, cast<uint32>(sbx + 32767))
}

/# `op | Ax` (iAx, Ax in 0..16777215). #/
export fn ax(op : uint8, value : uint32) -> uint32 {
    return cast<uint32>(op) | ((value & 0xFFFFFF) << 8)
}

export fn word_op(w : uint32) -> uint8 { return cast<uint8>(w & 0xFF) }
export fn word_a(w : uint32) -> uint8 { return cast<uint8>((w >> 8) & 0xFF) }
export fn word_b(w : uint32) -> uint8 { return cast<uint8>((w >> 16) & 0xFF) }
export fn word_c(w : uint32) -> uint8 { return cast<uint8>((w >> 24) & 0xFF) }
/# C as the signed constant of iABk. #/
export fn word_k(w : uint32) -> int32 {
    var c : int32 = cast<int32>((w >> 24) & 0xFF)
    if c >= 128 {
        return c - 256
    }
    return c
}
export fn word_bx(w : uint32) -> uint32 { return (w >> 16) & 0xFFFF }
/# Bx as the signed immediate of iAsBx. #/
export fn word_sbx(w : uint32) -> int32 { return cast<int32>((w >> 16) & 0xFFFF) - 32767 }
export fn word_ax(w : uint32) -> uint32 { return (w >> 8) & 0xFFFFFF }
"""


def render_c_header():
    """include/kqvm/opcode.h: the enum and the per-opcode form table."""
    lines = ["/* Copyright (c) 2026 Koloq contributors", " * SPDX-License-Identifier: MIT OR Apache-2.0 */",
             "/* GENERATED by vm/tools/gen_opcodes.py -- do not edit. The opcode table",
             " * (doc/format/opcodes.md). Forms: 0 iABC, 1 iABk (C signed), 2 iABx, 3 iAsBx, 4 iAx. */",
             "#ifndef KQVM_OPCODE_H", "#define KQVM_OPCODE_H", "#include <stdint.h>", "",
             "enum kqvm_op {"]
    names = {}
    for fam, first, entries in FAMILIES:
        lines.append(f"    /* {fam} */")
        for i, (mn, typed, form, ops, doc) in enumerate(entries):
            lines.append(f"    KQVM_OP_{typed} = 0x{first + i:02X},")
            names[first + i] = (mn, typed, form, ops)
    lines += ["};", "", "enum kqvm_op_form { KQVM_FORM_ABC = 0, KQVM_FORM_ABK = 1, KQVM_FORM_ABX = 2, KQVM_FORM_ASBX = 3, KQVM_FORM_AX = 4 };",
              "", "typedef struct kqvm_op_sig { uint8_t valid; uint8_t form; const char* mnemonic; const char* name; const char* operands; } kqvm_op_sig_t;",
              "", "#ifdef KQVM_OPCODE_TABLE", "static const kqvm_op_sig_t kqvm_op_sig[256] = {"]
    forms = {"iABC": 0, "iABk": 1, "iABx": 2, "iAsBx": 3, "iAx": 4}
    for op in range(256):
        if op in names:
            mn, typed, form, ops = names[op]
            lines.append(f'    [0x{op:02X}] = {{ 1, {forms[form]}, "{mn}", "{typed}", "{ops}" }},')
    lines += ["};", "#endif", "", "#endif /* KQVM_OPCODE_H */"]
    return "\n".join(lines) + "\n"


def render_koloq():
    """toolchain/kqtc/format/opcode/opcode.kq: the same table for the tools
    (kqa, kql, kqdis, the compiler's emitter), as a padded string
    constant like kqtc.format.opcode's, plus the codec of the 32-bit words."""
    names = {}
    for fam, first, entries in FAMILIES:
        for i, (mn, typed, form, ops, doc) in enumerate(entries):
            names[first + i] = (mn, typed, form, ops)
    forms = {"iABC": "C", "iABk": "k", "iABx": "B", "iAsBx": "S", "iAx": "X"}
    mw, tw, ow = 24, 12, 8
    rec = mw + 1 + tw + 1 + 1 + 1 + ow
    rows = []
    for op in range(256):
        if op in names:
            mn, typed, form, ops = names[op]
            assert len(mn) <= mw and len(typed) <= tw and len(ops) <= ow, (mn, typed, ops)
            rows.append(f'    "{mn.ljust(mw)} {typed.ljust(tw)} {forms[form]} {ops.ljust(ow)}" +')
        else:
            rows.append(f'    "{" " * rec}" +')
    rows[-1] = rows[-1].rstrip(" +")
    table = "\n".join(rows)
    body = TEMPLATE_KOLOQ.replace("@TABLE@", table).replace("@RECORD@", str(rec)).replace("@MW@", str(mw)).replace("@TW@", str(tw)).replace("@OW@", str(ow))
    return body


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "--c-header":
        sys.stdout.write(render_c_header())
        return
    if len(sys.argv) > 1 and sys.argv[1] == "--koloq":
        sys.stdout.write(render_koloq())
        return
    out = []
    out.append("# The opcode table\n")
    out.append("**Generated by `vm/tools/gen_opcodes.py`. Do not edit: edit the generator.**\n")
    out.append("Operands: `s` a slot of the frame, `k` a signed 8-bit constant, `K` a constant index, `f` a function index, `m` a method (`callm`: its vtable slot in `Bx`; an actor call: a `K[]` index in `B`, whose value the linker writes), `N` a native id, `g` a global index, `F` a field index, `t` a type (a `K[]` index; `narrow` holds the type id itself in `C`), `J` a jump offset (8-bit in `C`, 16-bit in `sBx`), `n` a count, `T` a try index. The assembler's mnemonic is generic; the typed opcode is chosen from the slots' types (`add` → `ADDI`, `ADDL`, `ADDF`). Forms: `doc/format/kqx.md`.\n")
    total = 0
    for name, first, entries in FAMILIES:
        out.append(f"\n## {name} — `0x{first:02X}`–`0x{first + len(entries) - 1:02X}` ({len(entries)})\n")
        out.append("| opcode | mnemonic | typed name | form | operands | does |")
        out.append("|---|---|---|---|---|---|")
        for i, (mn, typed, form, ops, doc) in enumerate(entries):
            out.append(f"| `0x{first + i:02X}` | `{mn}` | `{typed}` | {form} | `{ops}` | {doc} |")
        total += len(entries)
        nxt = first + len(entries)
    out.append(f"\n**{total} opcodes.** The families keep a reserve for their additions (the gaps between the ranges); super-instructions take theirs in the jumps' and calls' ranges.\n")
    # sanity: ranges must not overlap
    ends = []
    for name, first, entries in FAMILIES:
        for s_, e_ in ends:
            assert not (first <= e_ and first + len(entries) - 1 >= s_), f"overlap at {name}"
        ends.append((first, first + len(entries) - 1))
        assert first + len(entries) - 1 <= 0xFF
    sys.stdout.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
