# 8. Classes

**Status: audited (2026-10-31); 8.14 and 8.15 written (2026-11-18).** Rules marked *untested* have no test program yet.

A class is a reference type that groups attributes and methods, with constructors,
access control, single and multiple inheritance, virtual dispatch and operators. This
chapter defines them. Generic classes are defined with the other generics (chapter 3),
actor classes in chapter 11, the mutability of parameters in chapter 7.

Error tests named `core/…` are in `tests/lang/core/programs/`; run-time tests named
`vmlang/…` are in `tests/vm/lang/programs/`.

## 8.1 Declaration and members

1. A class declares, in any order: attributes (`var`, `val`, optionally `static`),
   constructors (`init`), methods (`fn`), operators (`operator`, 8.9) and nested types
   (`struct`, `enum`, `typedef`, 8.11).
2. A member may be used before its declaration in the class body. *(tested by
   `native_fixes__class_member_order_and_second_base` (tests/lang/regression))*

## 8.2 Constructors

1. A class **must** declare at least one constructor (`Class must have a constructor`).
   There is no implicit one. *(tested by `core/basic_class_errors`)*
2. Constructors are named `init`, may be overloaded by their parameters, and may have
   default values (chapter 7). A constructor cannot be `static`.
   *(tested by `core/basic_class_errors`, `vmlang/181_constructor_default_arguments`)*
3. `C(args)` creates an instance: the constructor of `C` is chosen as an overloaded
   function is (chapter 7); none that matches is a compile-time error.
   *(tested by `core/basic_class_errors`)*
4. **Order of construction.** When `C(args)` runs:
   1. the object is allocated, every attribute holding the zero value of its type
      (chapter 4) — the attributes of every class in its hierarchy;
   2. the initializers of the attributes (`var x : int32 = 5`) run, those of every
      class in the hierarchy, before any constructor body;
   3. the body of the chosen constructor runs; it calls the constructors of its bases
      where it says so (8.7).

   So a constructor of a base already sees the initialized attributes of the subclass.
   *(tested by `vmlang/304_spec_classes`)*
5. A constructor assigns the attributes of the object it builds without the `var` suffix;
   it may carry one (8.4).

## 8.3 Attributes

1. A `var` attribute may be reassigned by a mutating method (8.4) or, if accessible,
   from outside through a mutable reference.
2. A `val` attribute is assigned by a constructor, anywhere in its body, and never
   again: not through an instance (`Cannot reassign immutable variable`), not by a
   method; nothing reached through it can be changed either.
3. **Every constructor must assign every `val` attribute that has no initializer**,
   somewhere in its body; no path analysis is made. A constructor that does not is a
   compile-time error. A `val` of a base is assigned by the constructor of the base,
   never by a subclass's. *(decision L21; tested by `core/val_and_bound_errors`,
   `native_fixes__class_base_val_from_subclass`)*

4. An attribute without an initializer holds the zero value of its type until it is
   assigned (chapter 4). For an attribute of a class, array or map type, that is a null
   reference: a constructor assigns it (`self.items = []`, `self.cache = {}`) before it
   is used. Using a null reference raises `NullPointerException` (8.8), an array or a
   map as a class instance. *(tested by `vmlang/314_null_container_field`)*
5. **The initializers of the attributes of an instance run on the new object, in the
   order of declaration, before the constructor's body** (the base's first). An
   initializer may read the attributes of the object, named alone or through `self`
   (`var b : int32 = a * 10`, `val c : int32 = self.a + self.b`): an attribute declared
   before it holds its initializer's value, one declared after it still its zero value
   (rule 4). What the constructor assigns comes after. The initializer of a `static`
   attribute has no object: it reads no attribute of an instance.
   *(tested by `compiled/37_field_initialisers_read_fields`)*

## 8.4 Methods and `self`

1. In a method, `self` is the instance the method is called on. A member of the class
   may be named without `self.` when no local or parameter has its name.
2. A method may read the attributes of `self`. A method that assigns an attribute of
   `self`, or calls a mutating method on `self`, must carry the `var` suffix after its
   parameter list (`fn bump() var`, `fn pop() var -> T`); otherwise it is a compile-time
   error (`Cannot modify 'self' in non-var method`). What `self` holds counts as `self`: a
   mutating method of an array, of a map or of an extension called on an attribute
   (`self.items.append(x)`, `self.cache.clear()`) is refused as `self.cache[k] = v` is
   (`KQC-E264`). Static attributes are not part of the instance: any method may change them.
   *(tested by `compiler_fixes__a_plain_method_changes_what_self_holds`)*
3. A mutating method may only be called on a place that may change: a `var` variable or
   a `var` parameter. Calling it on a `val`, a plain parameter or the value a call
   returns is a compile-time error. A handler of an actor is called by a message and is
   not concerned (chapter 11).
   *(tested by `core/mutating_receiver_errors`, `core/call_mutation_errors`)*

4. **Overloads across the hierarchy.** The methods of one name of a class and of its
   bases form one set of overloads: a call chooses among them as among those of one
   class (chapter 7), and a method of a subclass hides only the one of the same
   parameters (8.8 rule 4). *(tested by
   `native_fixes__class_overloads_across_hierarchy`)*

## 8.5 Static members

1. A `static` attribute belongs to the class. It is named by its class, `A.count`, to
   read it as to write it; inside a method of the class, its bare name also names it.
   Reaching it through an instance (`a.count`, `self.count`) is a compile-time error.
2. A `static val` is a class constant.
3. A `static` method has no instance: `self` is not available in it. It is called
   through its class (`A.create()`), or through an instance.

   Using `self` in a static method is a compile-time error (`'self' is not available in
   a static method`).

*(tested by `native_fixes__class_static_members` (tests/lang/regression); the refusals by
`core/basic_class_errors` (a static through an instance) and
`native_fixes__class_self_in_static`)*

## 8.6 Access control

| Modifier | A member is accessible from |
|---|---|
| none | anywhere the class is visible |
| `protected` | the class and its subclasses |
| `private` | the class that declares it only |

1. The modifiers apply to attributes, methods, constructors and nested types. Using a
   member where it is not accessible is a compile-time error (`Cannot access private
   member 'x' of class 'A'`). A protected constructor can only be called by a
   subclass's constructor.
   *(tested by `core/basic_class_errors`, `core/class_modifiers_errors`)*
2. In a module, a class used by an importer must be exported, and the member must be
   public: `export` and the access modifiers are independent (chapter 12).

## 8.7 Inheritance

1. `class C extends B` makes `C` a subclass of `B`; `class D extends B, C` lists several
   bases. `C` inherits every attribute, method and operator of its bases.
   *(tested by `vmlang/13_inheritance`)*
2. **Every constructor of a subclass calls a constructor of each base explicitly**:
   `super.init(…)` with one base, `super<B>.init(…)` with several. There is no implicit
   call; a constructor that omits one is a compile-time error (`Inherited constructor
   from Base class must be called`). *(decision L8; tested by
   `core/constructor_override_errors`)*
3. `super.m` names the member `m` of the base; `super<B>.m` that of base `B`, for a call
   or an assignment. A call `super.m(…)` runs the method the base has -- its own, or the
   nearest of its bases' -- never a redefinition below it, even when `m` is virtual.
   *(tested by `vmlang/322_super_call_direct`)*
4. An instance of a subclass may be used where its base is expected, without a cast:
   assigned, passed, returned or stored as its base. `cast<B>(d)` gives the same view of
   `d` as its base `B`. Through that view, the members of `B` are those of the `B` part
   of the instance, whichever position `B` has in the `extends` list: a base that is not
   the first included, assigned, stored, cast, returned or passed to a function, a method
   or an operator. *(first base: tested by `vmlang/13_inheritance`; the members of another
   base called on the instance: `native_fixes__class_member_order_and_second_base`; a base
   that is not the first: `compiled/35_model_b_conversions`,
   `compiler_fixes__a_reference_converts_to_a_base_that_is_not_the_first`)*
5. **Multiple inheritance copies a common base.** In `D extends B, C` where `B` and `C`
   both extend `A`, an instance of `D` holds **two** `A` parts, one through `B` and one
   through `C`, each built by its own path's constructor. Inside `D`, `super<C>.m` names
   the member of the `A` part `C` built, an attribute or a method. *(tested by
   `native_fixes__class_diamond_super_named` and `compiled/36_model_b_diamond`)*
6. **Ambiguity.** A member named without qualification, and found through two bases
   (a common base reached by two paths included), is a compile-time error unless the
   class redefines it. It is named through one base: `super<B>.f()` inside the class,
   `cast<B>(d).f()` outside. A base that reaches the member through a single base of
   its own passes the question on to that base. The members of the root classes
   (`Exception`, `Actor`) are never ambiguous. *(decision L22; tested by
   `core/member_ambiguity_errors`, `vmlang/321_root_members_not_ambiguous`)* Two bases
   that declare a `virtual` method of the same signature are already refused
   (`Virtual function signature 'f()' conflicts between inherited classes`). *(tested
   by `core/class_ambiguity`)*

7. A class may not extend itself, directly or not (`Cycle between symbols: A, B, A`).
   *(tested by `native_fixes__class_extends_itself`)*

## 8.8 Methods, dispatch and references

1. **Virtual methods.** A method marked `virtual` is dispatched on the class the
   instance was created as: calling it through a reference of a base type runs the most
   derived redefinition. *(tested by `vmlang/13_inheritance`,
   `vmlang/170_shadow_method_no_override`)*
2. **`override`.** A redefinition of a virtual method is marked `override` and has the
   same parameters as the method it redefines. A redefinition is virtual in its turn:
   a class further down redefines it with `override` too. `override` on a method that
   no base declares `virtual` or `override`, or with other parameters, is a
   compile-time error. *(tested by `core/class_virtual_errors`,
   `vmlang/170_shadow_method_no_override`)*
3. **A redefinition of a virtual method without `override` is a compile-time error**,
   written `virtual` again or with no keyword. *(decision L20; tested by
   `core/class_virtual_errors`)*
3a. **A redefinition is `var` only when the method it redefines is.** An `override`
   declared `var` of a virtual method that is not is `KQC-E341`: a call through a
   reference of the base, which may not change the object (8.4 rule 3), would reach a
   method that changes it. The inverse is allowed: a redefinition that changes nothing
   redefines a `var` method. A base whose redefinitions change their object declares its
   method `var` (15.3 rule 11 says the same of an interface). *(tested by
   `regression/var_over_non_var__a_virtual_method`,
   `regression/var_over_non_var__the_inverse_is_allowed`)*

4. **Methods that are not virtual** are chosen by the **static** type of the reference.
   A subclass may redefine one without a keyword: calling it through a reference of the
   base type runs the base's method, and so does a call from a method of the base
   (`self.m()` in `A` runs `A.m`). *(tested by `vmlang/304_spec_classes`)*
5. **Virtual calls during construction** are dispatched on the class being created,
   as in Java: a constructor of a base that calls a virtual method runs the subclass's
   redefinition, which sees the initialized attributes of the subclass (8.2 rule 4).
   The same holds while a base that is not the first is built (`super<C>.init(…)` in a
   diamond): the call reaches the redefinition with the right `self`. *(tested by
   `vmlang/304_spec_classes`; the second path of a diamond: `compiled/35_model_b_conversions`,
   `compiler_fixes__a_reference_converts_to_a_base_that_is_not_the_first`)*

6. **References.** A variable of a class type holds a reference: assigning it, passing
   it or returning it shares the instance (`b = a; b.x = 1` changes `a.x`). A copy is
   made with `clone` (chapter 10). *(tested by `vmlang/304_spec_classes`)*
7. **Null reference.** A variable of a class type that is not assigned holds a null
   reference. Calling a method or reading an attribute through it raises
   `NullPointerException`. **`nil` is the null reference**, of every class and interface type:
   it is assigned, returned, given as an argument and held in an element as any reference,
   and `a == nil`, `a != nil` test it. `cast<C>(nil)` and `clone nil` are `nil`; `nil is C` and
   `nil isfrom C` are `false`. A type test of a reference is made when the program runs: it
   is never answered at compile time, a reference may be `nil`. *(tested by
   `vmlang/304_spec_classes`, `regression/nil__a_value_of_every_reference`;
   `nil` refused in a place that is no reference by `native_fixes__class_nil_message`)*
8. **Type tests.** `x is C` is true when the instance was created as `C`; `x isfrom C`
   when it was created as `C` or a subclass of `C` (chapter 3).

## 8.9 Operators

1. A class declares an operator as `operator <symbol> (other : T) -> R`. The left
   operand is the instance; the right one is checked as an argument of a call. The
   symbols that may be declared are the arithmetic `+`, `-`, `*`, `/`, `/:`, `%`, and the
   comparisons `==`, `!=`, `<`, `>`, `<=`, `>=`, the bitwise `&`, `|`, `^`, `<<`, `>>`, the
   unary `-` and `~` (rule 7), the indexers `[]` and `[]=` (rule 8), and the conversion
   `string` (rule 6); another symbol is a
   compile-time error (`KQC-E109`). A comparison must return a `bool`.
   *(tested by `core/class_operator_errors`, `vmlang/15_operator`,
   `vmlang/63_operator_less_than`)*
2. An integer constant given as the right operand must fit the parameter's type, as an
   argument of a function must. *(decision L9; tested by `core/operator_literal_errors`)*
3. Operators are **inherited**. When the class does not declare them, `!=` is **derived**
   from `==` (its negation), and `>`, `<=`, `>=` from `<`: `a > b` is `b < a`, `a <= b` is
   `not (b < a)`, `a >= b` is `not (a < b)`. The derivation from `<` supposes a **total
   order**: of any two values, one is less than the other, or they are equivalent; a type
   whose order is not total (with incomparable values, as a float's NaN) declares its four
   comparisons. An operator the class declares or inherits is used, never a derived one.
   The same derivations hold for the operators of an interface (15.10) and of an extension
   on a `struct` or an `enum` (15.11), in a library's types too. *(decision L9; tested by
   `vmlang/300_operator_inheritance`, `regression/lcg__an_isfrom_constraint_on_classes`,
   `regression/lcg__operators_of_a_library`)*
   The right operand may be an instance of a subclass of the parameter's class, as an
   argument of a call may (8.7 rule 4). *(tested by
   `native_fixes__class_operator_subclass_operand`)*
4. A class may declare several operators of one symbol, for different right operand
   types; a use chooses among them as a call chooses among overloads (7.4).
   *(tested by `vmlang/299_operator_overloads`, `core/operator_overload_errors`)*

5. Without an `==` of its own (or inherited), two objects cannot be compared: `a == b` is a
   compile-time error, `KQC-E210`, which says that two objects compare by an operator `==`
   their class declares -- for a class as for an interface (15.4): an identity never passes
   for an equality of content. A reference is compared with `nil`: `a == nil`, `a != nil`
   (8.8 rule 7). Two actor references are compared by identity (11.9 rule 4). *(tested by
   `native_fixes__class_compare_without_eq`, `native_fixes__class_null_test`,
   `regression/nil__two_objects_without_an_operator`,
   `regression/nil__two_interfaces_without_an_operator`)*
6. **`operator string () -> string`** gives an object its text: `"{o}"` (a format specifier
   then applies to that text) and `cast<string>(o)` call it, and nothing else does (`"a" + o`
   stays refused). It takes no parameter and returns a `string`, else `KQC-E356`. It is a
   method: inherited, and redefined through `virtual` and `override`. An object whose class
   declares none, nor inherits one, has no text: `KQC-E210`, which names the operator. An
   extension may give a struct or an enum an `operator string` (15.11): it then replaces the
   type's display by default (5.11), in a placeholder, through `cast<string>` and inside a
   composite. A type that declares the operator meets `<T isfrom Printable>` only when it
   also declares `root.Printable` (15.12 rule 2a).
   *(tested by `operators__string_of_an_object`, `operators__string_of_the_wrong_shape`,
   `operators__an_object_without_string`, `operators__string_given_by_an_extension`)*
7. **The bitwise and unary operators.** `operator & (o : T) -> R` (and `|`, `^`, `<<`, `>>`)
   takes one parameter, as an arithmetic operator does; `a &= b` and the other compound
   assignments go through it. `operator - () -> R` is the unary minus, an operator of its own
   beside the binary `operator - (o : T)`; `operator ~ () -> R` the complement; both take no
   parameter. Another shape is `KQC-E356`. *(tested by
   `operators__bitwise_and_unary_of_an_object`, `operators__unary_of_the_wrong_shape`)*
8. **The indexers.** `operator [] (i1 : K1, …, in : Kn) -> V` reads an object by one index or
   several: `m[i, j]`. `operator []= (i1 : K1, …, in : Kn, v : V) var` writes it: `m[i, j] = v`,
   the indices then the value; it returns nothing and changes its object. The indices are
   checked as the arguments of a call, and a class may declare several of each, chosen as an
   overloaded call is (a `string` key and an `int32` index side by side). A compound assignment (`m[i] += 1`, `m[i] *= 2`) and
   `m[i]++` read by `[]` and write by `[]=`, **the indices evaluated once**. An object written by
   an index without an `operator []=` is a compile-time error (`KQC-E231`), as is a count of
   indices the operator does not take; another shape is `KQC-E356`. Several indices on an
   array, a map or a string are `KQC-E231`: they take one. A method reads and writes its own
   object the same way: `self[i]`, `self[i] = v`. *(tested by
   `operators__indexers_of_an_object`, `operators__indexers_overloaded`,
   `compiler_fixes__self_read_by_its_class_indexer`,
   `operators__indexer_without_its_writer`,
   `operators__indexer_of_the_wrong_shape`)*

## 8.10 Extensions on classes

1. An `extension<me : C is A>` adds methods to `A`; `isfrom A` adds them to `A` and its
   subclasses (chapter 7 defines extensions in general).
2. When a class and an extension declare a method of the same name and parameters, the
   class's method is called. *(tested by `vmlang/304_spec_classes`)*
3. A method of the class calls a method an extension adds to it through `self`
   (`self.note(...)`), as any of its own; a `var` method of the extension may change the
   instance. *(tested by `compiler_fixes__a_method_calls_an_extension_of_its_class_through_self`
   (tests/lang/regression))*
4. **An extension on an interface.** `extension<r : R isfrom I>`, `I` an interface, adds its
   methods to every type that holds `I`, and is not redefined by a class that holds it
   (`KQC-E325`, warned at the call where the class does not see it, `KQC-W004`): chapter 15,
   15.5.
5. A method an extension gives is called on what a call returns, as on a variable
   (`Base().twice()`). *(tested by `compiler_fixes__an_extension_called_on_what_a_call_returns`)*
6. An extension belongs to the type it names: a class, an interface, a struct, an enum or a
   generic class of another module that has the same name is another type, with extensions
   of its own. A program may name its types like those of the libraries it imports and extend
   them; each extension applies to its own type, the library's code keeps finding its own.
   *(tested by `extension_keys__*` (tests/lang/regression))*
7. An extension a library declares on its own generic class or generic interface is made for
   each instance the program names: `lib.Box<int32>(4).shown()`, a class of the program, or
   a generic class of the program, that implements `lib.Source<int32>`, a value typed by the
   instance; with `isfrom` or `is` (rule 4), in a `.kqs` or a `.kqd`, beside the instances the
   library made for itself. *(tested by `extension_generics__*` (tests/lang/regression))*
8. An extension of an enum is called on a member written with its module's path
   (`lib.Color.BLUE.describe()`), as on a variable of the enum. *(tested by
   `extension_enums__*` (tests/lang/regression))*

## 8.11 Nested types

1. A class may declare `struct`, `enum` and `typedef` types, with access modifiers.
   Outside the class they are named `C.Name`, after the kind of a struct or an enum
   (`struct C.S`, `enum C.Color`; `C.Id` for a typedef), subject to access (8.6); a
   subclass inherits the public and protected ones (`struct D.S` names the `S` of a base
   of `D`).
   *(tested by `core/class_modifiers_errors`)*

## 8.12 A class in pieces: `partial class`

1. A class may be written in several pieces, each declared `partial class Name`, at the
   top level of the files of one unit: one program, or one module (12.1). The pieces are
   one class: what any of them declares is a member of it, `self` and `super` name the
   same object in all of them, and `private` and `protected` (8.6) hold for the class,
   not for a piece. *(tested by `partial_classes__a_class_written_in_pieces`
   (tests/lang/regression))*
2. The members of the class are those of its pieces in the order the unit reads them:
   its files in name order, then each file from its start. The layout of its attributes
   follows that order, so the same sources always give the same class. A class written in
   pieces compiles to the code of the same class written in one piece with its members in
   that order.
3. One piece at most carries the header: `export`, `extends`. The others
   write `partial class Name` only, with the type parameters of a generic class repeated
   by the same names (`partial class Box<T>`); `export required` goes on the first piece.
   Otherwise: `KQC-E113` (`only one piece of class 'Name' carries ...`; `the pieces of
   class 'Name' have the same type parameters ...`). *(tested by
   `partial_classes__two_pieces_carry_the_header`,
   `partial_classes__the_pieces_have_other_type_parameters`)*
4. A class and an actor class are different things: every piece of an actor class is
   written `partial actor class Name`, every piece of a class `partial class Name`.
   Otherwise: `KQC-E113` (`class 'Name' is an actor class in one piece and a class in
   another ...`). *(tested by `partial_classes__an_actor_class_in_pieces`,
   `partial_classes__an_actor_piece_and_a_class_piece`,
   `partial_classes__a_class_piece_and_an_actor_piece`)*
5. Every piece is `partial`: a class declared without it has no other piece
   (`KQC-E113`, `class 'Name' is written in pieces ...`, `class 'Name' is already declared
   without partial ...`). A member declared in two pieces is declared twice (`KQC-E201`).
   *(tested by `partial_classes__a_piece_without_partial`,
   `partial_classes__a_piece_after_a_class_without_partial`,
   `partial_classes__a_member_written_in_two_pieces`)*
6. A generic class that a module exports is written in one piece: its library carries
   it as it is written, for the units that import it to make its instances (3.13)
   (`KQC-E113`, `an exported generic class is written in one piece`).
   *(tested by `partial_classes__an_exported_generic_class_in_pieces`)*
7. A piece is no class of its own: pieces in different units (two modules, or a program
   and a module) are different classes, and a piece is never nested in a class or a
   function.

## 8.13 Interfaces

1. Interfaces -- their declaration, the classes that implement them, a value of an
   interface type, the extensions on an interface, actor interfaces -- are defined in
   chapter 15.

## 8.14 Fields left out of a copy: `transient`

1. An attribute of an instance declared `transient` (`transient var cache : Table = …`,
   `transient val handle : int64 = …`) is **not copied**: `clone` (10.2), a message or a
   reply to an actor (11.5), and `deserialize` (10.5) leave it zero in the copy, then give
   it by its initializer. A `transient` attribute is one whose value only makes sense in the
   process and the object that made it: a handle into a native table, a cache, a context
   built from the other fields. *(tested by `lc4__a_transient_field_is_given_after_the_constructor`
   (tests/lang/regression), `vmlang/376_exclusive_and_transient`)*
2. **Its initializer runs once the constructor's body has run**, at its end and at each
   `return` of the body, and on each copy, after the other fields are copied; the
   initializers of a base's `transient` attributes run first. It may read every other
   attribute (`transient val label : string = "cache of " + self.name`). Without an
   initializer, the attribute holds the zero value of its type. *(tested by
   `lc4__a_transient_field_is_given_after_the_constructor`,
   `vmlang/376_exclusive_and_transient`)*
3. The constructor neither assigns nor reads a `transient` attribute: its initializer
   gives it, after the body (`KQC-E327`, `'label' is `transient`: the constructor neither
   gives nor reads it -- its initializer gives it, once the constructor's body has run`).
   The methods use it as any other attribute. *(tested by
   `lc4__the_constructor_does_not_give_a_transient_field`)*
4. A `static` attribute is not `transient`: it belongs to no instance (`KQC-E104`, `a
   `static` attribute is not `transient`: only a field of an instance is left out of a
   copy`). *(tested by `lc4__a_static_attribute_is_not_transient`)*
5. The virtual machine finds the code that gives the `transient` attributes of a class
   by the name `Class@__init_transient__` (a private function the compiler writes for each
   class with such an attribute, `rtti.md`).

## 8.15 Objects that are never copied: `exclusive class`

1. A class declared `exclusive class Name` has objects that are **never copied**: each one
   stands for a resource the process holds once -- an open file, a socket, a child process,
   a native library -- and two copies would close it twice, or write it from two places.
   `exclusive` is written before `class` (and before `partial`: one piece declared
   `exclusive` makes the whole class so). *(tested by
   `lc4__one_exclusive_piece_makes_the_class_exclusive`)*
2. **A class is exclusive** when it is declared so; when it extends an exclusive class;
   or when one of its attributes that is not `transient` holds an exclusive class --
   directly, or through an array, a map (its keys or its values), a struct, a tuple or the
   member of a variant, at any depth. An instance of a generic class is exclusive when
   its type arguments make it so (`Box<File>`, not `Box<int32>`). An actor class is never
   exclusive: an actor is named by its reference (11.9). *(tested by
   `lc4__an_exclusive_class_is_not_cloned`, `vmlang/376_exclusive_and_transient`)*
3. `exclusive` is refused on an actor class, a struct (a value, copied by assignment) and
   an interface (the classes that implement it are exclusive or not): `KQC-E104`.
   *(tested by `lc4__an_actor_class_is_not_exclusive`, `lc4__a_struct_is_not_exclusive`,
   `lc4__an_interface_is_not_exclusive`)*
4. What an exclusive object refuses: `clone` (10.2 rule 5), a copy to an actor (11.5
   rule 7), `serialize` (10.5 rule 7), and a type parameter constrained `is not exclusive`
   (3.13 rule 2), at compile time. It is given to an actor by `mov`, which empties
   the original (10.3 rules 2 to 5). It does not cross an actor interface (15.7,
   `KQC-E324`).
5. A program reads which classes are exclusive in the RTTI: the compiler lists them in
   the block `XCLS` (`rtti.md`), and the virtual machine computes rule 2 again for the
   types it loads, through a map too (by the tuple of its key and value types the RTTI
   gives each map type).
6. **The standard library** declares exclusive the classes that hold a native resource:
   `io.file.File`; `net.socket.Socket` and `RawSocket`; `net.tls.TlsSocket` and `TlsContext`;
   `process.Child` and its pipes; `crypto.Hasher`; `compress.Inflater`, `InflateReader`
   and `TarStream`; `term.RawModeGuard`; `fs.FileLock`; `fs.watch.Watcher`;
   `lang.dynlib.Module`; `lang.ffi.Library`; and, by rule 2, what holds one
   (`io.file.FileReader`, `net.tls.TlsServerSocket`, a `TcpStream`). `regex.Regex` and
   `net.http.Client` are not: their native part is `transient`, made again for a copy.
   Each of them raises an exception that says so when it is used closed, or emptied by
   `mov`: reading a closed file raises `io.IOException` (`the file
   is closed`); the end of a file is not an error (`read` returns `""`).


## 8.16 Classes never created: `abstract class`

1. `abstract class C` declares a class that is never created: `C()` and, for an actor class,
   `spawn<C>()` are refused (`KQC-E351`), and `lang.reflect.create` refuses it
   (`ReflectException`, `cannot create a C: it is abstract`). `abstract` is a keyword only at the
   start of a class's declaration, before `class`, `actor`, `partial` or `exclusive`; elsewhere
   it is an identifier (1.3).
2. `abstract fn m(params) -> T`, a member of an abstract class, declares an **abstract method**:
   a signature without a body, virtual by rule, that a subclass redefines with `override`
   (8.10). Its other methods call it as any virtual method. An abstract method with a body,
   `static` or `private`, or in a class that is not abstract, is `KQC-E352`.
3. A class that is not abstract redefines every abstract method it inherits; one it leaves is
   `KQC-E353`, naming the method and the class that declares it. A class that leaves one is
   written `abstract` itself.
4. An abstract class may have fields, constructors that its subclasses call (`super.init`),
   and methods with a body. One that declares no constructor asks none of its subclasses.
5. Every piece of an abstract class written in pieces says `abstract`: `abstract partial class
   C` (8.12); a piece that omits it is `KQC-E113`.
6. A library carries its abstract classes and methods (its metadata, `kqo.md` §5): a program
   that extends one through a `.kqs` or a `.kqd` redefines its abstract methods. In the binary,
   an abstract method is a method entry with the modifier `abstract` (`rtti.md` §5), without
   code.
   *(tested by `regression/abstract__a_class_and_its_subclasses`,
   `regression/abstract__a_class_of_a_library`, `regression/abstract__a_class_of_a_dynamic_library`,
   `regression/abstract__an_abstract_class_is_not_created`,
   `regression/abstract__an_abstract_actor_class_is_not_spawned`,
   `regression/abstract__an_abstract_method_has_no_body`,
   `regression/abstract__an_abstract_method_in_a_class_that_is_not`,
   `regression/abstract__an_abstract_method_is_not_static`,
   `regression/abstract__a_class_that_leaves_an_abstract_method`,
   `regression/abstract__a_class_of_a_library_left_abstract`,
   `regression/abstract__every_piece_of_an_abstract_partial_class`)*
