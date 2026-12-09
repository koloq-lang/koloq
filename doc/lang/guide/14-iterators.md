# 14. Iterators

An iterator produces a sequence of values lazily. The type is written `iterator<T>`.
Iterators are produced by **generator functions** (functions that use `yield`) and are
consumed by `for ... in` loops.

## 14.1 Generator Functions

A function whose return type is `iterator<T>` and that uses `yield` is a generator. Each
`yield` produces the next value; execution resumes after the `yield` on the next request,
with the variables and the loops as they were. `return`, or the end of the body, ends the
iterator.

```koloq
fn generate_numbers() -> iterator<int8> {
    var i : int8 = 0
    while (i < 5) {
        yield i
        i = i + 1
    }
    return
}
```

## 14.2 Consuming an Iterator

Use a `for ... in` loop to iterate over the produced values.

```koloq
fn function_for_iterator(value : int32, iter : iterator<int8>) -> int32 {
    var i : int32 = 0
    for i in iter {
        i++
    }
    return i
}
```

## 14.3 Iterators as Values and Arguments

An iterator is a first-class value: it can be stored in a variable, passed to functions,
and assigned to another binding.

```koloq
fn other() {
    var local_iter : iterator<int8> = generate_numbers()
    var result = function_for_iterator(6, local_iter)
    var local_iter2 : iterator<int8> = local_iter
}
```

## 14.4 Passing a Fresh Iterator Directly

You can pass the result of a generator call directly, discarding the loop result with
`_ =` when you do not need it.

```koloq
fn main() {
    _ = function_for_iterator(5, generate_numbers())
}
```

## 14.5 Iterators in `for` Loops

`for ... in` accepts ranges, arrays, strings, maps, iterators and `Iterable` objects
([§24.7](24-loops.md#247-walking-an-object-iterable)) uniformly:

```koloq
var my_iter : iterator<int8> = generate_numbers()
var total : int8 = 0
for var i in my_iter {
    total = total + i
}
```

See [Loops](24-loops.md) for the full `for` syntax across ranges, arrays, and iterators.
