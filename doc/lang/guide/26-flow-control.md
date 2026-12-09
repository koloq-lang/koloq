# 26. Flow Control

This chapter collects the statements that alter or terminate control flow: `break`,
`continue`, `return`, and the discard placeholder `_ =`. `throw`, `try` (also used as a
value) and `using` are in [Exceptions](37-exceptions.md).

## 26.1 `break`

`break` immediately exits the innermost enclosing loop.

```koloq
var value : int32 = 150
while ( value > 0 ) {
    if ( value < 100 )
        break
    value--
}
// value is 99
```

## 26.2 `continue`

`continue` skips the rest of the current iteration and proceeds with the next one.

```koloq
var total : int32 = 0
value = 20
while ( value > 0 ) {
    value--
    if ( value == 10 )
        continue
    total += value
}
// total is 180: 19 + 18 + ... + 0, without 10
```

Both act on the innermost loop; a labelled loop is left or continued from deeper inside by
naming it, `break outer` or `continue outer` ([24.5](24-loops.md#245-leaving-an-outer-loop)).

## 26.3 `return`

`return` exits a function. In a function with a return type, it must provide a value of
that type; in a `void` function (no `-> Type`), it may be used with no value.

```koloq
fn addition(a : int64, b : int64) -> int64 {
    return a + b
}

fn do_nothing() {
    return                 // no value
}
```

In a generator function, `return` ends the iterator (see [Iterators](14-iterators.md)).

## 26.4 The Discard Placeholder `_ =`

When you call a function for its side effects and want to ignore its return value, assign
it to the discard placeholder `_`.

```koloq
fn discard_test() {
    _ = addition(3, 4)     // ignore the result
}
```

`_` is also used in tuple destructuring to ignore elements (see [Tuples](10-tuples.md)):

```koloq
fn split() {
    var t : tuple<int32, bool> = (7, true)
    var g_num : int32
    var g_flag : bool
    (g_num, _) = t
    (_, g_flag) = t
}
```

## 26.5 Call Statements

A function call may stand alone as a statement when its result is not needed (and the
function returns nothing). For functions returning a value, use `_ =` to discard
explicitly.

```koloq
fn do_something() {
}

fn main() {
    do_something()         // call statement (void function)
    _ = addition(3, 4)     // discard a returned value
}
```

## 26.6 Increment / Decrement and Compound Assignment

Although not strictly control flow, these statement forms commonly appear in loop bodies
(see [Arithmetic & Bitwise Operators §19.6](19-arithmetic-bitwise-operators.md)):

```koloq
var value_a : int32 = 1
var value_b : int32 = 2
value_a++
value_a--
value_a += value_b + 1
value_a -= value_b - 1
```
