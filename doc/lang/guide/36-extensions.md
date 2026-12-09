# 36. Extensions

An **extension** adds methods to an existing type without modifying its declaration.
Extensions can target primitives, composite types, structs, enums, classes, and generic
types. They are the mechanism behind much of the standard library.

## 36.1 Extension Syntax

An extension binds a **receiver name** to the value being extended and constrains the
receiver type with `is` or `isfrom`:

```
extension< receiver : TypeVar <is|isfrom> TargetType > {
    // methods, referencing 'receiver'
}
```

Inside the body, the receiver name (e.g. `myself`) refers to the value the method is
called on, and the type variable (e.g. `T`) refers to its type.

## 36.2 Extending Primitives

```koloq
extension<myself: T isfrom float64> {
    fn half() -> T {
        return myself / 2.0
    }
}

var x : float64 = 4.0
var y = x.half()                           // 2.0
```

```koloq
extension<myself: T isfrom string> {
    fn twice() -> string { return myself + myself }
    fn bracketed() -> string { return "[" + myself + "]" }
}

var s : string = "Hello"
var doubled : string = s.twice()           // HelloHello
var chained : int32 = s.twice().len()      // 10: methods chain
```

## 36.3 Multiple Extensions Add Up

Several extensions on the same type contribute additional methods.

```koloq
extension<myself: T isfrom string> {
    fn shout() -> string { return myself.upper() + "!" }
}

var loud : string = s.shout()              // HELLO!
var both : string = s.bracketed().shout()  // [HELLO]!
```

## 36.4 Extensions and Typedefs

An extension on a base type also applies to typedefs of that type.

```koloq
typedef mystring string

fn twice_world() -> string {
    var mystr : mystring = "World"
    return mystr.twice()                   // string extension applies
}
```

## 36.5 `is` vs `isfrom` in Constraints

- `is TargetType` matches the **exact** type.
- `isfrom TargetType` matches the type **and its derivations** (typedefs, families,
  subtypes).

```koloq
extension<myself: T is tuple<int8, int8>> {         // exact tuple type
    fn sum() -> int8 { return myself[0] + myself[1] }
}

extension<myself: A isfrom map<int32, int32>> {     // map and derivations
    fn has_zero() -> bool { return myself.contains(0) }
}
```

## 36.6 Extending Enums, Maps, and Structs

```koloq
enum Color { RED, GREEN, BLUE }

struct Person {
    name : string,
    age : int32
}

// enum
extension<myself: T is enum Color> {
    fn is_red() -> bool { return myself == Color.RED }
}

// struct
extension<myself : S is struct Person> {
    fn greeting() -> string { return "Hello, {myself.name}" }
}

var c : enum Color = Color.RED
var red : bool = c.is_red()                               // true
var person : struct Person = { name: "Ada", age: 36 }
var hello : string = person.greeting()                    // Hello, Ada
```

## 36.7 Generic Extensions

The type variable can be generic, allowing one extension to cover an entire family of
instantiations.

```koloq
// All arrays of any element type
extension<myself : A isfrom array<T>> {
    fn last_index() -> int32 { return myself.len() - 1 }
}

// Arrays with a fixed size of 3
extension<myself: A isfrom array<T, 3>> {
    fn middle() -> T { return myself[1] }
}

// All maps
extension<myself: A isfrom map<K, V>> {
    fn entry_count() -> int32 { return myself.len() }
}

// All pointers
extension<myself: A isfrom pointer<T>> {
    fn is_set() -> bool { return @myself != nil }
}

var three : array<int32, 3> = [4, 5, 6]
var last : int32 = three.last_index()      // 2
var mid : int32 = three.middle()           // 5
```

Generic structs and classes can be extended too, capturing the parameter:

```koloq
struct GenPerson<T> {
    name : string,
    field : T
}

class GenClass<T> {
    var value : T
    fn init(value : T) { self.value = value }
}

extension<myself : S is struct GenPerson<T>> {
    fn f(t : T) -> T { return t }
}

extension<myself: C isfrom GenClass<T>> {
    fn get() -> T { return myself.value }
}
```

## 36.8 Extending Classes

```koloq
class A {
    fn init() { return }
    fn foo() -> bool { return true }
}

extension<myself: C is A> {
    fn bar() -> bool { return true }
}

var class_a = A()
var b = class_a.bar()      // method added by the extension
```

The class's own methods call the extension's through `self`, as their own: here a method of
`A` could write `self.bar()`. An extension declared `isfrom A` adds its methods to the
subclasses of `A` too. To write one class in several files with its attributes, `self` and
its private members shared, see [`partial class`](31-classes.md#319-a-class-in-several-files-partial-class).

An extension on an **interface** (`extension<s : S isfrom Shape>`) applies to every class that
holds it, and is not redefined by them: see [section 138.6](138-interfaces.md#1386-extensions-on-an-interface).

## 36.9 Mutating Extension Methods

Extension methods that mutate their receiver must use the `var` suffix (see [Mutating
Methods](35-mutating-methods.md)). This is how the standard library declares dynamic-array
methods such as `append`:

```koloq no-check
extension<nx_array : A isfrom array<T,0>> {
    fn append(value: T) var {
        stdext.__array_append<T>(nx_array, &value)
    }
}
```

## 36.10 Exporting Extensions

Extensions can be exported from modules so that importers gain the added methods. The
standard library uses this extensively (see [`stdext`](49-stdext.md)); this is how
it gives every string its `len`:

```koloq no-check
export extension<str : S isfrom string> {
    fn len() -> int32 { return str_len(str) }
}
```

## 36.11 One Method from Several Places

Two extensions may give a type the same method: the same name and the same parameter
types (with other parameter types, they are overloads that the arguments choose between).
Where each comes from decides which one a call runs (spec 7.7 rule 6). The places are
three: the program or library being compiled -- the *unit* --, a module it imports, and the
language itself: the methods every program has without an import (`len()` and `hash()` of
a `string`, `abs()` of a number, `contains` of an array...).

- **A unit sees its own extensions first.** An extension the unit declares wins, for the
  unit's own calls, over one of the same signature from an imported module or from the
  language. The compiler warns at the extension (`KQC-W005`) and builds the program.
- **Two that come from elsewhere are ambiguous at a call.** Importing two modules that give
  `string` a `shout()` is not an error; `s.shout()` is (`KQC-E343`), and so is a method of
  the language that an imported module gives too: the imported one does not win. The
  message names both, and how to call each.

Here the program declares its own `hash()` for strings, which the language gives too: its
call runs the program's own, and the language's is still called by the name of the type:

```koloq
extension<myself : S is string> {
    fn hash() -> uint64 { return 1 }
}

var word : string = "hi"
var mine : uint64 = word.hash()                  // 1: this unit's own
var given : uint64 = string.hash(word)           // the language's
```

### Qualified calls

A call names the extension it means with its **qualified form**, the value it is called on
written first (spec 7.7 rule 7):

- `module.method(value, args...)` for a method an imported module gives -- the module as the
  file names it, its alias when it has one;
- `type.method(value, args...)` for a method the language gives, `type` the name of the
  value's type: `string`, the number's own type (`int32`, not the family `int`), `array`,
  `map`.

```koloq
var name : string = "ada"
var upper : string = string.upper(name)          // ADA, as name.upper()
var n : int32 = -4
var size : int32 = int32.abs(n)                  // 4
var xs : array<int32> = [1, 2]
array.append(xs, 3)                              // a `var` method changes xs: [1, 2, 3]
var has_three : bool = array.contains(xs, 3)     // true
```

With two modules of your own -- they are compiled as libraries, which a single example
cannot show, so this one is not run --, `loud` and `shouty` each giving `string` a `shout()`:

```koloq no-check
import loud
import shouty as sh

var s : string = "hi"
var a : string = loud.shout(s)                   // loud's
var b : string = sh.shout(s)                     // shouty's, by its alias
var c : string = s.shout()                       // error[KQC-E343]: given by module loud and by module shouty
```

The value may be a literal or an operation (`string.hash("hi")`): it is evaluated once,
before the statement. That is refused where the statement could run it more often or less
than the call -- the condition of a `while`, the right operand of `and` or `or`, a branch of
`?:`, a lambda --: there, give the value a variable first.

A program compiled earlier keeps the method it was compiled to call: the choice is the
compiler's, never made at run time. And the language's own methods grow by one rule: a
method joins them only if no module of the standard library already gives it to the same
type, so a program that imports a standard module never finds a call of a new method of
the language ambiguous.

## 36.12 Constraining What the Extended Type Holds

An extension of `array<T>` or `map<K, V>` can constrain the type parameters its type
introduces, written after it as a generic function's constraints are (chapter 28). Its
methods then apply only to the arrays, or maps, whose types meet them:

```koloq
extension<myself : A isfrom array<T>, T isfrom Comparable<T>> {
    fn largest() -> T {
        var best : T = myself[0]
        for var e in myself {
            if best < e {
                best = e
            }
        }
        return best
    }
}

var scores : array<int32> = [4, 9, 2]
var top : int32 = scores.largest()          // 9
var names : array<string> = ["pear", "fig"]
var last : string = names.largest()         // "pear"
```

On an array whose element is not `Comparable` the call is refused, and the message names
the constraint (`KQC-E260`):

```koloq no-check
var flags : array<bool> = [true, false]
var b : bool = flags.largest()
// error[KQC-E260]: 'largest' does not apply to array<bool>: Type bool does not satisfy
// constraint isfrom Comparable<bool> of its extension
```

A constraint names only `T` of an array, or `K` and `V` of a map (`KQC-E349` for another
name). The language's arrays are written this way: `contains`, `index_of` and
`remove_value` take an `Equatable` element, `sort()` a `Comparable` one. A `struct` is
`Equatable` when its fields all are ([section 15.9](15-structs.md#159-structs-as-keys)) or
when an extension says it implements `Equatable` and gives its `==`; an enum only by such an
extension (138.11): an `==` declared alone does not make it hold the interface. A tuple or a variant is never `Equatable`, although `==`
compares two of them: search an array of them with a loop, and sort it with `sort_by`.
