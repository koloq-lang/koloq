# 57. `sort`

`sort` provides generic sorting and searching over dynamic arrays, in two forms:

- **the natural order**, with no comparator: `sorted`, `sort_in_place`, `binary_search`,
  `is_sorted`, `min`, `max`. The elements are `Comparable`
  ([138.12](138-interfaces.md)): the numbers, `string` and `char` (code point order), and
  a class or a struct that holds `<` -- `semver.Version`, `datetime.Date`,
  `bigint.BigInt` and the other ordered types of the library;
- **an order of your own**, with a three-way comparator `fn(T, T) -> enum Ordering` (see
  [`root`](48-root.md#482-ordering--three-way-comparison)): `sorted_by`,
  `sort_in_place_by`, `binary_search_by`, `is_sorted_by`, `min_by`, `max_by` -- a
  descending order, an order by a field, a type that has no `<`.

These are **free functions**: call `sort.sort_in_place(arr)`. An array also sorts itself:
`arr.sort()` in the natural order, `arr.sort_by(cmp)` with a comparator
([49](49-stdext.md)).

```koloq
import sort
import root
```

The sort is **stable**: equal elements keep their relative input order, which is
convenient for multi-key sorts (sort by the secondary key first, then by the primary
key). It is a merge sort: an array of `n` elements takes about `n log2 n` comparisons and
a copy of the array.

## 57.1 Sorting

| Function | Description |
|---|---|
| `sort.sorted<T>(a) -> array<T>` | A new array in the order of `<`; `a` is unchanged |
| `sort.sort_in_place<T>(a)` | Sorts `a` in place, in the order of `<` |
| `sort.sorted_by<T>(a, cmp) -> array<T>` | A new array in the order of `cmp` |
| `sort.sort_in_place_by<T>(a, cmp)` | Sorts `a` in place, in the order of `cmp` |

```koloq
fn desc(a: int64, b: int64) -> enum Ordering {
    if a < b { return Ordering.GREATER }
    if a > b { return Ordering.LESS }
    return Ordering.EQUAL
}

var data : array<int64, 0> = [3, 1, 4, 1, 5]
var result : array<int64, 0> = sort.sorted_by<int64>(data, desc)   // [5, 4, 3, 1, 1]
sort.sort_in_place<int64>(data)                                    // data is now [1, 1, 3, 4, 5]
var names : array<string, 0> = sort.sorted<string>(["pear", "fig"]) // ["fig", "pear"]
```

A type with no `<` is refused by the forms without a comparator, where the call is
written (`KQC-E260`: the type does not satisfy `isfrom Comparable`): give it a comparator,
or declare `<` (and `implements Comparable<T>`).

## 57.2 Searching and Inspecting

| Function | Description |
|---|---|
| `sort.binary_search<T>(a, value) -> int32` | Index of `value` in an array already sorted in the order of `<`, or `-1`: an element is `value` when neither is less than the other. `a` must already be sorted |
| `sort.is_sorted<T>(a) -> bool` | Whether `a` is sorted (non-decreasing) in the order of `<` |
| `sort.min<T>(a) -> T`, `sort.max<T>(a) -> T` | The minimum, the maximum (the first of equal ones) |
| `sort.binary_search_by<T>(a, value, cmp) -> int32` | The same, for an array sorted per `cmp` |
| `sort.is_sorted_by<T>(a, cmp) -> bool` | Whether `a` is sorted per `cmp` |
| `sort.min_by<T>(a, cmp) -> T`, `sort.max_by<T>(a, cmp) -> T` | The minimum, the maximum per `cmp` |

`min`, `max`, `min_by` and `max_by` raise `OutOfBoundException` on an empty array.

## 57.3 Ready-Made Comparators

```koloq no-check
sort.asc_int / sort.desc_int     // fn(int64, int64) -> enum Ordering
sort.asc_float / sort.desc_float // fn(float64, float64) -> enum Ordering
```

For the `_by` forms. The ascending ones give the natural order, as the forms without a
comparator do; the descending ones are the usual reason to write `_by`.

## 57.4 A Note on `PriorityQueue`

[`collections.PriorityQueue<T>`](55-collections.md#557-priorityqueuet) looks similar but
takes a **different** comparator shape: `fn(T, T) -> int32` (plain negative/zero/positive),
not `fn(T, T) -> enum Ordering`. The two modules are not interchangeable at the
comparator level — a `sort.asc_int`-style function will not type-check as a
`PriorityQueue` comparator, and vice versa.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/sort/`](../demo/sort/):
- [`main.kq`](../demo/sort/src/main.kq)
- [`README.md`](../demo/sort/README.md)

---

This closes Part XIV. Continue to Part XV, [`text`](58-text.md).
