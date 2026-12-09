# 55. `collections`

`collections` provides seven generic container classes beyond the built-in `array` and
`map`: `Stack`, `Queue`, `Deque`, `LinkedList`, `Set`, `OrderedMap`, and `PriorityQueue`.
Each is backed internally by `array<T, 0>` (or `map`), and shares a uniform
`push`/`pop`/`len`/`is_empty` vocabulary — the LIFO/FIFO/double-ended semantics come from
the *type* you pick, not from different method names.

```koloq
import collections
```

Invalid access (`pop`/`peek`/`front`/`back` on an empty container) raises
`OutOfBoundException` (from [`root`](48-root.md)) through the underlying array's own
bounds check — test `is_empty()` first to avoid it.

Every container but `PriorityQueue` is
[`Iterable`](24-loops.md#247-walking-an-object-iterable): `for var x in c` walks a `Stack`
from its bottom, a `Queue` from its head, a `Deque` and a `LinkedList` from the front, a
`Set` in insertion order, and an `OrderedMap` by its keys in insertion order. The walk reads
the container as it is: changing it inside the loop is not defined.

```koloq
import collections

fn walked() -> string {
    var m : collections.OrderedMap<string, int32> = collections.OrderedMap<string, int32>()
    m.set("b", 2)
    m.set("a", 1)
    var seen : string = ""
    for var key in m {
        seen = seen + "{key}={m.get(key)} "
    }
    return seen
}

io.println(walked())   // b=2 a=1
```

## 55.1 `Stack<T>` — LIFO

```koloq
var s : collections.Stack<int32> = collections.Stack<int32>()
s.push(1)
s.push(2)
io.println("{s.pop()}")   // 2
```

`push(value)`, `pop() -> T`, `peek() -> T`, `len()`, `is_empty()`, `to_array()`.

## 55.2 `Queue<T>` — FIFO

Same vocabulary as `Stack`, but `pop()` removes from the front: `push(value)`,
`pop() -> T`, `peek() -> T`, `len()`, `is_empty()`, `to_array()`. `push` and `pop` are
O(1) (amortized): draining a queue of n elements costs O(n).

## 55.3 `Deque<T>` — Double-Ended Queue

`push_front(value)`, `push_back(value)`, `pop_front() -> T`, `pop_back() -> T`,
`front() -> T`, `back() -> T`, `len()`, `is_empty()`. Every operation at either end is
O(1) (amortized).

## 55.4 `LinkedList<T>`

`push_front(value)`, `push_back(value)`, `pop_front() -> T`, `pop_back() -> T`,
`insert(index, value)`, `remove_at(index) -> T`, `len()`, `is_empty()`. The operations at
either end are O(1) (amortized); `insert` and `remove_at` are O(n).

## 55.5 `Set<T>` — Unique Elements

```koloq
var names : collections.Set<string> = collections.Set<string>()
var added : bool = names.add("a")      // true: was not present
var again : bool = names.add("a")      // false: already present
io.println("{names.contains(\"a\")} {names.len()}")   // true 1
```

`add(value) -> bool` (whether it was newly inserted), `remove(value) -> bool` (whether it
was present), `contains(value) -> bool`, `index_of(value) -> int32` (the member's
position in insertion order, `-1` if none), `len()`, `is_empty()`, `clear()`, `to_array()`
(insertion order).

**What a member is.** `T` is `Hashable` and `Equatable` ([138.12](138-interfaces.md)):
two elements are one member when they are `==`, and they are found by their `hash()`. The
numbers, `string`, `char` and `bool` are; so is a class that declares `hash()` and `==`
(`class Point implements Hashable, Equatable<Point>`), and a struct whose fields all are,
with no extension: the compiler makes its `hash()` from theirs
([Structs as Keys](15-structs.md#159-structs-as-keys)). For the floats,
as in the hash table of any language:
- `0.0` and `-0.0` are one member (`0.0 == -0.0`);
- a `NaN` is never found (`NaN != NaN`): `contains(NaN)` and `remove(NaN)` are `false`,
  and each `add(NaN)` adds another member.

A type that is not `Hashable` and `Equatable` is refused where `Set<T>` is named
(`KQC-E306`); for a struct, the message names the field that is not
(`'Bag' does not hold Hashable: its field 'items' (array<int32>) does not`).

## 55.6 `OrderedMap<K, V>`

A map that promises insertion order (the built-in `map<K,V>` happens to iterate in
insertion order on the VM, but the language does not promise it):

`set(key, value)`, `get(key) -> V` (`KeyNotFoundException` for a key not present),
`contains(key) -> bool`, `remove(key) -> bool`, `len()`, `is_empty()`, `clear()`,
`keys() -> array<K>`, `values() -> array<V>` — both in insertion order. Its keys are
those of a `Set` (55.5): `Hashable` and `Equatable`, one key for `0.0` and `-0.0`, a `NaN`
never found.

## 55.7 `PriorityQueue<T>`

```koloq
fn cmp_min(a: int32, b: int32) -> int32 {
    if a < b { return -1 }
    if a > b { return 1 }
    return 0
}

var pq : collections.PriorityQueue<int32> = collections.PriorityQueue<int32>(cmp_min)
pq.push(5)
pq.push(2)
pq.push(8)
io.println("{pq.peek()}")   // 2 - the comparator's "smaller" element pops first
```

`init(comparator)`, `push(value)`, `pop() -> T`, `peek() -> T`, `len()`, `is_empty()`.

> **The comparator is `fn(T, T) -> int32`**, a plain three-way (negative/zero/positive)
> comparator — **not** `fn(T, T) -> Ordering` like `sort`'s `_by` forms. Don't mix them up: `PriorityQueue`'s constructor will not accept an
> `Ordering`-returning function.

Backed by a binary heap: `push` and `pop` are O(log n), `peek` O(1). Of two elements the
comparator finds equal, the first pushed is popped first. The queue is not `Iterable`: the
order of its heap means nothing to its user, and `while not pq.is_empty()` with `pop()` gives
the elements in their order.

## 55.8 Limitations

- **No `create(values)`/`from(values)` constructor.** Build a container from existing
  values with successive `push`/`add` calls.
- **No `items()`/`entries()` of an `OrderedMap`.** Its `for` walks the keys; read each
  value with `get(key)`, or walk `keys()` and `values()` side by side.
- **`Set` has no `union`/`intersection`/`difference`.** Build the result with `add` over
  a `for` of each set.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/collections/`](../demo/collections/):
- [`main.kq`](../demo/collections/src/main.kq)
- [`README.md`](../demo/collections/README.md)

---

Continue to [`iter`](56-iter.md).
