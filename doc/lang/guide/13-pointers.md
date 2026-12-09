# 13. Pointers

A pointer holds the address of a value. The type is written `pointer<T>`. Koloq
pointers feature **automatic dereferencing**, which makes most pointer usage transparent.

## 13.1 The Three Pointer Rules

Koloq pointer semantics rest on three rules:

1. **`&` takes the address of a variable.**

   ```koloq
   var x : int8 = 1
   var px : pointer<int8> = &x
   ```

2. **Automatic dereferencing.** Using a pointer where its pointee is expected
   automatically dereferences it.

   ```koloq
   var z = px      // z equals what px points to (x), so z == 1
   ```

3. **`@` returns the address held by the pointer** (operating on the pointer itself
   rather than the pointee).

   ```koloq
   var py : pointer<int8> = @px   // py holds the same address as px
   var k = py                      // k == x == 1 (auto-deref again)
   ```

These rules depend on the types alone, never on what a pointer was given: `var k = py`
is the pointee whether `py` was given `&x` or `@px`, and a pointer to a pointer read as a
value gives the pointer it points to (`var q : pointer<int8> = pp`, `pp` being a
`pointer<pointer<int8>>`). `pp = q` writes `q` where `pp` points; an address goes only
into a pointer of its type (`pp = &p`, `p` being a `pointer<int8>`; `pp = &x`, `x` an
`int8`, is an error). A pointer given another pointer holds the same address
(`var q : pointer<int8> = px`, `q = py`).

Assigning a **value** to a pointer writes through it: `px = 5` stores 5 where `px`
points. In a calculation or a comparison with a value, a pointer is the value it points
to too: `px = px + 1` adds one to what `px` points to, `px > 5` compares it. A pointer
declared `val`, or a parameter, keeps its address but not the value it points to: it is
written through (`p = p + 1`, `ps.x = 9`), never given another address (`p = &y` is an
error). `@p` is read, never assigned: a pointer is given an address by `p = &x`.

The address of a variable or a parameter of a function cannot leave it -- returned, or
put in an attribute or a variable of the module --: the variable is gone when the
function returns, and the compiler refuses it. The first value of a pointer is therefore always an address -- `&x`, `@p`,
`new ...`, another pointer -- or `nil`; `var p : pointer<int8> = x` is a compile-time
error. A variable given an address without a declared type is a pointer:
`var p = &x` is a `pointer<int8>` when `x` is an `int8`.

## 13.2 Declaring Pointers to Various Types

Given these declarations:

```koloq
struct Person {
    name : string,
    age : int8
}

enum Color { RED, GREEN }

var str : string = "Hello"
var arr : array<int8, 5> = [1, 2, 3, 4, 5]
var person : struct Person = { name: "Ann", age: 30 }
var color : enum Color = Color.GREEN
var t : tuple<int8, int8> = (1, 2)
var mymap : map<string, int8> = {"one": 1}
```

a pointer to each is declared with its type:

```koloq
var p : pointer<int8> = nil
var px : pointer<int8> = &x
var pstr : pointer<string> = &str
var parr : pointer<array<int8, 5>> = &arr
var pperson : pointer<struct Person> = &person
var pcolor : pointer<enum Color> = &color
var ptuple : pointer<tuple<int8, int8>> = &t
var pmymap : pointer<map<string, int8>> = &mymap
var ppointer : pointer<pointer<int8>> = &p
```

`new T(v)` allocates a new value of type `T` holding `v` and gives a pointer to it;
`new T`, without a value, allocates the zero value of `T`. For a function type the new
value is a function value: `new fn() -> int8 (my_func)` holds `my_func`, and reading the
pointer as a value gives it back (`var f : fn() -> int8 = p`, then `f()`).

```koloq
fn my_func() -> int8 { return 7 }

var pi : pointer<int64> = new int64(42)
var pz : pointer<string> = new string            // ""
var pf : pointer<fn() -> int8> = new fn() -> int8 (my_func)
```

## 13.3 Transparent Access Through Pointers

Thanks to automatic dereferencing, you can read fields, index, and slice through a
pointer as if it were the pointee:

```koloq
var name = pperson.name      // field access through pointer
var arr_0 = parr[0]           // indexing through pointer
var arr1_4 = parr[1:4]         // slicing through pointer
var map_v = pmymap["one"]     // map access through pointer
```

## 13.4 Working With the Address Itself

Use `@` when you want the address value (for example, to compare against `nil` or to copy
the pointer).

```koloq
var addr = @px
var addr2 = @pperson

var is_nil : bool = @p == nil
```

## 13.5 Pointers and `is`

`is` tests the type a pointer refers to (after auto-deref), while `@p is pointer<T>`
tests the pointer type itself -- in a module as in a function, whatever the pointer was
given: `px is pointer<int8>` is false, as `px` read as a value is an `int8`.

```koloq
var is_int8 : bool = px is int8                 // true (pointee type)
var is_pointer : bool = @px is pointer<int8>       // true (pointer type)
var is_person : bool = pperson is struct Person   // true
var is_array : bool = parr is array<int8, 5>      // true
```

## 13.6 Pointers in Typedefs and Recursive Structures

Pointers enable self-referential data structures via `typedef`.

```koloq
typedef TPerson struct {
    name : string,
    age : int8,
    father : pointer<TPerson>,
    mother : pointer<TPerson>
}

typedef ptrp pointer<TPerson>

var john : TPerson = { name: "John", age: 52, father: nil, mother: nil }
var jane : TPerson = { name: "Jane", age: 50, father: nil, mother: nil }
var bob  : TPerson = { name: "Bob",  age: 25, father: &john, mother: &jane }

var ptr_bob  : ptrp = &bob
var ptr_jane : ptrp = @(bob.mother)   // address held by bob.mother
var mother_name = ptr_jane.name
```

A pointer held by a field behaves as a pointer variable does: read as a value it gives
what it points to, a value written to it goes to what it points to, and a further access
goes through it.

```koloq
var age : int8 = bob.mother.age    // read through bob.mother
bob.mother.name = "Janet"          // changes jane
```

A struct refers to itself through a typedef, as above: the typedef of the struct, or a
typedef of the pointer declared before it (`typedef PersonRef pointer<struct Person>`).
Naming the struct straight in one of its own fields is an error:

```koloq no-check
struct Person {
    name : string,
    mother : pointer<struct Person>   // error: A struct cannot name itself in its fields
}
```

## 13.7 The `nil` Value

`nil` is the null pointer. Uninitialized pointer variables and function-pointer fields
are commonly initialized to `nil`.

```koloq
var ptr_a : pointer<int8> = nil
var is_nil : bool = @ptr_a == nil
```

A pointer declared `nil` is given an address later, wherever it is declared -- in a
module as in a function. The compiler does not follow what a pointer holds: test it
against `nil` (`@p == nil`) before reading through one that may not have been set, or read
through it with `?.` and `??`, which skip a `nil` pointer: `p?.x ?? 0`
([section 20.4](20-logical-comparison-operators.md#204--and--references-that-may-be-nil)).

Reading or writing through a `nil` pointer raises `NullPointerException`, which a
program can catch. So does using an instance never created (`var n : Node` without a
value): reading its fields, writing them, calling one of its methods.

```koloq
var p : pointer<struct Person> = nil
try {
    io.println(p.name)
} catch (e : NullPointerException) {
    io.println("no person")
}
```

A string never assigned is the empty string, not a null reference: reading it raises
nothing.

```koloq
var level : int8 = 3
var current : pointer<int8> = nil      // variables of the module

fn select() {
    current = &level                   // now holds an address
}
```

## 13.8 Pointers and Actors

A raw `pointer<T>` **may not cross an actor boundary** — neither as a message argument
nor as a return value, and not even buried inside an aggregate that is sent. An address
cannot be safely deep-copied or uniquely transferred between isolated actors, so the
compiler rejects it. Pass the pointed-to data itself (a `class`/`struct`/`array`) with
`mov` or `clone` instead. See [Data Passing, `mov` & `clone`](42-data-passing-move.md).
