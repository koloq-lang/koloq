# 4. Declarations & Immutability

Koloq provides three binding keywords — `var`, `val`, and `const` — and follows the
principle of **immutability by default**. This chapter explains how to declare bindings,
how mutability works, and how type inference applies.

## 4.1 `var` — Mutable Binding

A `var` introduces a mutable binding that may be reassigned.

```koloq
var b : int8 = 10
b = 20            // OK: var can be reassigned
```

## 4.2 `val` — Immutable Binding

A `val` introduces an immutable binding. It must be initialized and cannot be reassigned
afterward.

```koloq
val a : int8 = 5
// a = 6          // error: val cannot be reassigned
```

Nothing reached through a `val` changes either: not an element, not a field, and it is not
given to a `var` parameter that could change it (see [§30.8](30-argument-mutability.md#308-what-a-var-parameter-may-be-given)).

`val` supports type inference:

```koloq
val inferred_int = 42          // int32
val inferred_string = "hello"  // string
```

## 4.3 `const` — Compile-Time Constant

A `const` is an immutable value known at compile time. Constants can be used wherever a
constant expression is required (for example, array sizes or default argument values).
A `const` holds a number, a boolean, a character, a string, or a tuple of them whose items
may also be lists (`const PAIR = ([1, 2], "x")`): an array is not a constant
(`const A : array<int32, 3>` is refused, `KQC-E222`); a `val` of a module holds one.

```koloq
const PI : float32 = 3.14
const MAX : int8 = 10
```

Constants participate in constant folding. The compiler evaluates constant expressions at
compile time:

```koloq
const a : int8 = 1 + 2 * 3      // evaluated to 7 at compile time
const b : int8 = (1 + 2) * 3    // evaluated to 9
```

A folded integer must fit the type the constant gets — declared, or inferred (`int32`
at least for an integer) — and, on the way, 64 bits: from the smallest `int64` to the
largest `uint64`. Anything else is a compile-time error, never a value wrapped in
silence. (At run time, integer arithmetic on variables wraps, as described in §19.)

```koloq no-check
const c : int8 = 100 + 100      // error: constant value 200 does not fit in int8
const d = 100 + 100             // 200, an int32
const e = 1 << 40               // error: does not fit in int32 (the inferred type)
const f : int64 = 1 << 40       // 1099511627776
const g = 1 << 70               // error: integer constant overflow (above 64 bits)
const h : uint64 = 5
const i = 1 - h                 // error: constant value -4 does not fit in uint64
```

What counts is the value, not the type the operation computed in: a folded constant
goes into a narrower type as a literal of its value would. This holds for a variable
initialised by a constant expression too.

```koloq
const j : uint8 = 200 + 55      // 255: fits, although the sum is computed as an int16
const k : float32 = 1.5 + 1.5   // 3.0, computed as a float64
var n : uint8 = 250 + 5         // 255
```

```koloq no-check
const o : uint8 = 200 + 56      // error: constant value 256 does not fit in uint8
```

### What the compiler knows of a declaration

Only what cannot change is known when the program is compiled: a literal, a `const`,
and a `val` of a module or a `static val` of a class, which keep the value they are
declared with. Their values are folded into the expressions that use them, and checked:
an index outside a `val` array is refused.

A `var` has its type, and a value when the program runs — wherever it is declared: in a
module, in a class, in a function. The value written at its declaration is only its
first one.

```koloq
var g : array<int32, 0> = [1]
val fixed : array<int32, 0> = [1, 2]

fn main() {
    g.append(2)
    var second = g[1]        // 2: read when the program runs
    // var third = fixed[2]  // error: Index out of range (a `val` cannot change)
}
```

An attribute of an instance is given its value by a constructor, even when it is
declared `val`: it is known when the program runs. So is the address a pointer holds,
`val` or not: what reading a pointer gives depends on its type alone (§13.1). And so is
the type a `var` of a variant type holds: a cast reads its value (§12.3).

## 4.4 Type Annotations and Inference

A declaration may specify a type with `: Type` or let the compiler infer it from the
initializer.

```koloq
var x : int32 = 1     // explicit type
var y = 42            // inferred type
val z = "hello"       // inferred string
```

When a type is given, the initializer must be assignable to it. When no type is given,
the type is inferred from the initializer expression. (See
[Conversions](08-conversions.md) for how numeric literals are typed during inference.)

## 4.5 Multiple Declarations

Several bindings can be introduced in a single statement, separated by commas.

```koloq
val x: int8 = 1, y: int8 = 2, z: int8 = 3
```

## 4.6 Uninitialized Declarations

A `var` may be declared without an initializer; it is zero-initialized according to its
type. `val` and `const` must be initialized.

```koloq
var y : float32        // zero-initialized
var max2 : int8        // zero-initialized
```

The zero value of each type:

| Type | Zero value |
|---|---|
| numbers, `char` | `0` |
| `bool` | `false` |
| `string` | `""` |
| `pointer<T>`, function types | `nil` |
| `array<T, N>`, `map<K, V>` | a fresh, empty container (all `N` elements zeroed for a fixed array) |
| `struct`, `tuple`, `variant` | every member zero-initialized in place |
| class, interface | `nil`, the null reference: create the object with its constructor before use |
| an actor reference | `nil`, which designates no actor: assign it from `spawn` before use; a message sent to `nil` raises `ActorException` |

A local declared inside a loop body is zero-initialized again on every pass.

An array or map **nested** in another value — a struct field, a tuple element, the
elements of an array — is not created by the zero value: it is a null reference. A
`var` whose zero value would leave one unallocated must therefore be initialized
explicitly; the compiler rejects the declaration otherwise:

```koloq no-check
struct Buffer {
    size : int32,
    data : array<uint8, 16>
}

var b1 : struct Buffer                          // error: holds a nested array
var b2 : struct Buffer = { size: 0, data: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0] }  // ok
var b3 : struct Buffer = { size: 0, data: [] }  // error: [] for an array of a fixed size
```

The same holds for a class field of array or map type: assign it (typically in
`init`, `self.items = []`) before using it.

## 4.7 Immutability by Default

Beyond `val`/`var`, immutability is the default for **function arguments** and **class
methods** with respect to `self`:

- Function arguments are immutable unless prefixed with `var`.
- Methods cannot mutate `self` unless marked mutating with the `var` suffix.

```koloq
// Reading immutable args is OK
fn add(x: int8, y: int8) -> int8 {
    return x + y
}

// Mutable argument requires var
fn increment(var n: int8) -> int8 {
    n = n + 1
    return n
}
```

Argument mutability is detailed in [Argument Mutability](30-argument-mutability.md), and
mutating methods in [Mutating Methods](35-mutating-methods.md).

## 4.8 Scope

Bindings declared at the top level are global. Bindings declared inside a function or
block are local to that scope. Inner scopes may shadow outer names, including types.

```koloq
var a = 0          // global

fn sub() {
    var a = 1               // shadows global a
    var local = a + 2       // uses local a
    var g = global.a + 2    // explicitly access the global a
}
```

A local variable is used after its declaration only: reading it earlier in its block, or
in its own value, is an error (`KQC-E229`), even when a global of the same name exists —
inside the block, the name is the local's from the start:

```koloq no-check
var total = 10     // global

fn f() -> int32 {
    var x = total           // error: Variable 'total' is used before its declaration
    var total = 1
    var y = global.total    // OK: the global, explicitly
    return x + y + total
}
```

The `global` qualifier reaches a global symbol even when shadowed by a local one, and what
follows it reads or writes through that global: `global.origin.x = 0` changes a field of the
global `origin`, `global.items[0] = 1` an element of the global `items`. Inside
classes, `self` and `super` reach class and parent members respectively (see
[Inheritance](33-inheritance.md)).
