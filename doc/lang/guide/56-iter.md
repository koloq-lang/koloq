# 56. `iter`

`iter` provides lazy iterator combinators over the language's built-in `iterator<T>`
(see [Iterators](14-iterators.md)). Combinators are extension methods that chain
fluently and compute **nothing** until the pipeline is actually consumed — by a `for`
loop or by a terminal method like `collect()`:

```koloq
import iter

fn is_even(x: int64) -> bool { return x - (x / 2) * 2 == 0 }

for var x in iter.range(0, 10).filter(is_even).take(3) {
    io.println("{x}")
}
```

## 56.1 Sources

```koloq no-check
iter.range(start: int64, end: int64) -> iterator<int64>
```

Unlike the built-in `for i in a..b` range syntax, `iter.range` yields a real
`iterator<int64>` you can chain a pipeline onto.

## 56.2 Transforming

| Method | Signature | Description |
|---|---|---|
| `transform` | `fn transform<U>(f: fn(T) -> U) -> iterator<U>` | Map every element through `f` (named `transform`, not `map` — `map` is a reserved type keyword) |
| `flat_map` | `fn flat_map<U>(f: fn(T) -> iterator<U>) -> iterator<U>` | Map then flatten |
| `enumerate` | `fn enumerate() -> iterator<tuple<int64, T>>` | Pair each element with its index |
| `chain` | `fn chain(other: iterator<T>) -> iterator<T>` | Concatenate two iterators |
| `zip` | `fn zip<U>(other: iterator<U>) -> iterator<tuple<T, U>>` | Pair elements pairwise; stops at the shorter of the two |

## 56.3 Filtering and Slicing

| Method | Description |
|---|---|
| `filter(pred)` | Elements for which `pred` is `true` |
| `take(n)` | The first `n` elements |
| `skip(n)` | Skip the first `n` elements |
| `take_while(pred)` | Elements until `pred` is first `false` |
| `skip_while(pred)` | Skip elements until `pred` is first `false`, then yield the rest |

```koloq
fn dbl(x: int64) -> int64 { return x * 2 }

for var t in iter.range(0, 10).transform<int64>(dbl).filter(is_even).take(3) {
    io.println("{t}")   // 0, 2, 4
}
```

## 56.4 Terminal Operations

These consume the pipeline immediately:

| Method | Returns | Description |
|---|---|---|
| `count()` | `int64` | Number of elements |
| `any(pred)` / `all(pred)` | `bool` | Whether some / every element satisfies `pred` |
| `find(pred)` | `T` | The first matching element; throws `OutOfBoundException` if none matches (test `any(pred)` first) |
| `for_each(f)` | — | Call `f` on every element |
| `collect()` | `array<T>` | Materialize into a dynamic array |
| `collect_set()` | `collections.Set<T>` | Materialize into a [`collections.Set`](55-collections.md#555-sett--unique-elements) (requires `import collections`) |
| `collect_map()` | `map<K, V>` | On an `iterator<tuple<K, V>>` only — materialize into a `map` |

```koloq
var evens : array<int64, 0> = iter.range(0, 20).filter(is_even).collect()
io.println("count={iter.range(0, 10).count()}")
io.println("first_gt3={iter.range(0, 10).find(| x : int64 | -> bool { x > 3 })}")
```

```koloq
import collections

var unique : collections.Set<int64> = iter.range(0, 5).chain(iter.range(0, 5)).collect_set()
io.println("{unique.len()}")   // prints 5
```


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/iter/`](../demo/iter/):
- [`main.kq`](../demo/iter/src/main.kq)
- [`README.md`](../demo/iter/README.md)

---

Continue to [`sort`](57-sort.md).
