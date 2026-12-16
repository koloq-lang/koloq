# 49. `stdext` — Standard Extensions

`stdext` is the second **implicit** module of the language (with
[`root`](48-root.md)): it is always available, without an `import`. It defines no
types of its own — it adds ergonomic methods to the built-in types (`string`, `array`,
`map`, `char`, and the numeric types) through the [`extension`](36-extensions.md)
mechanism, so you can write `s.len()`, `a.append(x)`, `m.contains(k)` directly.

This is the equivalent of the intrinsic methods on Python's `str`/`list`/`dict`, or
Swift's `String`/`Array`/`Dictionary`.

Per the language-wide error model (see [`root`](48-root.md)), absence is always
tested with a boolean method *before* access; an invalid operation throws — an
out-of-bounds index or `.pop()`/`.first()`/`.last()` on an empty array throws
`OutOfBoundException`, and `m[key]` on a missing key throws `KeyNotFoundException` (use
`m.contains(key)` or `m.get_or(key, default)` to avoid it).

## 49.1 String Methods

All strings receive these via `export extension<str : S isfrom string> { ... }`:

| Method | Signature | Description |
|---|---|---|
| `len` | `fn len() -> int32` | Length in characters |
| `is_empty` | `fn is_empty() -> bool` | Whether the string has zero length |
| `reverse` | `fn reverse() -> string` | Reversed copy |
| `trim` / `ltrim` / `rtrim` | `fn trim() -> string` | Trim whitespace (both sides / left / right) |
| `upper` / `lower` | `fn upper() -> string`, `fn lower() -> string` | Case-converted copy, ASCII letters only; for all of Unicode, see [`unicode`](99-unicode.md) |
| `count` | `fn count(value: string) -> int32` | Number of occurrences of `value` |
| `find` | `fn find(value: string, start: int32=0, end: int32=0) -> int32` | Index of `value` in `[start, end)` (an `end` of 0: to the end), or `-1` |
| `split` | `fn split(separator: string) -> array<string>` | Split on every occurrence of `separator`, keeping empty pieces; an empty separator gives the whole string |
| `contains` | `fn contains(value: string) -> bool` | Whether `value` occurs in the string |
| `starts_with` / `ends_with` | `fn starts_with(prefix: string) -> bool` | Prefix / suffix test |
| `substring` | `fn substring(start: int32, end: int32) -> string` | Slice `[start, end)` |
| `replace` | `fn replace(old: string, replacement: string) -> string` | Replace every occurrence of `old` |
| `repeat` | `fn repeat(times: int32) -> string` | Concatenate `times` copies |
| `pad_left` / `pad_right` | `fn pad_left(width: int32, fill: char=' ') -> string` | Pad to `width` with `fill` |
| `chars` | `fn chars() -> array<char>` | The string as an array of `char` |
| `bytes` | `fn bytes() -> array<uint8>` | One byte per character: the bytes of an ASCII string. For the UTF-8 encoding of any text, use `encode_utf8` of [`text`](58-text.md) |
| `char_at` | `fn char_at(index: int32) -> char` | The character at `index` |

```koloq
var s : string = "  Hello, World  "
var n  = s.trim().len()          // 12
var up = s.upper()
var at = s.find("World")         // 9 (index within the untrimmed string)
var ps = s.trim().split(", ")    // ["Hello", "World"]
```

**Splitting on whitespace.** `split` cuts at an exact separator and keeps the empty pieces:
`"a  b".split(" ")` is `["a", "", "b"]`. To take the words of a text whatever spaces, tabs
or newlines separate them, split on the pattern `\s+` of [`regex`](59-regex.md), the text
trimmed first so that no empty piece begins or ends it:

```koloq
import regex

val line = "  the quick\tbrown   fox\n"
val words = regex.compile("\\s+").split(line.trim())    // ["the", "quick", "brown", "fox"]
```

Without `regex`, `split(" ")` and skipping the empty pieces does it when the words are
separated by spaces alone:

```koloq
var kept : array<string> = []
for var w in "the  quick brown".split(" ") {
    if not w.is_empty() {
        kept.append(w)
    }
}
// kept: ["the", "quick", "brown"]
```

## 49.2 Array Methods

Every array receives these via `export extension<kq_array : A isfrom array<T>> { ... }`
— including fixed-size arrays (`array<T, N>`):

| Method | Signature | Description |
|---|---|---|
| `len` | `fn len() -> int32` | Number of elements |
| `is_empty` | `fn is_empty() -> bool` | Whether the array has zero elements |
| `reverse` | `fn reverse() -> array<T>` | Reversed copy |
| `contains` | `fn contains(value: T) -> bool` | Whether an element is `==` to `value`: the elements are `Equatable` (a number, a string, a class that declares `==`, a struct whose fields are, compared field by field: [15.8](15-structs.md#158-equality); a float `NaN` is never found) |
| `index_of` | `fn index_of(value: T) -> int32` | Index of the first element `==` to `value`, or `-1` |
| `first` / `last` | `fn first() -> T` | First / last element; throws `OutOfBoundException` if empty |
| `slice` | `fn slice(start: int32, end: int32) -> array<T>` | Copy of `[start, end)`, as `a[start:end]`; throws `OutOfBoundException` for a bound outside the array or `end < start` |
| `transform` | `fn transform<U>(f: fn(T) -> U) -> array<U>` | Map every element through `f` |
| `filter` | `fn filter(pred: fn(T) -> bool) -> array<T>` | Elements for which `pred` is `true` |
| `reduce` | `fn reduce<U>(initial: U, f: fn(U, T) -> U) -> U` | Left fold |
| `for_each` | `fn for_each(f: fn(T))` | Call `f` on every element |
| `any` / `all` | `fn any(pred: fn(T) -> bool) -> bool` | Whether some / every element satisfies `pred` |

```koloq
var a : array<int32> = [3, 1, 4, 1, 5]
var doubled = a.transform<int32>(| x : int32 | -> int32 { x * 2 })
var evens   = a.filter(| x : int32 | -> bool { x - (x / 2) * 2 == 0 })
var total   = a.reduce<int32>(0, | acc : int32, x : int32 | -> int32 { acc + x })
```

`array<string>` additionally gets `fn join(separator: string) -> string` — a
single-pass concatenation in the runtime (not an O(N²) `+`-loop). `string`'s
`repeat` / `pad_left` / `pad_right` are runtime-backed the same way.

### 49.2.1 Dynamic Array Methods (`array<T, 0>`)

Dynamic arrays (declared with size `0`) get mutating methods, via
`export extension<kq_array : A isfrom array<T,0>> { ... }`. All of these are marked
`var` — see [Mutating Methods](35-mutating-methods.md):

| Method | Signature | Description |
|---|---|---|
| `append` / `push` | `fn append(value: T) var` | Add `value` at the end |
| `insert` | `fn insert(index: int32, value: T) var` | Insert `value` at `index` (`len()` appends it); throws `OutOfBoundException` for an index below 0 or above `len()` |
| `remove` | `fn remove(index: int32) var` | Remove the element at `index`; throws `OutOfBoundException` for an index below 0 or not below `len()` |
| `remove_value` | `fn remove_value(value: T) var -> bool` | Remove the first element `==` to `value`, the one `index_of` finds; returns whether one was found. The element type is `Equatable`, as for `contains` and `index_of` |
| `pop` | `fn pop() var -> T` | Remove and return the last element |
| `extend` | `fn extend(other: array<T>) var` | Append every element of `other`, a dynamic array (a fixed-size one is refused, §9.1) |
| `truncate` | `fn truncate(size: int32) var` | Shrink to at most `size` elements (a negative `size` counts as 0) |
| `resize` | `fn resize(size: int32, value: T) var` | Set the length to `size`: drop the elements past it, add copies of `value` up to it (a negative `size` counts as 0). One call, not an append per element: the way to build a table of a known size, then written in place with `a[i] = ...` |
| `clear` | `fn clear() var` | Remove every element |
| `sort` | `fn sort() var` | Sort in place (stable) in the order of `<`: the elements are `Comparable` (a number, a string, a class or a struct that declares `<`) |
| `sort_by` | `fn sort_by(cmp: fn(T, T) -> enum Ordering) var` | Sort in place (stable) using a [`Ordering`](48-root.md#482-ordering--three-way-comparison) comparator: another order, or a type with no `<` |

```koloq
// GREATER puts a after b: the smaller goes last
fn descending(a : int32, b : int32) -> enum Ordering {
    if a < b { return Ordering.GREATER }
    if a > b { return Ordering.LESS }
    return Ordering.EQUAL
}

var list : array<int32, 0> = [20, 10, 5]
var last = list.pop()          // 5, and the list is [20, 10]
list.insert(0, 30)             // [30, 20, 10]
list.append(15)                // [30, 20, 10, 15]
list.sort()                    // [10, 15, 20, 30]
list.sort_by(descending)       // [30, 20, 15, 10]
```

`sort()` on an array whose element has no `<`, and `contains` or `index_of` on one whose
element has no `==` (a class that declares none, a struct with a field that has none), are
refused where the array's type is used: the extension is made for each element type, and
its body needs the operator.

## 49.3 Map Methods

Maps receive these via `export extension<kq_map : M isfrom map<K,V>> { ... }`:

| Method | Signature | Description |
|---|---|---|
| `len` | `fn len() -> int32` | Number of entries |
| `is_empty` | `fn is_empty() -> bool` | Whether the map has zero entries |
| `contains` | `fn contains(key: K) -> bool` | Whether `key` is present |
| `keys` / `values` | `fn keys() -> array<K>` | Dynamic array of keys / values (the VM gives the insertion order; the language promises none) |
| `entries` | `fn entries() -> iterator<tuple<K, V>>` | The `(key, value)` pairs in the order of `keys()`, the keys taken when the walk begins: what `for val (k, v) in m` walks |
| `get_or` | `fn get_or(key: K, default: V) -> V` | `m[key]`, or `default` if `key` is absent (never throws) |
| `remove` | `fn remove(key: K) var -> bool` | Remove `key`; returns whether it was present |
| `clear` | `fn clear() var` | Remove every entry |
| `for_each` | `fn for_each(f: fn(K, V))` | Call `f` on every entry |

```koloq
fn print_entry(k : string, v : int32) {
    io.println("{k}={v}")
}

var m : map<string, int32> = { "a": 1, "b": 2 }
var has = m.contains("a")           // true
var v   = m.get_or("z", -1)         // -1, no exception
m.for_each(print_entry)             // a=1, b=2
m.clear()
```

## 49.4 Char Methods

Via `export extension<c : C isfrom char> { ... }`:

| Method | Description |
|---|---|
| `to_code() -> int32` | Unicode code point |
| `is_digit() -> bool` / `is_alpha() -> bool` / `is_alnum() -> bool` / `is_space() -> bool` | Character classification, ASCII only |
| `is_upper() -> bool` / `is_lower() -> bool` | Case classification, ASCII only |
| `to_upper() -> char` / `to_lower() -> char` | Case conversion, ASCII only |

## 49.5 Numeric Methods

Every integer type gets `export extension<n : N isfrom int> { ... }`, and every float
type gets the float equivalent:

| Method | Available on | Description |
|---|---|---|
| `abs()` | int, float | Absolute value, of the receiver's type: the smallest value of a signed type stays itself |
| `min(other)` / `max(other)` | int, float | Pairwise min / max, of the receiver's type |
| `clamp(lo, hi)` | int, float | Clamp into `[lo, hi]`, of the receiver's type |
| `to_string()` | int, float | Decimal string representation (`10.0` for a float that is whole) |
| `is_nan()` / `is_inf()` / `is_finite()` | float only | Classify the value (NaN / ±∞ / neither) |

```koloq
var x : int32 = -7
io.println(x.abs().to_string())          // "7"
var y : float64 = 12.5
io.println(y.clamp(0.0, 10.0).to_string()) // "10.0"
```

### 49.5.1 The Kernel Interfaces of the Base Types

The integers, the floats, `string` and `char` hold `Comparable`, `Equatable`, `Hashable`
and `Printable` of [`root`](48-root.md); `bool` holds all but `Comparable`. The
operators are the language's own; the extensions add `fn hash() -> uint64`. Two values
that are `==` give one hash: an `int8` and an `int64` of one value, `0.0` and `-0.0`.

```koloq
var small : int8 = 42
var big : int64 = 42
io.println("{small.hash() == big.hash()}")   // true
var zero : float64 = 0.0
var minus_zero : float64 = -0.0
io.println("{zero.hash() == minus_zero.hash()}")   // true
```

## 49.6 Implementation Notes

Most array and string methods are thin, typed wrappers over runtime functions: functions of
the support library `base.kqs` declared with `#extern`, or VM natives declared with
`#native` — see [Annotations](46-annotations.md). The char and numeric methods, `split`,
`sort` and `sort_by` are written in Koloq.

---

Continue to [`convert` — Type Conversion Utilities](50-convert.md).
