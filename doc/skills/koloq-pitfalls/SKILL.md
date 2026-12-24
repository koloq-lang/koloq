---
name: koloq-pitfalls
description: The mistakes agents make most often in Koloq, each with the wrong form, what happens (the compiler's code, or a silent wrong result) and the right form - strings and interpolation, mutability, return values, constructors, exceptions, integers, actors and await, lambdas, collections, structs that copy, modules, and the toolchain. Read once per session before writing Koloq code, and when a compiler error or a result looks surprising.
---

# Errors not to make in Koloq

Each entry was checked on the toolchain `1.0.0-rc.1`. **Silent** marks the dangerous
ones: the program compiles and does something else.

## Strings

1. **A `{` in a string literal starts an interpolation.** **Silent.**
    `"{\"a\": 1}"` prints `a` (the text `"a"` formatted with the spec ` 1`).
    Write literal braces doubled: `"{{\"a\": {n}}}"` gives `{"a": 7}`. JSON, CSS and
    templates in string literals all need it.
2. **Strings cannot change in place.** `s[0] = 'x'` is `KQC-E241`: build a new string
    (`+`, `substring`, `text.StringBuilder`).
3. **Escapes**: `\n \r \t \\ \' \" \0 \e \b \f \a \v`, `\xHH` from `\x00` to `\x7f` only
    (a string is text: `"\x80"` is `KQC-E006`), and `\u` for a code point.

## Values, mutability, calls

4. **A result must be used.** Calling a function that returns a value as a statement is
    `KQC-E263`: write `_ = f(x)` to discard it on purpose.
5. **Parameters are immutable unless declared `var`**: `fn bump(b : Box) { b.v += 1 }` is
    `KQC-E241 Cannot modify a field of immutable variable 'b'`; write `fn bump(var b : Box)`.
    An object or array passed to a `var` parameter is the caller's: changes are seen, so
    it must be a place the caller may change -- a `val`, a parameter that is not `var` or
    `self` in a method that is not `var` is refused (`KQC-E326`); declare it `var`, or pass
    `clone x`.
6. **A method that changes `self` is `var`**: `fn add(k : int32) var { ... }`; without it,
    `KQC-E241 Cannot modify 'self' in non-var method`.
7. **A class needs a constructor**: `fn init() { }` even when every field has a default
    (`KQC-E271`); a subclass's `init` calls `super.init()`.
8. **`const` is for scalars.** `const xs = [1, 2]` is `KQC-E222`: use `val`.
9. **A condition is a `bool`.** `if n { }` with an integer `n` does not compile; write
    `if n != 0 { }`.
10. **A struct that holds an array is copied deeply on assignment.** **Silent** if you
    expect sharing: after `var b = a`, `b.items.append(2)` leaves `a.items` unchanged.
    A parameter is the exception: a struct given to a `var` parameter shares its arrays,
    so `s.items.append(2)` in the function reaches the caller. A
    class instance is shared by reference. Choose a class when several places must see
    the same data, and mind the cost of copying big structs in loops.
11. **Without `virtual`, there is no dynamic dispatch.** **Silent.** A method redefined in
    a subclass without `virtual` in the base and `override` in the subclass is chosen by the
    static type: `var b : Base = Derived()`, then `b.who()` runs `Base.who`. Mark the base
    method `virtual` and the redefinition `override`.
12. **Some mutating calls return a value** that must be used or discarded:
    `_ = m.remove(k)`, `_ = xs.pop()`, `_ = xs.remove_value(v)`.

## Numbers

13. **Narrow integers wrap.** **Silent.** An `int8` holding 127, plus 1, is -128; every
    integer operation wraps in its type's width. Use `int32`/`int64` unless the width is
    the point.
14. **`uint64` does not mix** with signed types in arithmetic (`KQC-E210`): convert one side
    explicitly with `cast<...>`.
15. **Integer division by zero throws** `DivisionByZeroException`; `%` on floats is `fmod`.
16. **`enum | enum` is an integer**, not an enum value (there is no type of flag sets).
17. **Ranges exclude their end**: `for var i in 0..4` gives 0, 1, 2, 3.

## Exceptions

18. **Do not invent exception classes.** There is no `ValueException` or
    `ArgumentException`: the standard ones are in `root` (`OutOfBoundException`,
    `KeyNotFoundException`, `DivisionByZeroException`, `TypeCastException`...). For your
    own errors, define one:
    ```koloq
    export class ParseException extends Exception {
        fn init(message : string) {
            super.init()
            self.message = message
        }
    }
    ```
19. **`m[k]` on a missing key throws** `KeyNotFoundException`: use `m.contains(k)` or
    `m.get_or(k, default)`.

## Functions and lambdas

20. **Lambdas capture by value**: they see a snapshot and cannot reassign an outer
    variable. A lambda without parameters is written `|| { 5 }`.
21. **A lambda of one expression gives its value; one of statements returns it with `return`
    and declares its result type**: `| x : int32 | { x * 2 }` is a `fn(int32) -> int32`;
    `| x : int32 | -> int32 { val y = x * 3; return y }` needs its `-> int32` (`KQC-E242`
    without it); a last line `y + 1` in such a body is refused (`KQC-E101`).
22. **`arr.sort()` sorts in the order of `<`**; another order is `arr.sort_by(cmp)`, with a
    comparator `fn(T, T) -> enum Ordering`. The `sort` module has both forms: `sorted`,
    `sort_in_place`, `binary_search`, `is_sorted`, `min`, `max`, and `sorted_by`,
    `sort_in_place_by`, `binary_search_by`, `is_sorted_by`, `min_by`, `max_by` (comparators
    `asc_int`, `desc_int`, `asc_float`, `desc_float`). **There is no `sort.sort(a)`**: write `a.sort()`
    or `sort.sort_in_place(a)` (`sort.sorted(a)` for a sorted copy). `sort.sort(a)` is
    `KQC-E204` (no member `sort`), with the hint `a.sort()`.

## Actors

23. **There is no `=>` nor `~>` call operator.** Write `var x = await a.m()`, `await a.m()`,
    `var f = async a.m()`; code that uses an arrow does not compile.
24. **`var x = a.m()` on an actor is an error** (`KQC-E299`): a reply needs `await`. On `self` it is
    the opposite: `self.m()` is a direct call, `var x = self.m()` is right and `await self.m()`
    is `KQC-E297`; `self().m()` is a message to itself.
25. **`await` is never inside an expression** (`KQC-E100`): `var v = await a.m()`, then use `v`.
26. **`all_responses` / `first_response` need `await`** (`KQC-E297`), and `first_response`
    returns the first future **of the array**, not the fastest.
27. **Arrays, maps and objects cross with `mov` or `clone`** (`KQC-E295`); strings, values
    and literals cross as they are. After `mov x`, `x` is unusable (`KQC-E250`). `mov` in an
    ordinary call is an error.
28. **An actor is created with `spawn<T>()`**, never `T()`; a method that changes its fields
    is `var`.
29. **`onBeforeMessage` / `onAfterMessage` wrap ordinary messages only**, never the
    lifecycle hooks (`onStart`, `onStop`, `onTimer`...), and their `method` is the compiled
    name, `Logger@work`, not `work`. An `onBeforeMessage` that raises fails the message:
    the handler does not run, `onAfterMessage(method, false)` does.

## Modules and packages

30. **A submodule is used by its full name**: after `import encoding.json`, write
    `encoding.json.parse(...)`; `json.parse` is `KQC-E204 Identifier 'json' is not defined`.
    A shorter name is an import alias: `import encoding.json as js`, then `js.parse(...)`.
31. **A `module` never defines `main`** (`KQC-E204 A module has no 'main' function`): the
    program file has it.
32. **A test's `main` returns the runner's status.** **Silent.** With `fn main()` (no
    result), the test program exits 0 and `koloq test` reports `ok` even when assertions
    failed: write `fn main() -> int32 { ... return runner.run_and_report() }`. Tests also
    need the library target (`targets = ["kqx", "kqs"]`).
33. **Never hand-edit `koloq.lock`**; after changing a path dependency's sources, run
    `koloq lock`.
34. **`in` on an array of variants converts nothing** (`KQC-E210`): what is looked for is a
    variant of the array's type or a value of one of its member types exactly; an `int8` is
    not looked for among `int32` members: `cast<int32>(k) in xs`.

## Toolchain

35. **`KOLOQ_STD_LIB`, when set, must point at the toolchain's `lib/`**, or every build
    fails on `root` (`KQC-E301`). An installed toolchain sets it itself when it is unset.
36. **`kqc` alone writes into `./output/`** and ignores `koloq.toml`; use `koloq build`.
37. **Two toolchains on one machine**: check `koloq --version` when a construct the guide
    documents is rejected as unknown; an older toolchain earlier on `PATH` is the usual cause.
38. **Never guess an API from another language.** `len()`, `append`, `starts_with`,
    `split`, `get_or`... exist; many look-alikes do not. Look the name up in
    `doc/stdlib/` before using it.

## Interfaces

39. **`x is Shape` on an interface is an error** (`KQC-E321`): no object's class *is* an
    interface; `x isfrom Shape` tests whether its class holds it.
40. **A class does not redefine an extension on its interface** (`KQC-E325`): a method each
    class gives its own is declared in the interface. A library's class that does it anyway
    is warned at the call (`KQC-W004`): through the class its method runs, through the
    interface the extension.
