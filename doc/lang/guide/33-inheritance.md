# 33. Inheritance

A class can extend one or more base classes with the `extends` keyword, inheriting their
attributes and methods. Koloq supports **single** and **multiple** inheritance,
virtual dispatch, and method overriding. A class holds an interface with `implements`
([Interfaces](138-interfaces.md)).

## 33.1 Single Inheritance

```koloq
class A {
    var x: int8 = 0
    fn init() { return }
    fn foo() -> bool { return false }
}

class B extends A {
    fn init() {
        super.init()        // call the base constructor
    }
}
```

A subclass instance can use inherited members:

```koloq
var b = B()
var b_foo = b.foo()  // inherited method
var b_x = b.x        // inherited attribute
```

## 33.2 `super` — Accessing the Base Class

`super` accesses base-class members and the base constructor.

```koloq
class Base {
    var a : int8 = 1
    var b : int8 = 2
    fn init() {}
    fn f() {}
    fn g() {}
}

class Sub extends Base {
    fn init() {
        super.init()
    }
}
```

**Every constructor** of a subclass calls a constructor of each base, explicitly: a
second `init` that does not is refused (`Inherited constructor from Base class must be
called`), as the first one is. There is no implicit call.

Inside methods, `super.member` reaches the parent's attribute or method:

```koloq
class Reader extends Base {
    fn init() { super.init() }

    fn sum() -> int8 {
        var super_inherited_a = super.a
        var super_inherited_b = super.b
        return super_inherited_a + super_inherited_b
    }
}
```

## 33.3 Multiple Inheritance

A class may extend several bases by listing them after `extends`. When base constructors
or members must be disambiguated, use the qualified `super<BaseName>` form.

```koloq
class C {
    var y : bool = false
    fn init() { return }
    fn func_c() -> bool { return false }
}

class D extends C, B {
    fn init() {
        super<B>.init()  // call B's constructor
        super<C>.init()  // call C's constructor
    }

    // Override without 'virtual'
    fn func_c() -> bool {
        return false
    }
}
```

Members from all bases are available on the derived instance:

```koloq
var d = D()
var d_bool = d.func_c()
var d_y = d.y        // from C
var d_x = d.x        // from B's base A
var d_foo = d.foo()  // from A through B
```

## 33.4 Qualified `super<Base>` for Members

`super<Base>` selects the member from a specific base, including for assignment:

```koloq no-check
class SecondBase {
    var a : int8 = 0
    fn init() {}
    fn f() {}
    fn h() {}
}

class SubDouble extends Base, SecondBase {
    fn init() {
        super<Base>.init()
        super<SecondBase>.init()
    }

    fn call_inherited() var {
        super<Base>.f()
        super<SecondBase>.f()

        super<Base>.a = 1
        super<SecondBase>.a = 2

        g()        // unambiguous inherited methods can be called directly
        h()
    }
}
```

A member that two bases both provide -- `f` and `a` above, or a member of a common base
reached through both -- cannot be named alone: `f()`, `self.a` or `c.f()` is an error
(`'f' is inherited from both 'Base' and 'SecondBase': name it through one base`). Name it
through one base (`super<Base>.f()` inside the class; outside, `cast<Base>(c).f()`, whichever
position `Base` has), or redefine it in the class. The members of `Exception` and `Actor` are never ambiguous.

## 33.5 Virtual and Override

A method marked `virtual` can be overridden in subclasses. The overriding method is
marked `override`.

```koloq
class Shape {
    fn init() {}

    virtual fn f() {
        // base implementation
    }
}

class Circle extends Shape {
    fn init() { super.init() }

    override fn f() {
        // overriding implementation
    }
}
```

A redefinition is virtual in its turn: a class that extends `Circle` redefines `f` with
`override` again, and a call through a `Shape` reference runs the most derived one.

A method that is not `virtual` may be redefined without a keyword (as shown with `func_c`
in §33.3); it is then chosen by the static type of the reference. The `virtual`/`override`
pair enables virtual dispatch.

Redefining a virtual method without `override` -- with no keyword, or with `virtual` again
-- is an error (``The method 'f' redefines a virtual method: mark it `override` ``).
`override` on a method no parent has is an error (`Override function must override a
virtual function`), and so is one whose parameters differ from the parent's (`override of
'f' must match the inherited virtual signature`).

## 33.6 Upcasting

A derived instance can be cast to one of its base classes to select that base's view of
overloaded members:

```koloq
var c_cast = cast<C>(d)       // d : D extends C, B
var c_bool = c_cast.func_c()  // calls C's view
```

A reference converts to any of its bases, the second one included -- assigned, passed,
stored in an array, cast or returned. Converted to `B`, a `D` is its `B` part: `B`'s
members read and write that part, and its virtual methods still run `D`'s redefinitions.

## 33.7 Type Tests Across Hierarchies

```koloq
var b_is_a = b is A         // exact relationship test
var b_is_b = b is B
var b_isfrom_a = b isfrom A     // derives-from test
```

See [Type Operators](21-type-operators.md) for the full `is` vs `isfrom` semantics.

## 33.8 Generic Inheritance

Generic and non-generic classes interoperate in inheritance — a generic class may extend
a normal class, a normal class may extend a generic class with a concrete argument, and a
generic class may extend another generic class. See [Generics §18.4](18-generics.md).

## 33.9 Abstract Classes

An **abstract class** is never created: it gives its subclasses fields, constructors and
methods, and leaves some methods for them to write. An **abstract method** is a signature
without a body; a subclass redefines it with `override`, and the class's other methods call
it as any virtual method:

```koloq
abstract class Figure {
    var label : string
    fn init(label : string) {
        self.label = label
    }
    abstract fn surface() -> float64
    fn report() -> string {
        return self.label + ": {self.surface()}"
    }
}

class Tile extends Figure {
    var side : float64
    fn init(side : float64) {
        super.init("tile")
        self.side = side
    }
    override fn surface() -> float64 {
        return self.side * self.side
    }
}

val f : Figure = Tile(3.0)
io.println(f.report())                    // prints tile: 9.0
```

The compiler refuses what would leave a method without a body:
- `Figure("x")` -- an abstract class is never created, one of its subclasses is (`KQC-E351`);
  `spawn<W>()` of an abstract actor class too;
- an abstract method with a body, `static` or `private`, or in a class that is not abstract
  (`KQC-E352`);
- a class that is not abstract and leaves an abstract method it inherits without a
  redefinition (`KQC-E353`): redefine it, or write the class `abstract` too.

`abstract` is a keyword before `class` (and `actor class`, `partial class`, `exclusive class`)
and before `fn` in a class's body only; elsewhere it is a name. Every piece of an abstract
class in pieces says it: `abstract partial class` (31.9). A library's abstract class is
extended by a program as any other class.
