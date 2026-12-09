# 9. Arrays

An array is an ordered, homogeneous collection. The type is written `array<T, N>` where
`T` is the element type and `N` is an optional fixed size. Omitting `N` (`array<T>`)
denotes an array whose size is not fixed at the type level: a dynamic array, one that
grows and shrinks. `array<T, 0>` is the same type, written with its size 0.

`N` is a constant expression -- an integer, a `const`, a `val` of a module, an operation
on them (`array<int8, N + 1>`) -- from 0 to 2147483647, what `len()` gives. A variable, a
negative size or a larger one is a compile-time error (`KQC-E314`).

## 9.1 Declaration and Initialization

```koloq
var arr : array<int8, 5> = [1, 2, 3, 4, 5]
var dynamic : array<int64> = [1, 2, 3]
var empty : array<int64> = []
```

An array is assigned to an array of the same element type. A variable without a fixed
size takes an array of any size; a fixed-size variable takes one of its own size only.

```koloq
var fixed : array<int8, 5> = [1, 2, 3, 4, 5]
var open : array<int8> = fixed // OK: a copy, of no fixed size
var same : array<int8, 5> = fixed // OK
```

```koloq no-check
var wide : array<int16> = fixed // error: Expression type does not match declared var type
var three : array<int8, 3> = open // error: the same
```

An argument follows a stricter rule: a parameter written without a size (`array<T>`)
takes a **dynamic** array, one the function may grow or shrink, and a fixed-size array
is refused for it (error `KQC-E268`). Copy the array into a variable without a size
first, or give the parameter the size of the array:

```koloq
fn total(xs : array<int8>) -> int32 { return xs.len() }
fn total3(xs : array<int8, 3>) -> int32 { return xs.len() }

var fixed : array<int8, 3> = [1, 2, 3]
var open : array<int8> = fixed
total(open) // OK
total(fixed[1:]) // OK: a slice with a bound has no fixed size (§9.4)
total3(fixed) // OK
```

```koloq no-check
total(fixed) // error: A fixed-size array array<int8, 3> cannot be passed to the
             //        parameter 'xs' of type array<int8>, a dynamic array
```

The receiver of an extension method is the one exception: inside a method of an
extension of every array (`extension<a : A isfrom array<T>>`, §36), `a` may be passed as
it is to a function that takes an `array<T>`, whatever the size of the array the method
is called on.

An array given to a variable is copied, whole: `var b = a` makes `b` an array of its
own, in a module as in a function. A change to one leaves the other as it was. The same
holds wherever an array is written: a field of a struct (`s.items = a`, `{ items: a }`),
an element of a tuple or of an array, a value of a map (`m[k] = a`), an item of a list
literal (`[a]`) each get an array of their own. A parameter is the one exception: it
shares the array it is given (§30).


## 9.2 Element Access

Elements are accessed by index (0-based). The index can be a literal or a variable.

```koloq
var index : int8 = 1
var x : int8 = arr[1]        // 2
var y : int8 = arr[index]    // 2
```

An index outside the array throws `OutOfBoundException` when the program runs. On an
array of a fixed size, a constant index outside it is refused at compile time, and so are
constant slice bounds outside it (§9.4) — error `KQC-E231`:

```koloq no-check
var three : array<int8, 3> = [1, 2, 3]
var a = three[3] // error: Index out of range
var b = three[1:4] // error: Invalid range (a bound is at most the size, 3)
var c = three[3:] // OK: an empty slice
```

## 9.3 Multidimensional Arrays

Arrays can nest to form matrices and higher-dimensional structures.

```koloq
var matrix : array< array<int8, 5>, 5> = [
    [1, 2, 3, 4, 5],
    [6, 7, 8, 9, 10],
    [11, 12, 13, 14, 15],
    [16, 17, 18, 19, 20],
    [21, 22, 23, 24, 25]
]

var ins : int8 = matrix[0][0] // 1
var ins2 : int8 = matrix[0][index] // 2
```

## 9.4 Slices

Slicing produces a sub-array. The forms are `[a:b]`, `[:b]`, `[a:]`, and `[:]` (a full
copy). Slice bounds may be expressions.

```koloq
var range1 : array<int8, 10> = [1,2,3,4,5,6,7,8,9,10]
var range2 : array<int8> = range1[2:5]   // [3, 4, 5]
var range3 : array<int8> = range1[:5]    // [1, 2, 3, 4, 5]
var copy = arr[:] // full copy

var idx : int8 = 1
var part = arr[idx:idx+2]                 // expression bounds
```

The type of a slice comes from the array and from the form written, whatever the array
is — a variable of a module or of a function, a parameter:

- `a[:]` is a copy of the whole array and has its type, its size with it: the copy of an
  `array<int8, 5>` is an `array<int8, 5>`. A bound written `0` counts for none (`a[0:]`
  is the same copy);
- a slice with a bound (`a[i:j]`, `a[:j]`, `a[i:]`) is an array of no fixed size.

```koloq
fn sizes(p : array<int8, 3>) {
    var copy = p[:]        // array<int8, 3>: takes no `append`
    var tail = p[1:]       // array<int8, 0>
    tail.append(9)
}
```

A bound outside the array, or an end before the start (`a[3:2]`), throws
`OutOfBoundException` when the program runs; equal bounds give an empty array
(`a[2:2]`). The `slice(start, end)` method does the same.

A slice is a new array, not a view: assigning to one (`arr[1:3] = [8, 9]`,
`arr[1:3][0] = 5`) is a compile error ("Cannot assign to a slice"). To append the
elements of another array, use `extend` (§49); to change elements, index the array itself.

Slices may be combined with indexing:

```koloq
var ca1 = range1[2:5][0]      // first element of the slice
```

## 9.5 Concatenation

Arrays and slices can be concatenated with `+`.

```koloq
var ar1 = [1, 2, 3] + [4, 5]
var ar2 = [ [1, 2], [3, 4] ] + [ [5, 6], [7, 8] ]
var ar5 = range1[2:5] + range1[5:8] + [12, 13, 14]
```

A concatenation is an array of no fixed size, whatever the sizes of its operands -- as a
slice with a bound is:

```koloq
var x : array<int32, 2> = [1, 2]
var y : array<int32, 1> = [3]
var xy = x + y                // array<int32, 0>: 1, 2, 3
```

## 9.6 Comparison

Arrays support equality (`==`) and inequality (`!=`). Comparisons work between literals,
arrays, slices, and typedef array types.

```koloq
var arr2 : array<int8, 5> = [1, 2, 3, 4, 5]
var comp1 : bool = [ 1,2,3 ] == [ 1,2,3 ]
var comp2 : bool = [ 1,2,3 ] != [ 1,2,4 ]
var comp3 : bool = arr[:] == arr2[:]
var comp5 : bool = [ 1,2,3 ] == arr[:3]
var comp6 : bool = arr == [ 1,2,3,4,5 ]
```

A list literal compared or concatenated with an array takes the type of the array's
elements, as it does when it is assigned to it: each of its numbers must fit that type.

> Only `==` and `!=` are defined for arrays; ordering operators are not.

## 9.7 Arrays of User-Defined Types

Arrays can hold structs, tuples, and nested types. An array nested in the elements is
not created by a zero value (see [Uninitialized Declarations](04-declarations-immutability.md)),
so such arrays are initialized explicitly:

```koloq
struct MyStruct {
    a : int8,
    b : string,
    c : array<int8, 5>
}

var ms : struct MyStruct = { a: 1, b: "x", c: [1, 2, 3, 4, 5] }

var arr17 : array<struct MyStruct, 2> = [ms, ms]
var v = arr17[1].c[2]

var arr18 : array<tuple<int16, struct MyStruct>, 2> = [(1, ms), (2, ms)]
var w = arr18[1][1].a

var arr19 : array<array<struct MyStruct, 2>, 2> = [[ms, ms], [ms, ms]]
var u = arr19[1][1].a
```

Assigning a whole element copies it: `arr17[0] = ms` writes a copy of `ms` into the
array, and a later change to `ms` does not affect it.

## 9.8 Arrays and Typedefs

```koloq
typedef my_array array<int8, 5>

var a : my_array = [1, 2, 3, 4, 5]
var b : my_array = a[:]
var c = a[:2] + b[4:]
```

## 9.9 Type Inference for Arrays

When the type is omitted, the element type and (when fixed) the size are inferred:

```koloq
var arr1 = arr[:]              // array<int8, 5>
var arr2 = [ 1, 2, 3, 4, 5 ]   // array<int32>: dynamic, it takes `append`
var range5 = range1[:]         // array<int8, 10>
var range6 = range1[:] + [11]  // array<int8, ...> (size not fixed)
```

A list written without a declared type is a dynamic array: `var a = [1, 2, 3]` takes
`append`, and is not given to an `array<int32, 3>`. Its elements take the widest of their
types: a float over an integer, the larger of two integers. Small integers of different
signs are computed as §19.1 says and stored as `int32`, as a variable inferred from them
is (§8.3): `[u8, i8]` is an `array<int32>`, its values unchanged; `[u64, i8]` has no
common type (no signed type holds a `uint64`).

```koloq
var arr3 = [ 1, 300, 70000 ]   // array<int32, ...>
var arr4 = [ 1, 5000000000 ]   // array<int64, ...>
var arr5 = [ 1.5, 2 ]          // array<float64, ...>
var arr6 = [ [1, 2], [300] ]   // array<array<int32, ...>, ...>
```

Values that are not all numbers and do not have the same type (`[1, "a"]`) have no
common type: such a list is refused, the error naming two of their types.

## 9.10 Dynamic Arrays and Standard Methods

Dynamic arrays (`array<T>`, or `array<T, 0>`) support the mutating methods of the
standard library, such as `append`, `remove`, `remove_value` (the first element `==` to a value), `insert`,
`pop`, and `clear`; every array,
of a fixed size too, has `len`, `reverse`, `contains`, and `index_of`. See
[`stdext`](49-stdext.md). A method that changes the size, called on an array of a
fixed size, is refused at compile time.

```koloq
var result : array<int32> = []
result.append(5)
var n = result.len()
```
