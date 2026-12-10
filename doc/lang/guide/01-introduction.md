# 1. Introduction

Koloq is a statically typed, compiled programming language designed for the Koloq
ecosystem. It combines a modern, expressive syntax with a strong type system,
immutability by default, and first-class support for object-oriented and generic
programming. Programs are compiled to **KQA** assembly and executed on the **Koloq
Virtual Machine (VM)**, which provides garbage collection, exception handling, and
dynamic library loading.

## 1.1 Position in the Koloq Ecosystem

Koloq is composed of several layers:

| Layer | Description | File extensions |
|-------|-------------|-----------------|
| **Koloq** | High-level source language (this guide) | `.kq` |
| **KQA** | Koloq Assembly, the textual low-level language | `.kqa` |
| **Object / Libraries** | Compiled, not-yet-linked artifacts and libraries | `.kqo`, `.kqs`, `.kqd` |
| **Executable** | Linked program runnable by the VM | `.kqx` |
| **Koloq VM** | Runtime that executes the bytecode | — |

The `kqc` compiler translates `.kq` files into KQA, then assembles and links them into
an executable (`.kqx`) or a module library (`.kqs` static / `.kqd` dynamic).

## 1.2 Key Features

- **Static typing** with powerful type inference.
- **Immutability by default**: bindings and function arguments are immutable unless
  explicitly marked mutable.
- **Rich type system**: primitives, `array`, `tuple`, `map`, `variant`, `pointer`,
  function types, `iterator`, plus user-defined `struct`, `enum`, and `class`.
- **Generics** for functions, structs, classes, interfaces and typedefs.
- **Object-oriented programming**: classes, single and multiple inheritance,
  virtual/override methods, access modifiers, and operator overloading.
- **Extensions**: add methods to existing types, including primitives and generics.
- **Exceptions**: `try`/`catch`/`else`/`finally` with `throw`.
- **Sum types** (`typedef Shape variant<struct Circle {...}, ...>`) and complete **pattern
  matching** via `match`.
- **Compile-time and runtime type reflection** with `is` and `isfrom`.
- **Formatted strings** with Python-like format specifiers.
- **Interoperability** with native VM functions and external symbols via annotations.

## 1.3 A First Program

Every executable program declares its name with the `program` keyword and provides a
`main` function as its entry point.

```koloq
program hello

import io

fn main() {
    io.println("Hello, Koloq!")
}
```

Compile and produce an executable:

```bash
kqc hello.kq --kqx hello.kqx
```

## 1.4 File Extensions Reference

| Extension | Description |
|-----------|-------------|
| `.kq` | Koloq source file |
| `.kqa` | KQA assembly source file |
| `.kqo` | Object file (compiled, not linked) |
| `.kqx` | Executable file |
| `.kqs` | Static library / module |
| `.kqd` | Dynamic library / module |

## 1.5 How to Read This Guide

To learn the language by building one application step by step, with each tool of the
toolchain, start with the [tutorial](../tutorial/README.md); this guide is where its steps
lead for more.

Newcomers should read Parts I–III in order to understand program structure, variables,
and the core type system. Parts IV–VIII cover user-defined types, expressions, control
flow, functions, and object-oriented programming. Parts IX–XI cover error handling,
modules, interoperability, and the standard library. The appendices provide reference
material (grammar, keywords, operator precedence, and format specifiers).
