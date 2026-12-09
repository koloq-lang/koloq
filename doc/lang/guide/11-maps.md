# 11. Maps

A map is an associative collection of key/value pairs. The type is written
`map<K, V>` where `K` is the key type and `V` is the value type.

## 11.1 Declaration and Initialization

Map literals use brace syntax with `key: value` pairs.

```koloq
var mymap : map<int8, string> = { 1: "a", 2: "b", 3: "c" }
var stringmap : map<string, int8> = { "a": 1, "b": 2, "c": 3 }
```

A key may be any expression of the key type: a literal, a variable, a computation.
The key type is a number, a `bool`, a `char`, a `string`, an enum, or a typedef of one of
them: a map keeps its keys as text, and reads them back with a cast, which a tuple, a
struct, an array, a map or an instance does not have (`Invalid map key type`). A struct of
`Hashable` fields is a key of `collections.OrderedMap` or a member of a `Set`
([§15.9](15-structs.md#159-structs-as-keys)).

Two keys of a literal that are equal constants are an error (`The key "a" is given
twice`); keys computed when the program runs may be equal, the last one given wins.

```koloq
var id : int32 = 7
var by_id : map<int32, string> = { id: "seven", id + 1: "eight", 20: "twenty" }
```

Without a declared type, the map takes the types of its first entry; the other entries
are then checked against them.

```koloq
var name : string = "n"
var scores = { name: 1.5, "other": 2.5 }     // map<string, float64>
```

## 11.2 Access

Values are accessed with `map[key]`.

```koloq
var val1 = mymap[1]            // "a"
var val4 = stringmap["a"]      // 1
```

The key must be of the map's key type: `stringmap[1]` is a compile-time error
("Invalid map key type"). Reading a key the map does not hold throws
`KeyNotFoundException`.

A typedef'd key type can be used as the index (with a cast where necessary):

```koloq
typedef myint int8
var val5 = mymap[cast<myint>(2)]   // "b"
```

## 11.3 Maps with Typedefs

```koloq
typedef myint int8
typedef mymaptype map<myint, string>

var mymap2 : mymaptype = { 1: "a", 2: "b", 3: "c" }
```

## 11.4 Maps with Struct Values

Values may be any type, including structs and variants.

```koloq
struct mystruct {
    a : int8,
    b : string
}

var mymap3 : map<int8, struct mystruct> = {
    1: { a: 1, b: "a" },
    2: { a: 2, b: "b" },
    3: { a: 3, b: "c" }
}

var v = mymap3[3]
```

A member of a value is reached through the key, read or written in place: a
field of a struct, an item of a tuple, a field or a method of an object.

```koloq
var field_b = mymap3[3].b      // "c"
mymap3[3].a = 30               // the entry itself is changed
```

`var v = mymap3[3]` copies the struct: changing `v.a` afterwards leaves the
map as it is.

```koloq
var init_map : map<string, variant<int32, float64, bool>> = {
    "a": 12, "b": 3.14, "c": true
}
```

## 11.5 Assigning a Map

A map is shared by an assignment: after `var m2 = m`, `m2` and `m` are the same map, and
`m2["x"] = 7` changes `m` too. An array, by contrast, is copied (§9.1). To work on a
copy of a map, `clone` it (§42.3).

## 11.6 Type Comparison

The `is` operator checks whether a map matches a map type or typedef.

```koloq
var is_map : bool = mymap2 is mymaptype
var is_map2 : bool = mymap is map<int8, string>
```

## 11.7 Standard Map Methods

The standard library provides map extensions such as `clear`, `contains`, and `keys`.
See [`stdext`](49-stdext.md).

```koloq
var m : map<string, int32> = { "x": 1, "y": 2 }
var key = "x"
if (m.contains(key)) {
    m[key] = 10
}
var ks = m.keys()      // dynamic array of keys (order: see below)
```

`key in m` says the same as `m.contains(key)`: whether the map has the key (never whether
it holds a value).

```koloq
var ages : map<string, int32> = { "ada": 36 }
var known : bool = "ada" in ages        // true
var other : bool = 36 in ages.values()  // a value: look into the values
```

The order of `keys()` is not part of the language ([specification 3.7](../spec/03-types.md#37-maps)): the VM
returns the keys in the order they were first inserted, but a program that needs an
order should use `collections.OrderedMap` ([chapter 55](55-collections.md)), which
promises it.

## 11.8 Walking a Map with `for`

A `for` over a map walks its entries, `(key, value)`, in the order of `keys()`; a target takes
them apart ([§10.8](10-tuples.md)). The keys walked are those the map has when the loop
begins: a key removed before its turn is skipped, one added is not visited, and each value is
read at its turn.

```koloq
fn ages_total() -> int32 {
    val ages : map<string, int32> = { "ada": 36, "alan": 41 }
    var total : int32 = 0
    for val (name, age) in ages {
        total = total + age
    }
    return total
}

ages_total() // 77
```

