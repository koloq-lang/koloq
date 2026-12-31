# 30. Argument Mutability

Koloq applies **immutability by default** to function arguments. A parameter is
read-only inside the function unless it is explicitly marked mutable with `var`.

## 30.1 Immutable Arguments (Default)

By default, parameters cannot be reassigned within the function body. They can be read
freely.

```koloq
fn add(x: int8, y: int8) -> int8 {
    return x + y       // reading immutable args is OK
}
```

Attempting to reassign an immutable parameter is a compile error.

## 30.2 Mutable Arguments with `var`

Prefix a parameter with `var` to allow reassignment inside the function. Assigning the
parameter changes the function's own binding only, never the caller's variable. For a
value type (a number, a struct, a tuple) the parameter is a copy, so nothing the
function does reaches the caller. For a reference type (an array, a map, an object), the
parameter shares the caller's value: writing an element or a field, or calling
`append`, changes what the caller sees.

```koloq
fn increment(var n: int8) -> int8 {
    n = n + 1          // OK: n is mutable
    return n
}
```

A struct given to a `var` parameter is such a copy: a field assigned through the
parameter is a field of the copy. A function that assigns one and never reads the
parameter would lose what it wrote, and is refused (`KQC-E378`):

```koloq no-check
struct Status { ok : int32, fail : int32 }

fn add_status(var total : struct Status, ok : bool) {
    if ok { total.ok += 1 } else { total.fail += 1 }
    // error[KQC-E378]: A field of the var parameter 'total' is assigned, and 'total' is never read ...
}
```

Return the struct, and let the caller assign it -- or make `Status` a class, which the
function and its caller share:

```koloq
struct Status { ok : int32, fail : int32 }

fn add_status(total : struct Status, ok : bool) -> struct Status {
    var next = total
    if ok { next.ok += 1 } else { next.fail += 1 }
    return next
}

fn show() {
    var total : struct Status = { ok: 0, fail: 0 }
    total = add_status(total, true)
    total = add_status(total, false)
    io.println("{total.ok} {total.fail}")   // 1 1
}

show()
```

The array, the map or the object a field of the struct holds is shared, as a parameter of
that type would be: `total.codes.append(200)` reaches the caller's array, while
`total.codes = [200]` gives the copy another array.

## 30.3 Explicitly Immutable Arguments with `val`

You may also annotate a parameter with `val` to emphasize immutability (the default). It
documents intent and is equivalent to the default behavior.

```koloq
fn calculate(val base: int8) -> int8 {
    val doubled : int8 = base * 2
    var result : int8 = doubled
    result = result + 1
    return result
}
```

## 30.4 Multiple Mutable Arguments

Each parameter that needs mutation must be individually marked `var`.

```koloq
fn swap(var a: int8, var b: int8) {
    val temp : int8 = a
    a = b
    b = temp
}
```

## 30.5 Mutable Loop Parameters

The `var` modifier also applies to parameters used as loop counters or accumulators.

```koloq
fn function_while(var value : int32) {
    while ( value > 0 ) {
        value--
    }
}
```

## 30.6 Relationship to Mutating Methods

Inside classes, the same principle governs whether a method may mutate `self`: a method
is non-mutating by default and must be marked with the `var` suffix to modify instance
state. See [Mutating Methods](35-mutating-methods.md).

## 30.7 Mutating a Field Through a Parameter

Immutability covers not just reassignment but **mutation of a field through** an
immutable binding. If a parameter is not `var`, you may neither reassign it nor modify
one of its fields:

```koloq no-check
fn bump(b: Box) {
    b = Box() // error: Cannot reassign immutable variable 'b'
    b.value += 1 // error: Cannot modify a field of immutable variable 'b' (mark it 'var')
}
```

```koloq
class Box {
    var value : int32 = 0

    fn init() {}
}

fn bump(var b: Box) {
    b.value += 1 // OK: b is mutable
}
```

Calling a **mutating method** on the parameter is a modification too: `b.reset()`,
where `reset` is declared `var`, needs `var b` (see
[Mutating Methods](35-mutating-methods.md), §35.6).

This applies uniformly to **actor message handlers**, which are ordinary methods: a
handler that mutates a reference argument must declare it `var`. Note this is
independent of how the caller passed the argument (`mov` / `clone`) — see
[Data Passing, `mov` & `clone`](42-data-passing-move.md).

## 30.8 What a `var` Parameter May Be Given

A `var` parameter of an array, a map, an instance or a struct holding one changes what the
caller holds. So its argument must be something the caller may change: a `var` variable, a
`var` parameter, a `var` attribute from a `var` method. A `val`, a constant, a parameter
that is not `var`, an element of a `val` array, a `val` attribute, or `self` in a method that
is not `var` is refused (`KQC-E326`), with what to declare `var`:

```koloq no-check
fn fill(var xs : array<int32>) {
    xs.append(9)
}

fn main() {
    val fixed : array<int32> = [1]
    fill(fixed)   // error[KQC-E326]: 'fixed' cannot be changed ... declare 'fixed' with `var`, or give a `clone`
}
```

Give a copy when the caller's value must stay as it is, a literal or what a call returns
when nobody else holds it:

```koloq
fn fill(var xs : array<int32>) {
    xs.append(9)
}

fn show() {
    val fixed : array<int32> = [1]
    var copy : array<int32> = clone fixed
    fill(copy)
    io.println("{fixed.len()} {copy.len()}")   // 1 2
    var open : array<int32> = [1]
    fill(open)
    io.println(cast<string>(open.len()))       // 2
}

show()
```

A number, a `string` or a struct of values is copied: it may be given to a `var` parameter
from anywhere. The rule holds for a function of a library, whose metadata says which of its
parameters are `var`.

## 30.9 A `var` Copy of a Name Is the Same Object

`var x = p` does not copy the object `p` holds: it gives it a second name. When `p` is a
parameter that is not `var`, a `val`, a `val` attribute or `self` in a method that is not
`var`, and its type holds references -- an instance, a map, a struct holding one -- changing
the object through `x` changes what the caller was told would not change. A field
assigned through `x`, a `var` method called on it, or `x` given to a `var` parameter is
refused (`KQC-E344`):

```koloq no-check
class Request {
    var url : string = ""

    fn init() {}
}

fn send(request : Request) {
    var req : Request = request
    req.url = "https://example.org"   // error[KQC-E344]: 'req' holds what the caller gave to 'request' ...
}
```

The message says the two ways out. When the function is meant to change the caller's
object, say so: declare the parameter `var` -- the caller then gives a `var` (§30.8). When
the caller's object must stay as it is, take a copy, and change the copy:

```koloq
class Request {
    var url : string = ""

    fn init() {}
}

fn complete(var request : Request) {
    request.url = request.url + "/index.html"
}

fn sent(request : Request) -> string {
    var req : Request = clone request
    req.url = "https://example.org"
    return req.url
}

fn show() {
    var r : Request = Request()
    r.url = "https://koloq.org"
    complete(r)
    io.println(r.url)              // https://koloq.org/index.html
    io.println(sent(r))            // https://example.org
    io.println(r.url)              // https://koloq.org/index.html
}

show()
```

What does not change the object is allowed: a `var` that is only read, a traversal or a
swap that changes only what the variable names (`cur = cur.next`), a constructor or a
setter that stores its parameter in a `var` attribute, a variable given another value
before it changes it, and a struct copy changing its own fields (a struct is copied, an
instance it holds is not). A `string` never changes in place, and an array is not covered.

The compiler follows each function on its own, in the order its statements are written.
It does not see an object a constructor stores and another method changes, what a
function returns (even its own parameter), an element taken out of a collection by a call
or a loop, nor what an accessor method gives (spec 7.2 rule 6).
