# 32. Access Modifiers

Class members — attributes, methods, and nested types — may be qualified with an access
modifier that controls their visibility.

## 32.1 The Modifiers

| Modifier | Visibility |
|----------|------------|
| (none) | Public — accessible from anywhere |
| `protected` | Accessible within the class and its subclasses |
| `private` | Accessible only within the declaring class |

## 32.2 Attribute Visibility

```koloq
class BaseClass {
    var a = 1                 // public
    protected var b = 2       // protected
    private var c = 3         // private

    static var d : float64 = 0

    fn init() {}
}
```

## 32.3 Method Visibility

```koloq
class BaseClass {
    fn init() {}

    fn f() { /* public */ }
    protected fn g() { /* protected */ }
    private fn h() { /* private */ }
}
```

## 32.4 Nested Type Visibility

`struct`, `enum`, and `typedef` declared inside a class can carry the same modifiers.

```koloq
class BaseClass {
    struct struct_a { a : int32, b : int32 }
    protected struct struct_b { a : int32, b : int32 }
    private struct struct_c { a : int32, b : int32 }

    enum enum_a { A, B, C }
    protected enum enum_b { A, B, C }

    typedef astruct struct { a : int32, b : int32 }
    protected typedef bstruct struct { a : int32, b : int32 }
    private typedef cstruct struct { a : int32, b : int32 }

    fn init() {}
}
```

## 32.5 Access from Subclasses

A subclass can access public and protected members (its own and inherited), but not
private members of the base class. Here `BaseClass` has the members of §32.2 to §32.4
together:

```koloq no-check
class SubClass extends BaseClass {
    private var c = 4

    fn init() {
        super.init()

        var a = self.a          // public  - OK
        var b = self.b          // protected - OK (subclass)
        var c = self.c          // private - declared here, OK

        var inherited_a = super.a   // inherited public
        var inherited_b = super.b   // inherited protected
    }

    fn i() {}
    protected fn j() {}
    private fn k() {}

    fn fn_access() {
        i()                 // own methods
        j()
        k()
        super.f()           // inherited public method
        super.g()           // inherited protected method
    }
}
```

## 32.6 Accessing Nested Types Externally

Public nested types can be referenced through the class name from outside:

```koloq no-check
var var_struct_a : struct BaseClass.struct_a
var var_struct_a2 : struct SubClass.struct_a    // inherited public nested type
```

## 32.7 Modifiers in Modules

Within modules, the `export` keyword controls module-level visibility, while access
modifiers control class-member visibility. The two are orthogonal: a member must be both
exported (via its enclosing exported class) and public to be usable by importers.
