# 111. `func`

`func` provides functional utilities that complement [`iter`](56-iter.md) (lazy
sequence pipelines).

Koloq lambdas are **closures** — they capture the enclosing scope by value (see
[Lambdas §29.8](29-lambdas.md)) — so `func` provides the `functools`-style
**factories** `partial`, `compose`, `curry` that return a new function, the
**eager combinators** `pipe*` / `flip` / `repeat` / `negate` / `tap`, and the
`Memoizer` (a growing result cache). The `Partial` / `Composition` classes
do what `partial` and `compose` do, as objects with a `call` method.

```koloq
import func
```

## 111.0 Factories (return a new function)

```koloq no-check
func.partial(f: fn(A,B)->R, first: A) -> fn(B)->R          // partial(f, a)(b) == f(a, b)
func.compose(g: fn(A)->B, h: fn(B)->C) -> fn(A)->C         // compose(g, h)(x) == h(g(x))
func.curry(f: fn(A,B)->R) -> fn(A)->fn(B)->R               // curry(f)(a)(b) == f(a, b)
func.constant(value: R) -> fn(T)->R                        // always returns `value`
```

```koloq
fn add(a : int32, b : int32) -> int32 { return a + b }
fn inc(x : int32) -> int32 { return x + 1 }
fn double(x : int32) -> int32 { return x * 2 }

var add10 : fn(int32) -> int32 = func.partial<int32, int32, int32>(add, 10)
var r : int32 = add10(5)                                              // 15

var cadd : fn(int32) -> fn(int32) -> int32 = func.curry<int32, int32, int32>(add)
var cadd3 : fn(int32) -> int32 = cadd(3)
var t : int32 = cadd3(4)                                              // 7
```

```koloq
var pipeline : fn(int32) -> int32 = func.compose<int32, int32, int32>(inc, double)
var s : int32 = pipeline(4)                                           // double(inc(4)) = 10
```

Type arguments are explicit (as for every generic `func` helper).

## 111.1 Eager Combinators

```koloq no-check
func.identity(value: T) -> T

func.pipe2(value: A, first: fn(A)->B, second: fn(B)->C) -> C     // second(first(value))
func.pipe3(value: A, first, second, third) -> D
func.pipe4(value: A, first, second, third, fourth) -> E

func.flip(f: fn(A,B)->R, a: A, b: B) -> R                        // f(b, a)
func.repeat(f: fn(T)->T, value: T, times: int32) -> T            // f applied `times` times (<=0 → value)
func.negate(pred: fn(T)->bool, value: T) -> bool                 // not pred(value)
func.tap(value: T, side: fn(T)) -> T                             // runs side(value), returns value
```

Type arguments are explicit — inference over a chain of generic `fn` parameters
is not reliable:

```koloq
fn to_string(x : int32) -> string { return x.to_string() }
fn subtract(a : int32, b : int32) -> int32 { return a - b }

var label : string = func.pipe3<int32, int32, int32, string>(5, inc, double, to_string)  // "12"
var diff  : int32  = func.flip<int32, int32, int32>(subtract, 3, 10)                      // subtract(10, 3) = 7
```

Any function value works — a named function, a lambda, or a closure.

```koloq
var step : int32 = 3
var add_step : fn(int32) -> int32 = | x : int32 | -> int32 { x + step }   // a closure
io.println("{func.pipe2<int32, int32, int32>(1, add_step, add_step)}")       // 7
io.println("{func.repeat<int32>(| x : int32 | -> int32 { x * 2 }, 1, 10)}")    // 1024
io.println("{func.negate<int32>(| x : int32 | -> bool { x % 2 == 0 }, 3)}")   // true
```

## 111.2 `Partial` — Bind the First Argument

Prefer `func.partial` (§111.0). `functools.partial` for a two-argument function:

```koloq no-check
func.Partial<A, B, R>(f: fn(A,B)->R, first: A)
fn call(second: B) -> R                          // f(first, second)
```

```koloq
var p10 : func.Partial<int32, int32, int32> = func.Partial<int32, int32, int32>(add, 10)
io.println(p10.call(5).to_string())            // 15
```

## 111.3 `Composition` — `f` after `g`

```koloq no-check
func.Composition<A, B, C>(g: fn(A)->B, f: fn(B)->C)
fn call(x: A) -> C                               // f(g(x))
```

## 111.4 `Memoizer` — Cache Results

The stand-in for `functools.cache` / `lru_cache` (no eviction — the cache, a `map<K, V>`,
only grows; `get` stores into it, so the memoizer is held in a `var`). The key type is
`Hashable` and `Equatable`, as a key of `collections.Set` (55.5): a number, a string, a
class that declares `hash()` and `==`, or a struct whose fields are all both ([15.9](15-structs.md#159-structs-as-keys)):

```koloq no-check
func.Memoizer<K, V>(f: fn(K)->V)
fn get(key: K) var -> V     // runs f(key) once for a given key, cached thereafter
fn contains(key: K) -> bool
fn size() -> int32
fn clear() var
```

```koloq
fn compute_fib(n : int32) -> int64 {
    var a : int64 = 0
    var b : int64 = 1
    for var i in 0..n { var t : int64 = a + b; a = b; b = t }
    return a
}

var fib : func.Memoizer<int32, int64> = func.Memoizer<int32, int64>(compute_fib)
var a : int64 = fib.get(40)     // computed
var b : int64 = fib.get(40)     // cached
io.println("{a} {fib.size()}")    // 102334155 1
```

## 111.5 Limitations

- `pipe*` stops at four stages; nest for more.
- No type-changing `Pipeline` builder: chain `pipe*` calls instead.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/func/`](../demo/func/):
- [`main.kq`](../demo/func/src/main.kq)
- [`README.md`](../demo/func/README.md)

---

Continue to [`stats`](112-stats.md).
