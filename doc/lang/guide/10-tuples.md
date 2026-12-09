# 10. Tuples

A tuple is a fixed-size, ordered collection of values that may have **different** types.
The type is written `tuple<T1, T2, ...>`.

## 10.1 Declaration

```koloq
const t1 : tuple<int8, int8> = (1, 2)
const t2 : tuple<int8, int8, int8> = (1, 2, 3)
```

A parenthesized expression with a single value is **not** a tuple — it is just grouping:

```koloq
const p1 : int8 = (1 + 2)             // 3, not a tuple
const t : tuple<int8, int8> = (1, 2)  // tuple
```

## 10.2 Nested Tuples

```koloq
const t3 : tuple<tuple<int8, int8>, tuple<int8, int8>> = ((1, 2), (3, 4))
const t4 : tuple<int8, tuple<int8, int8>> = (1, (2, 3))
```

## 10.3 Element Access

Tuple elements are accessed by index.

```koloq
var v1 : int8 = t1[0]
var v2 : int8 = t3[1][0]
var v3 : int8 = t4[1][1]
```

An element can be read from a tuple literal too: `var x = (1, 2)[0]` gives 1. Inside a
formatted string, assign the literal to a variable first.

## 10.4 Type Inference

```koloq
var ti1 = (1, 2)               // tuple<int32, int32>
var ti3 = ((1, 2), (3, 4))     // tuple<tuple<int32,int32>, tuple<int32,int32>>
var ti4 = (1, (2, 3))          // tuple<int32, tuple<int32,int32>>
```

## 10.5 Tuples and Typedefs

```koloq
typedef MyTuple tuple<int8, int8>

const t5 : MyTuple = (1, 2)
var t11 : tuple<MyTuple, MyTuple> = ((1, 2), (3, 4))
```

## 10.6 Comparison

Tuples support `==` and `!=`, including between literals, typed tuples, and nested
tuples.

```koloq
var tc1 : tuple<int32, int32> = (1, 2)
var tc3 : tuple<tuple<int32, int32>, int32> = ((1, 2), 3)
var tc4 : tuple<tuple<int32, int32>, int32> = ((1, 2), 4)

var comp1 : bool = (1, 2) == (1, 2)
var comp2 : bool = (1, 2, 3) != (1, 2, 3)
var comp5 : bool = (1, 2) == tc1
var comp7 : bool = tc3 == tc4              // tuples of tuples
```

Two typed tuples compare only when they have the same type. A literal compared with a
tuple of other types is built with the types of the other side, when each item fits
them: with `t : tuple<int32, int32>`, `t == (1, 300)` compares as two
`tuple<int32, int32>`. Two literals take, item by item, the wider of their two types:
`(1, 2) == (1, 300)` is `false`. These comparisons are refused:

```koloq no-check
var a : tuple<int8, int8> = (1, 2)
var b : tuple<int16, int16> = (1, 2)
var bad = a == b              // error: Tuples of different types cannot be compared
var too_big = a == (1, 300)   // error: 300 does not fit an int8
```

## 10.6.1 Type Tests

`is` tests a tuple against a tuple type. The type of a tuple is known when the program
is compiled, so the answer is a constant. A typedef is a type of its own:

```koloq
typedef Pair tuple<int32, int32>

var t = (1, 2)
var p : Pair = (3, 4)
var r1 = t is tuple<int32, int32>   // true
var r2 = p is Pair                  // true
var r3 = p is tuple<int32, int32>   // false
```

## 10.7 Destructuring (Multi-Assignment)

A tuple can be unpacked into multiple bindings in a single assignment. The discard
placeholder `_` ignores an element.

```koloq
fn unpack() {
    var ma1 : int8
    var ma2 : int8
    var my_tuple : tuple<int8, int8> = (10, 20)

    (ma1, ma2) = my_tuple        // assign all

    var x : int8
    (x, _) = my_tuple            // discard second

    var s2 : string
    var mixed : tuple<int8, string> = (42, "hello")
    (_, s2) = mixed              // discard first
}
```

Destructuring works with mixed-type tuples, as shown above.

## 10.8 Declaring by Destructuring

`val` and `var` declare several names at once from one tuple: each takes the type of its
element, or the type written beside it; `_` skips an element, and targets nest. The braces
take the fields of a struct by their names.

```koloq
struct Person { name : string, age : int32 }

fn split() -> string {
    val (lo, hi) = (1, 9)
    var (count : int64, _) = (3, "skipped")
    count = count + 1
    val ((x, y), label) = ((4, 5), "point")
    val p : struct Person = { name: "Ada", age: 36 }
    val { name, age } = p
    return "{lo} {hi} {count} {x} {y} {label} {name} {age}"
}

split() // "1 9 4 4 5 point Ada 36"
```

The names are copies, as declarations of each would be: a `var` changes its own. A target
names as many elements as the tuple has (`KQC-E363`); only a tuple or a struct is
destructured, and only in a function (`KQC-E364`). There is no renaming in braces: for
another name, `val px = p.x`. A `for` destructures each element the same way
([§24.6](24-loops.md)).

