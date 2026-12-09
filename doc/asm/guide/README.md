# NXA User Guide

## Koloq Assembly Language — Complete Reference

---

## About This Guide

This guide is the reference of **NXA (Koloq Assembly)**, the assembly language of the
**Koloq Virtual Machine**.

NXA source files (`.kqa`) are assembled by `kqa` into object files (`.kqo`), linked by `kql`
into executables (`.kqx`), static libraries (`.kqs`) or dynamic libraries (`.kqd`), run by
`kqvm`, disassembled by `kqdis` and debugged with `koloq-dbg`:

```
   .kqa  ──kqa──▶  .kqo  ──kql──▶  .kqx / .kqs / .kqd  ──kqvm──▶  run
 (source)       (object)        (executable / library)
```

An NXA program is a set of functions. Each function works in a frame of typed slots: its
parameters, its locals and its temporaries `r0` … `r255`. Instructions are generic (`add`,
`jlt`, `mov`) and the assembler chooses the typed operation from the slots' types. Calls
pass their arguments in the slots that follow the destination. The language covers the
whole machine: classes and virtual methods, structs held by value, arrays and strings,
exceptions, actors, native functions, dynamic libraries and the foreign function interface.

The high-level language is described in the [Koloq User Guide](../../lang/guide/README.md);
the binary formats in [`doc/format`](../../format/kqx.md).

---

## Table of Contents

### Part I — Foundations
1. [Introduction](01-introduction.md)
2. [Program Structure](02-program-structure.md)
3. [Frames and Slots](03-frames-and-slots.md)
4. [Data Types and Global Variables](04-data-types.md)
5. [User-Defined Types](05-user-defined-types.md)

### Part II — Functions
6. [Functions](06-functions.md)
7. [Slot Types and Typed Instructions](07-slot-types.md)
8. [Blocks](08-blocks.md)

### Part III — Instructions
9. [Move Operations](09-move-operations.md)
10. [Arithmetic Operations](10-arithmetic-operations.md)
11. [Bitwise Operations](11-bitwise-operations.md)
12. [Comparison Operations](12-comparison-operations.md)
13. [Control Flow](13-control-flow.md)
14. [Calls](14-calls.md)

### Part IV — Data Structures
15. [Objects and Fields](15-objects-and-fields.md)
16. [Arrays](16-arrays.md)
17. [Strings](17-strings.md)

### Part V — Runtime
18. [Exception Handling](18-exception-handling.md)
19. [Actors and Concurrency](19-actors-concurrency.md)
20. [Native Functions and System Calls](20-native-functions-and-system-calls.md)

### Part VI — Interoperability
21. [Dynamic Libraries](21-dynamic-libraries.md)
22. [Foreign Function Interface (FFI)](22-foreign-function-interface.md)

### Part VII — Toolchain and Binary Formats
23. [Tools (`kqa`, `kql`, `kqvm`, `kqdis`, `koloq-dbg`)](23-tools.md)
24. [File Formats](24-file-formats.md)
25. [Linking and Linker Directives](25-linker-directives.md)

### Part VIII — Complete Examples
26. [Examples](26-examples.md)

### Appendices
- [Appendix A — Opcode Reference](appendix-a-opcode-reference.md)
- [Appendix B — Quick Reference](appendix-b-quick-reference.md)
- [Appendix C — Grammar](appendix-c-grammar.md)
- [Appendix D — Assembler Diagnostic Codes](appendix-d-error-codes.md)

The linker `kql`, its command line and its diagnostic codes (`KQL-…`): [its specification](../../tools/spec/kql.md).

---

## Conventions Used in This Guide

- Mnemonics are lowercase in code (`mov`, `callk`); the typed operations the assembler
  chooses are uppercase (`MOVE`, `ADDI`, `CALLK`).
- Directives start with a dot (`.text`, `.fn`, `.local`, `.frame`, `.block`, `.end`).
- A slot is a name (a parameter or a local) or `r<k>`; `(T)` before an operand states its
  type.
- Fields are written `[p.x]` or `(T) [p + d]`, globals `[g]`.
- Comments start with `;` and run to the end of the line.
- The complete programs are assembled, linked and run as shown in
  [1.2](01-introduction.md#12-a-first-program); the output under a program is what it prints.
