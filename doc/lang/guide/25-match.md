# 25. Match

The `match` statement selects a branch based on a value (an integer, an enum, a `string`,
a `char`, or the type a variant or an instance holds, §25.11). Patterns can be single values,
multiple values, ranges, or the wildcard `_` (default), and a branch may carry a guard
(§25.10). Branches can be single statements or blocks. A `match` on an enum gives every member
a branch, or has `_` (§25.9).

## 25.1 Matching on Values

```koloq
fn function_match_value(value : int32) -> int32 {
    var i : int32 = 0
    match ( value ) {
        1: i = 0
        2: i = 1
        3, 4, 5: i = 2      // multiple values in one branch
        _: i = 3            // default
    }
    return i
}
```

## 25.2 Matching on Ranges

Branches can use the `a..b` range form (`b` excluded) or `a..=b` (`b` included), on integers
or on characters (`'a'..='z'`), with constant bounds.

```koloq
fn function_match_range(value : int32) -> int32 {
    var i : int32 = 0
    match ( value ) {
        0..10:  i = 0
        10..20: i = 1
        20..30: i = 2
        _:      i = 3
    }
    return i
}
```

## 25.3 Mixing Values and Ranges

A single branch can combine discrete values and ranges.

```koloq
fn function_match_mixed(value : int32) -> int32 {
    var i : int32 = 0
    match ( value ) {
        0, 1, 5..8:    i = 0
        9, 10, 11:     i = 1
        21..25, 26, 27: i = 2
        _:             i = 3
    }
    return i
}
```

## 25.4 Matching Strings and Chars

`match` works with strings and chars, including multiple literals per branch.

```koloq
fn function_match_string(value : string) -> int32 {
    var i : int32 = 0
    match ( value ) {
        "a", "b", "c": i = 0
        "d", "e", "f": i = 1
        _: i = 2
    }
    return i
}

fn function_match_char(value : char) -> int32 {
    var i : int32 = 0
    match ( value ) {
        'a', 'b', 'c': i = 0
        'd', 'e', 'f': i = 1
        _: i = 2
    }
    return i
}
```

## 25.5 Block Branches

A branch body can be a block, which may contain local declarations.

```koloq
fn function_match_block(value : int32) -> int32 {
    var i : int32 = 0
    match ( value ) {
        1: {
            const a_val : int32 = 0
            i = a_val
        }
        3, 4, 5: {
            const a_val : int32 = 2
            i = a_val
        }
        _: {
            const a_val : int32 = 3
            i = a_val
        }
    }
    return i
}
```

## 25.6 The Wildcard `_`

The `_` branch is the default, matching anything not matched by an earlier branch. It
comes last: a pattern after it would never run, and is an error (`KQC-E291`).

## 25.7 Matching Enums

A value of an enum is matched by the members of that enum. A branch may list several
members; ranges are not allowed on an enum.

```koloq
enum Color { RED, GREEN, BLUE = 5 }

fn name(c : enum Color) -> string {
    var r : string = "?"
    match ( c ) {
        Color.RED: r = "red"
        Color.GREEN, Color.BLUE: r = "green or blue"
        _: r = "other"
    }
    return r
}
```

## 25.8 A Pattern Is Matched Once

Branches are tried in order, and the first that matches runs. A pattern that an earlier
one already matches would never run, so it is an error (`KQC-E291`, `Pattern already
matched by an earlier one`): the same value twice, a value or a range inside earlier
ranges, or anything after `_`. A range that only overlaps an earlier one is allowed: the
first wins on what they share. This one is refused:

```koloq no-check
match ( v ) {
    1..5: i = 1
    3: i = 2        // error: 3 is in 1..5
    _: i = 4
}
```

## 25.9 A Complete Match

A `match` on an enum without `_` gives every member a branch. A member it forgets is an
error that names it (`KQC-E359`), so a member added to the enum later shows each `match`
that does not take it yet. Such a `match` is complete: when each branch returns, the
function needs no `return` after it.

```koloq
enum Light { RED, AMBER, GREEN }

fn next_light(l : enum Light) -> enum Light {
    match (l) {
        Light.RED: return Light.GREEN
        Light.AMBER: return Light.RED
        Light.GREEN: return Light.AMBER
    }
}

var after_red = next_light(Light.RED)     // Light.GREEN
```

Forgetting `Light.AMBER` is refused:

```koloq no-check
match (l) {
    Light.RED: return Light.GREEN
    Light.GREEN: return Light.AMBER
}   // error: A match does not cover every member of Light: AMBER (give them a branch, or `_`)
```

When the other members are meant to do nothing, `_: {}` says so. A `match` on an integer,
a `char` or a `string` needs no `_`: when no branch matches, nothing runs.

## 25.10 Guards

A branch may end its patterns with `if` and a condition, its **guard**. The branch is taken
when one of its patterns matches and the guard holds; otherwise the next branches are
tried.

```koloq
fn describe_size(n : int32, strict : bool) -> string {
    match (n) {
        0: return "zero"
        1..10 if strict: return "small, strict"
        1..10: return "small"
        _ if n < 0: return "negative"
        _: return "large"
    }
}

var s1 = describe_size(5, true)     // "small, strict"
var s2 = describe_size(5, false)    // "small"
var s3 = describe_size(-2, false)   // "negative"
```

A guarded branch may not run, so it does not count where a pattern must be matched once
(§25.8): `1..10` after `1..10 if strict` is allowed. For the same reason a guarded `_` is no
default, and a guarded branch does not make a `match` on an enum complete (§25.9). The guard
is a boolean (`KQC-E212` otherwise).

## 25.11 Matching Types

On a variant or a class instance, the patterns are **types**. On a variant, a pattern is
one of its members, taken when the variant holds it (as `is` tests it). On an instance, a
pattern is a class of its hierarchy, taken for that class and every class deriving from it
(as `isfrom`). In the branch of one type, a subject that is a plain name -- a parameter, a
`val`, a local the branch does not assign -- **has that type**: no cast is needed.

```koloq
struct Spot { x : int32, y : int32 }

fn describe_value(v : variant<int32, string, struct Spot>) -> string {
    match (v) {
        int32: return "an integer, plus one: {v + 1}"
        string: return "a text of {v.len()} characters"
        struct Spot: return "a spot at {v.x}, {v.y}"
    }
}

var d1 = describe_value(41)        // "an integer, plus one: 42"
var d2 = describe_value("four")    // "a text of 4 characters"
```

A variant without `_` gives every member a branch, as an enum does (§25.9). The cases of a
sum type are its members: `Shape.Circle: ...`
([12.7](12-variants.md#127-sum-types-cases-written-in-line)). On an instance,
put a class before the classes it derives from: a deriving class after it would never be
taken, and is refused (`KQC-E291`). An instance is covered by `_` only, since a class may
gain subclasses:

```koloq
class Figure {
    fn init() {}
}

class Disc extends Figure {
    val radius : float64
    fn init(radius : float64) {
        super.init()
        self.radius = radius
    }
}

class Box extends Figure {
    val side : float64
    fn init(side : float64) {
        super.init()
        self.side = side
    }
}

fn figure_area(f : Figure) -> float64 {
    match (f) {
        Disc if f.radius > 100.0: return -1.0      // the guard reads f as a Disc
        Disc: return 3.0 * f.radius * f.radius
        Box: return f.side * f.side
        _: return 0.0
    }
}

var a1 = figure_area(Disc(2.0))    // 12.0
var a2 = figure_area(Box(3.0))     // 9.0
```

A type that is no member of the variant, or no class of the instance's hierarchy, is
refused (`KQC-E290`). A subject the branch assigns keeps its declared type there.

## 25.12 Tuples and Structs

On a tuple, a pattern `(p1, p2, ...)` compares it item by item; on a struct, `{ f: p, ... }`
compares the fields it names, a field left out taking any value. Each item is a constant, a
range, `_`, or a tuple or struct pattern again. Only `_` makes such a `match` complete.

```koloq
struct Place { x : int32, y : int32 }

fn place_name(p : struct Place) -> string {
    match (p) {
        { x: 0, y: 0 }: return "origin"
        { x: 0 }: return "on the y axis"
        _ if p.x == p.y: return "on the diagonal"
        _: return "elsewhere"
    }
}

fn mark(score : tuple<int32, bool>) -> string {
    match (score) {
        (_, false): return "absent"
        (90..=100, true): return "A"
        (50..90, _): return "B"
        _: return "C"
    }
}

var home : struct Place = { x: 0, y: 0 }
var n1 = place_name(home)          // "origin"
var m1 = mark((95, true))          // "A"
var m2 = mark((60, false))         // "absent"
```

A pattern does not bind names: the branch reads the subject itself (`p.x` above). A tuple
pattern of another size, or a field the struct does not have, is refused (`KQC-E290`).

## 25.13 A Match as a Value

A `match` gives a value on the right of a declaration, of a `return` and of an
assignment. Each branch is then one expression, or a `throw`:

```koloq
enum Tone { LOW, HIGH }

fn tone_name(t : enum Tone) -> string {
    return match (t) {
        Tone.LOW: "low"
        Tone.HIGH: "high"
    }
}

fn size_of(n : int32) -> string {
    val size = match (n) {
        0..10: "small"
        10..100: "medium"
        _: "large"
    }
    return size
}

var t1 = tone_name(Tone.HIGH)     // "high"
var s4 = size_of(42)              // "medium"
```

Such a `match` is complete, whatever its subject: on an integer, a `char` or a `string`
it needs `_` (`KQC-E359`). Its branches have one type (`KQC-E361`); a literal takes the type
of the others (`0` beside `n * 2`). A branch is never a block: a longer computation goes
in a function. There is no `if` used as a value: `c ? a : b` is one.
