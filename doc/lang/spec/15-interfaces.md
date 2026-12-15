# 15. Interfaces

**Status: written (2026-11-17).** Rules marked *untested* have no test program yet.

An interface is a contract: the methods and operators a class promises to give, written as
signatures. A value may be typed by an interface and used through it, whatever class made
it; what is built on the contract, for every class that holds it, is an extension on the
interface. An **actor interface** is the contract of an actor class, whose methods are
messages. An interface also **constrains a type parameter** (`<T isfrom Comparable<T>>`),
and a `struct`, an `enum` or a base type holds one for that use only, by an extension.
This chapter defines them. Classes are defined in chapter 8, actors in chapter 11,
generics in 3.13, extensions in 8.10.

Error tests named `core/…` are in `tests/lang/core/programs/`; `regression/…` in
`tests/lang/regression/programs/`; `compiled/…` in `tests/lang/compiled/programs/`;
`code/…` are the cases of `tests/lang/code`.

## 15.1 Declaring an interface

1. `interface Name { ... }` declares an **interface**: a contract of methods and operators
   without a body. It holds methods and operators only, each written as a signature
   (`fn area() -> int32`, `operator < (other : T) -> bool`, 15.10): no field, constant,
   nested type or constructor, no body, no `static`, no visibility, `virtual` or `override`
   (its members are public and virtual by rule), and no type parameter of a method's own.
   Otherwise: `KQC-E318`. *(tested by `core/interfaces`, `core/interface_errors`,
   `regression/lcg__an_isfrom_constraint_on_classes`)*
2. `interface` is a keyword where a declaration starts with it, a name everywhere else. An
   interface may be exported (`export interface Shape`), as a class may. *(tested by
   `core/interface_forms`, `code/20_kq_interface_module`)*
3. An interface is never created: `Shape()` is `KQC-E322`. It has no constructor, and a class
   that implements one calls no constructor of it. *(tested by `core/interface_errors`)*

## 15.2 Interfaces that extend interfaces, and generic interfaces

1. An interface may extend other interfaces, `interface Solid extends Shape`, and only
   interfaces (`KQC-E320`). An interface that extends itself, directly or not, is a cycle
   (`KQC-E227`). *(tested by `core/interface_forms`, `core/interface_cycle_errors`)*
2. An interface may be generic, `interface Box<T>`; its instances are types as those of a
   generic class are (3.13). Its parents may name its type parameters, as a generic class's
   may (`interface Labeled<T> extends Keyed<string, T>`): each instance extends the instance
   of the parent its arguments give. *(tested by `core/interface_forms`,
   `regression/generic_parents__a_parent_names_the_type_parameter`,
   `regression/generic_parents__a_library_parent_names_the_type_parameter`)*

## 15.3 A class that implements interfaces

1. A class names the classes it extends after `extends` and the interfaces it implements
   after `implements`: `class Square extends Base implements Shape, Named`. An interface
   after `extends`, a class after `implements`, an interface named twice, or two instances
   of one generic interface (`implements Box<int32>, Box<string>`): `KQC-E320`. A generic
   class is checked on its instances. `implements` is a keyword there only; a `struct` and an
   `enum` implement nothing (`KQC-E101`). *(tested by `core/interface_errors`,
   `core/interface_rules_errors`, `core/interface_syntax_errors`)*
2. **What a class gives.** A class holds each method of each interface it implements, and of
   the interfaces those extend, under the same name, parameter types and result: declared by
   the class, or by a class it extends. Two interfaces that declare the same method ask for
   one. A method missing: `KQC-E319`, at the class, for each one. The method that holds it is
   a public method of the instance: `private`, `protected` or `static`, it is `KQC-E319` too.
   *(tested by `core/interface_forms`, `core/interface_rules_errors`)*
3. **Virtual by rule.** The method that holds an interface's method is virtual, whether the
   class wrote `virtual` or not, and needs no `override` itself: a class that extends its
   class redefines it with `override`, and a method of the same name and parameters without
   `override` is refused as for any virtual method (`KQC-E276`, 8.8). A method a class holds
   through a class it extends (`class Square extends Base implements Named`, `name` in
   `Base`) is virtual in that class too, when it is compiled with it. A library records the
   method as virtual in its metadata, so a program that extends the class redefines it with
   `override`. *(tested by `core/interface_rules_errors`, `code/21_kq_interface_import`,
   `code/22_kq_interface_kqd_import`, `regression/interface_relays__a_library_method_virtual_by_rule`)*
4. **The relay.** When the class that gives the method is **already compiled** -- a library,
   `.kqs` or `.kqd`, or another unit of the program -- and its method is not virtual, the
   class that names the interface gets a **relay**: a public virtual method of the same name,
   parameters and result, that calls the base's (as `fn name() -> string { return
   super.name() }` would). The relay is the class's: listed among its methods, at the line of
   its declaration, it is what the interface and the class call, and a class that extends it
   redefines it with `override`. The library is not changed, which is the relay's limit: a
   call through a value typed by the base (`var b : Base = square`, or the library's own
   code) runs the base's method, not a redefinition. A method of the base that is virtual
   already gets no relay. *(tested by `regression/interface_relays__*`)*
5. `super` never names an interface: in a class whose parents are interfaces only, or as
   `super<I>`, it is `KQC-E323`. *(tested by `core/interface_rules_errors`)*
6. **An explicit implementation.** A class implements the method `m` of one interface `I` it
   implements by a method written with the interface's name before its own:
   `fn cart_api.v2.CartApi.total() -> float64 { ... }`, `fn Ordered<Weight>.rank(other :
   Weight) -> int32 { ... }`. The interface is written as a type, qualified as anywhere else.
   That method holds `I.m` only: two interfaces that declare the same method -- even with
   two results, which one method cannot give (`fn total() -> int64` and `fn total() ->
   float64`) -- are held by two methods, one of them explicit or both. It is no overload of
   any other method of the class, and the class may have a method `m` of its own beside it,
   which is an ordinary method. *(tested by `regression/lc11__explicit_methods_in_one_unit`)*
7. **Checked against its interface.** The interface is one the class implements, directly or
   through a class it extends, and declares a method of that name, parameter types and result
   (its own or one of an interface it extends); the method is written without `private`,
   `protected`, `static` or `virtual`: it is public, of the instance, and virtual by rule
   (rule 3). Anything else is `KQC-E331`, at the method; an interface declares no explicit
   method (`KQC-E331`). *(tested by
   `regression/lc11__an_explicit_method_implements_a_method_of_its_interface`)*
8. **Reached through its interface only.** An explicit method is called through a value of
   the interface's type -- a variable, a parameter, an element, `cast<I>(x)` -- and runs as a
   message when `I` is an actor interface (15.7). Called on a value of the class (`cart.total()`,
   `self.total()`, `total()` alone in a method), the method `m` is the class's own if it has
   one, an ordinary call; when the class holds `I.m` explicitly only, the call is
   `KQC-E330`, whose message gives the two forms. From inside the class, both reach it:
   `var v : I = self` then `v.total()`, and `cast<I>(self).total()`. A body that both the
   class's own method and the explicit one share goes into a private method they call.
   *(tested by `regression/lc11__an_explicit_method_is_reached_through_its_interface`,
   `regression/lc11__explicit_methods_in_one_unit`)*
9. **Redefined.** A class that extends one with an explicit method redefines it in the same
   form, with `override` (`override fn CartApi.total() -> float64`), and calls the parent's
   with `super.CartApi.total()` -- the one form of a call that names an explicit method
   (`super.cart_api.v2.CartApi.total()` alike). A class that implements `I` again through a
   parent with an explicit method keeps it: the parent's explicit method holds `I.m` for it,
   as any method a parent declares. *(tested by `regression/lc11__explicit_methods_in_one_unit`,
   `regression/lc11__explicit_methods_of_a_static_library`)*
10. **Across libraries.** A library exports an explicit method with its class, and a program
   reaches it through the interface, redefines it and calls it through `super` as in one
   unit, from a `.kqs` or a `.kqd`. Its name in a unit is the interface's last name then the
   method's (`CartApi.total`, `Ordered.rank`): two interfaces of one last name from two
   modules, both implemented explicitly with one method name by one class, are refused as a
   name defined twice (`KQC-E202`). A `.kqd` loaded by `lang.dynlib.load` while the
   program runs fills its classes' tables as one linked when the program starts: every
   interface explicit, or a first parent of the class's own; an actor through two actor
   interfaces. *(tested by `regression/lc11__explicit_methods_of_a_static_library`,
   `regression/lc11__explicit_methods_of_a_dynamic_library`,
   `vm/lc11_explicit_end_to_end`)*
11. **`var` as the interface says.** A method declared `var` holds no interface method that
   is not: a call through the interface, on a value the caller may not change (7.2 rule 1,
   8.4 rule 3: a parameter or a variable without `var`), would reach a method that changes it. It is
   `KQC-E341`, at the method (at the class when a class it extends gives the method). The
   inverse is allowed: a method that changes nothing holds a `var` interface method. An
   interface whose implementations change their object -- a stream that reads, a widget that
   renders -- declares its method `var`. The methods of an actor are messages, which change
   only the actor: the rule does not apply to them. *(tested by
   `regression/var_over_non_var__an_interface_method`,
   `regression/var_over_non_var__the_inverse_is_allowed`; checked against each interface
   that asks for the method, in any order, through a base class, a chain of interfaces and
   a generic one by `regression/var_over_non_var__two_interfaces_in_either_order`,
   `regression/var_over_non_var__a_method_of_the_base_class`,
   `regression/var_over_non_var__a_chain_of_three_interfaces`,
   `regression/var_over_non_var__a_generic_interface`)*

## 15.4 A value of an interface type

1. An interface is a type: of a variable, a parameter, a result, an element, a type
   argument. A value of a class converts to each interface the class implements, directly or
   through a class it extends, as to a class it extends (8.7). *(tested by
   `core/interface_forms`, `compiled/38_interfaces`)*
2. A method called on an interface-typed value runs the method of the object's class (8.8).
   *(tested by `compiled/38_interfaces`)*
3. `x isfrom I` tests whether the object's class implements `I`; `x is I` would test whether
   the object's class *is* `I`, which no object's is: `KQC-E321`, which says to write
   `isfrom`. *(tested by `core/interface_errors`, `compiled/38_interfaces`)*
4. `cast<C>(x)` converts a value typed by an interface, or by a class, to a class `C` that
   implements or extends it: checked when the program runs, a `TypeCastException` when the
   object is not a `C` (9). *(tested by `compiled/38_interfaces`)*
5. A value of an interface type may be `nil`, as a reference of a class (8.8 rule 7). Two of
   them compare by an operator `==` the interface declares, never by identity (8.9 rule 5).
   *(tested by `regression/nil__a_value_of_every_reference`,
   `regression/nil__two_interfaces_without_an_operator`)*

## 15.5 Extensions on an interface

1. `extension<r : R isfrom I>`, `I` an interface, adds its methods to every type that holds
   `I`: a class that implements it, directly or through a class it extends, a subclass, a
   generic instance, and `I` itself. The extension is made **once, on the interface**: in its
   body, `r` is a value of type `I`, and only `I`'s methods (and the extensions on `I`) are
   known there. It is called on a variable of the class or of the interface, on what a call
   returns (`make().read_all()`), from a library's code or a program's, through a `.kqs` or a
   `.kqd`. *(tested by `regression/extension_interfaces__one_unit`,
   `regression/extension_interfaces__through_a_static_library`,
   `regression/extension_interfaces__through_a_dynamic_library`)*
2. `extension<r : R is I>` adds its methods to a value typed by `I` itself only: a class that
   holds `I` is told the extension does not apply (`KQC-E204`). *(tested by
   `regression/extension_interfaces__an_exact_extension_does_not_apply_to_a_class`)*
3. On a generic interface, `isfrom Queue<T>`, the extension is made for each instance of the
   interface. On an actor interface, the extension runs where it is called and sends the
   interface's messages. *(tested by `regression/extension_interfaces__a_generic_interface`,
   `regression/extension_interfaces__an_actor_interface`)*
4. **An extension on an interface is not redefined**, unlike one on a class (8.10 rule 2): a
   class that holds `I` -- itself, through a class it extends, or through an interface that
   extends `I` -- declares no method with the name, parameters and result of an extension
   visible on `I` (`KQC-E325`), since through the class the method would run and through the
   interface the extension. A method the classes must give their own is declared in the
   interface. *(tested by `core/extension_redefined_errors`,
   `regression/extension_interfaces__a_library_extension_is_not_redefined`)*
5. **The limit, warned where it is called.** A class whose unit of declaration does not see
   the extension -- its file does not import the extension's module, in another library or
   in the same one -- is not refused where it is declared. A call `x.m(...)` on a value whose
   type is the class, that selects the class's method where an extension visible there on an
   interface the class holds declares `m` with the same parameters and result, runs the
   class's method, with a warning that names the method, the class, the interface and the
   extension's module (`KQC-W004`); through a value of the interface, the extension runs. A
   class `KQC-E325` refused is not warned as well. *(tested by
   `regression/extension_shadowed__warned_where_the_class_method_runs`,
   `regression/extension_shadowed__warned_through_dynamic_libraries`,
   `regression/extension_shadowed__warned_within_one_unit`)*
6. An extension a library declares on its own generic interface is made for each instance
   the program names: a class of the program, or a generic class of the program, that
   implements `lib.Source<int32>`, and a value typed by the instance (8.10 rule 7).
   *(tested by `regression/extension_generics__a_library_extension_made_for_the_program`,
   `regression/extension_generics__through_a_dynamic_library`)*

## 15.6 Interfaces across libraries

1. A library exports an interface, generic or not, and the classes that implement it; a
   program implements a library's interface, calls a library's class through it, and
   extends a library's class that implements one, whether the library is linked as a `.kqs`
   or loaded as a `.kqd`. *(tested by `code/21_kq_interface_import`,
   `code/22_kq_interface_kqd_import`, `regression/interface_relays__a_base_in_a_static_library`,
   `regression/interface_relays__a_base_in_a_dynamic_library`)*
2. The extensions of a type are kept per type, not per name: a type of the program named as
   one of a library has extensions of its own. *(tested by
   `regression/extension_keys__a_type_named_like_one_of_a_static_library`,
   `regression/extension_keys__a_type_named_like_one_of_a_dynamic_library`)*

## 15.7 Actor interfaces

1. `actor interface Name { ... }` declares an **actor interface**: the contract of an actor
   class, its methods written as signatures. The rules of interfaces apply to it: what it may
   hold (`KQC-E318`), its generic forms, a class that holds each of its methods (`KQC-E319`),
   virtual by rule, and the relay (15.3), `isfrom` (`is` is `KQC-E321`).
   *(tested by `core/actor_interface_forms`, `core/actor_interface_errors`)*
2. An actor interface extends actor interfaces only, and an interface of objects interfaces
   of objects only. An actor class implements actor interfaces only, and an actor interface
   is implemented by an actor class only (`KQC-E320`). An actor interface is never spawned:
   `spawn<I>` is `KQC-E322` (11.2). *(tested by `core/actor_interface_errors`)*
3. **Its messages may leave the program** (a bus, another node): the parameters and the
   result of each of its methods are of **portable** types, checked where the interface is
   declared, whether it is exported or not. A function value, a pointer, a `future`, an
   iterator, or a reference to an actor class (an actor interface's type is portable, and so
   is `Actor`, which names any actor by its identity) is refused, alone or inside an array, a map, a tuple, a variant, a struct or an object -- a field of its class or of the parents, but a `transient` one, which is not copied (10.7): `KQC-E324`. A
   class instance, an array or a map crosses by `mov` or `clone`, as in any message (11.5). A
   method of an actor class that is in no actor interface keeps the rule of 11.5. A type
   parameter is checked on each instance. *(tested by `core/actor_interface_errors`;
   `Actor` by `core/actor_interface_forms` and `lang.actor.Watcher`)*
4. A value of an actor class converts to each actor interface the class implements, and a
   value of an actor interface converts to `Actor`, which names any actor (never the
   reverse: `KQC-E240`); a method called on an actor-interface-typed value is a message, in the three forms of 11.3
   (sent, `await`, `async`), and runs the method of the class the actor was spawned as.
   *(tested by `core/actor_interface_forms`,
   `regression/actor_interfaces__calls_through_an_actor_interface`,
   `regression/actor_interfaces__a_relay_for_an_actor_method`,
   `regression/actor_interfaces__an_actor_called_through_its_second_base`,
   `regression/actor_interfaces__an_actor_of_a_dynamic_library_through_its_interface`,
   `regression/actor_interfaces__a_value_goes_where_actor_is_expected`,
   `regression/actor_interfaces__an_actor_is_not_an_actor_interface`)*
5. **An actor class implements an actor interface explicitly** as a class does (15.3, rules
   6 to 10): each message sent through the interface runs its explicit method. From inside
   the actor, the interface is reached through the actor's reference, `self()` (its class
   `extends Actor`, 11.1): `var me : Counter = self()`, then `me.total()` sends the message;
   `await me.total()` would wait for the actor itself and raises `ActorException`
   (`deadlock: Cart -> Cart`), which the actor may catch. `self` is the actor's object, not
   a reference to it: given where a reference to an actor is wanted -- an actor interface or
   an actor class, by a variable, an argument or `cast` -- it is `KQC-E332`, whose message
   says to write `self()`. *(tested by `regression/lc11__an_actor_implements_explicitly`,
   `regression/lc11__self_is_not_an_actor_reference`)*

## 15.8 In the formats

1. An interface is a type of kind `INTERFACE` (`doc/format/rtti.md` §5.1), placed as a parent
   without fields (§5.3); a library exports it with its `class_data` record flagged
   `interface` (`doc/format/kqo.md` §5).
2. An actor interface is a type of kind `ACTOR_INTERFACE` (`rtti.md` §5.1); a call through it
   names its message by two consecutive constants, the rank in the interface (bits 63 and
   59) and the interface's type id (`rtti.md` §8.3). A library exports it with its
   `class_data` record flagged `actor` and `interface`.
3. An extension that implements interfaces lists them in its `extension_data` record, after
   its functions, and its operators are among its functions as `operator_data` records
   (`kqo.md` §5). A generic extension travels as its source, as a generic function does.
4. An explicit method is a virtual method of its class's type named after the interface's
   type then `.` and its own name and signature key (`cart_api_v2_CartApi.total_s…`,
   `` `geo_Ordered<geo_Weight>.rank_s…` ``; its function `cart_Cart@cart_api_v2_CartApi.total_s…`):
   the virtual machine fills the interface's table with it (`rtti.md` §8.6). An interface the
   class implements explicitly is never its first parent: another parent is placed first, and
   when all of them are implemented explicitly, the empty class `root.__koloq_explicit_base`
   (`rtti.md` §5.3). A library exports the method as a `function_data` record of the class
   with the extension flag, its extended type the interface and its name the method's own
   (`kqo.md` §5); a program never names `__koloq_explicit_base`.

## 15.9 Constraints on a type parameter

1. `<T isfrom I>`, `I` an interface (generic or not, of objects or of actors), constrains
   the type parameter `T` to the types that **hold** `I`: a class that implements `I`,
   directly or through a class or an interface it extends; `I` itself and the interfaces
   that extend it; a `struct`, an `enum` or a base type that holds `I` by an extension
   (15.11). The interface may name the parameter (`<T isfrom Comparable<T>>`). There is no
   colon: `<T: I>` is not Koloq. *(tested by `regression/lcg__an_isfrom_constraint_on_classes`,
   `regression/lcg__a_value_type_holds_an_interface_by_an_extension`)*
2. **Several constraints on one parameter** are written by repeating its name:
   `<T isfrom Hashable, T isfrom Equatable<T>>`; the type given meets each one. The entries
   of a parameter are written one after the other, and an entry written again has a
   constraint (`KQC-E114`, 2.3 rule 3). There is no `and`. `isfrom` and `is` combine:
   `<T is numeric, T isfrom Printable>`, `<I is actor interface, T isfrom Comparable<T>>`.
   *(tested by `regression/lcg__an_isfrom_constraint_on_classes`,
   `regression/lcg__a_parameter_written_again_after_another`,
   `regression/lcg__a_parameter_written_again_without_a_constraint`,
   `regression/lcg__the_combined_form`)*
3. **Where it holds**: a generic function, a generic method, a generic class and a generic
   interface. The constraint is checked **where the type is given**: at the call, for a
   function, its type arguments written or inferred (a type that does not meet it:
   `KQC-E260`, "Type `Plain` does not satisfy constraint `isfrom Ordered<Plain>`"); where
   an instance is named, for a class, an interface or a struct (`KQC-E306`, at that place).
   *(tested by `regression/lcg__the_constraint_is_checked_at_the_call`,
   `regression/lcg__a_class_instance_is_checked_where_it_is_named`, `core/static_checks_errors`)*
4. **The body is checked once, on the template**, when each type parameter of a generic
   function or method is constrained by interfaces (`isfrom` an interface, or the family
   `actor interface`), whether it is called or not: a value of `T` has what its
   constraints declare -- their methods, their operators (15.10) and the comparisons
   derived from them (8.9 rule 3), the extensions on them -- and nothing else, whatever
   the types the calls give. An operator or a method no constraint declares is refused
   there (`KQC-E210`, `KQC-E204`), as are `spawn<I>()` and `T()` (`KQC-E322`). A body with
   a parameter that is free, or constrained by `is` a type or a family of numbers, is
   checked on each instance; so are a generic class and a generic interface. A body
   checked on its template may call another one with its own parameter
   (`sorted<T>(a)` in `smallest<T isfrom Comparable<T>>`): the callee's constraints are
   met by the caller's, and the callee, checked on its own template, is not analysed
   again. *(tested by `regression/lcg__a_constrained_generic_calls_another_with_its_parameter`,
   `regression/lcg__two_templates_with_parameters_of_one_name`)*
   *(tested by `regression/lcg__the_body_is_checked_on_the_template`,
   `regression/lcg__an_actor_interface_parameter_is_not_spawned`,
   `regression/lcg__an_interface_parameter_is_not_created`)*
5. A call of an operator or a method of `I` on a value of `T` is virtual for a class
   (15.3 rule 3), and the direct call of the extension that gives it for a `struct`, an
   `enum` or a base type (15.11). *(tested by `regression/lcg__an_isfrom_constraint_on_classes`,
   `regression/lcg__a_value_type_holds_an_interface_by_an_extension`)*
6. **The family `actor interface`** (3.4 rule 2): `<I is actor interface>` constrains `I` to
   the actor interfaces and the instances of a generic one; a class, even an actor class
   that implements one, an interface of objects and any other type are `KQC-E260` at the
   call. In the body, a value of `I` is sent the messages of the interface it is given as,
   in the three forms of 11.3; `spawn<I>` and `I()` are `KQC-E322`. *(tested by
   `regression/lcg__is_actor_interface_holds_an_actor_interface`,
   `regression/lcg__is_actor_interface_refuses_interface`,
   `regression/lcg__is_actor_interface_refuses_actor`,
   `regression/lcg__is_actor_interface_refuses_number`)*
7. Nothing of a constraint is in the formats: a generic function, class or interface
   travels from a library as its source, and is checked and made for the program's types
   where the program names them; a library's class that implements a library's generic
   interface naming itself (`implements Ordered<Weight>`) meets the constraint. *(tested by
   `regression/lcg__operators_of_a_library`, `regression/lcg__operators_of_a_dynamic_library`,
   `regression/lcg__a_library_class_meets_a_constraint`)*
8. **The text of a value of a type parameter** is what its constraints give, in every generic
   body, whether it is checked on its template (rule 4) or on each instance: `"{x}"` and
   `cast<string>(x)` of a value of `T` -- or of an array, a tuple or a struct instance that
   holds one -- are permitted when `T` is constrained `isfrom Printable` (15.12 rule 2a), or
   by `is` a type or a family whose types have a text (`<T is numeric>`), or in the `then`
   block of `if T isfrom Printable` (3.15 rule 6), and refused where
   the generic is written otherwise (`KQC-E210`, "A value of 'T' has the text its
   constraints give, and they give none: constrain it `<T isfrom root.Printable>` to
   write it"), whether it is called or not, and whatever the calls give. A body checked on
   each instance -- of a function, a method or a generic class, an actor class included --
   is checked once for this, its free parameters standing for types that have no text. So
   an enum or a `struct` written by default (5.11) reaches a generic's text only through an
   extension that declares `Printable`. *(tested by
   `regression/lcg__printable_a_free_parameter_is_not_written`,
   `regression/lcg__printable_a_field_of_a_generic_class_is_not_written`,
   `regression/lcg__printable_a_free_parameter_is_not_cast_to_a_string`,
   `regression/lcg__printable_a_parameter_written_by_its_constraint`)*

## 15.10 Operators in an interface

1. An interface may declare operators, written as signatures as a class declares them
   (8.9): `interface Comparable<T> { operator < (other : T) -> bool }`. Any symbol a class
   may declare may be (`interface Addable<T> { operator + (other : T) -> T }`). No interface
   is known to the compiler by its name. *(tested by
   `regression/lcg__an_isfrom_constraint_on_classes`)*
2. A class that implements the interface declares the operator, or holds it from a class it
   extends; missing, it is `KQC-E319`, as a method is (15.3 rule 2). The operator that holds
   an interface's operator is virtual by rule (15.3 rule 3). *(tested by
   `regression/lcg__a_class_gives_the_operator_of_its_interface`,
   `regression/lcg__an_isfrom_constraint_on_classes`)*
3. An operator of an interface is used on a value typed by the interface and on a value of a
   type parameter it constrains (`a < b`): the operator of the object's class runs. The
   comparisons derived from `<` and `==` (8.9 rule 3) are derived there too. *(tested by
   `regression/lcg__an_isfrom_constraint_on_classes`)*

## 15.11 A value type holds an interface by an extension

1. A `struct`, an `enum` or a base type holds an interface **for a constraint only**: an
   extension on it says it implements the interface, and gives what the interface declares:

   ```koloq no-check
   extension<p : P is struct Point> implements Comparable<struct Point> {
       operator < (other : struct Point) -> bool {
           return p.x < other.x
       }
   }
   ```

   The extension is checked against each interface it names: a method or an operator it
   does not give is `KQC-E319` ("the extension does not give ..., which it says its type
   implements"); a name that is not an interface of objects is `KQC-E320`. On a base type
   -- a number, a family of numbers, `string`, `char`, `bool` -- the operators the language
   has on it are given already (`extension<s : S isfrom string> implements Ordered<S> {}`),
   its text (`operator string`) too; a method is still owed. The interfaces may name the
   extended type by the extension's variable (`Ordered<S>`); on a family of numbers, each
   of its types holds them.
   *(tested by `regression/lcg__an_extension_gives_what_it_implements`,
   `regression/lcg__a_base_type_holds_an_interface_by_its_own_operators`,
   `regression/lcg__a_base_type_holds_an_interface_by_its_own_text`,
   `regression/lcg__a_base_type_gives_what_the_language_has_not`)*
2. The type then meets `isfrom I` (15.9): a generic function constrained by `I` takes its
   values and calls the extension's operators and methods directly, with no table and no
   object. *(tested by `regression/lcg__a_value_type_holds_an_interface_by_an_extension`,
   `regression/lcg__operators_of_a_library`)*
3. **A value does not become a value of an interface type.** `var c : Comparable<int32> = 3`,
   or a `struct Point` given for a parameter of type `Comparable<struct Point>`, is refused
   (`KQC-E240`, `KQC-E260`), with a message that says the type holds the interface for a
   constraint only. *(tested by `regression/lcg__a_value_is_not_a_value_of_an_interface`,
   `regression/lcg__a_struct_is_not_an_argument_of_an_interface`)*
4. An extension on a `struct` or an `enum` may declare operators without naming an
   interface: they are used as a class's are (8.9), with the same derivations, in an
   expression and in a condition. *(tested by
   `regression/lcg__a_value_type_holds_an_interface_by_an_extension`)*
5. A library exports the extension with its operators and the interfaces it implements
   (15.8 rule 3); a program that imports the library, as a `.kqs` or a `.kqd`, meets the
   constraint with the library's type and calls its operators. *(tested by
   `regression/lcg__operators_of_a_library`, `regression/lcg__operators_of_a_dynamic_library`)*
6. **A struct holds `Equatable` and `Hashable` by its fields**, with no extension written:
   - it holds `Equatable<S>` when each of its fields holds `Equatable`, and `Hashable` when
     each of its fields holds `Hashable` and `Equatable`;
   - a field holds them when it is of a base type (15.12 rule 2), a struct that holds them
     (by this rule or by an extension), or an enum or a class that holds them;
   - an instance of a generic struct is judged for its types: `Pair<int32, string>` holds
     `Hashable`, `Pair<int32, array<int32>>` does not;
   - its `==` is the language's, field by field (5.5 rule 6); its `hash()` is made by the
     compiler, in the unit that calls it, from the `hash()` of its fields: `h` starts at
     `0x9E3779B97F4A7C15` and, for each field in the order of the declaration, `h = mix(h ^
     field.hash())`, where `mix` is the finaliser of SplitMix64 that ends the base types'
     hashes. The order of the fields counts; `0.0` and `-0.0` give one hash, as they are
     `==`; the value is not kept from one version to the next (15.12 rule 3).

   A struct with a field that does not hold them is not refused where it is declared: it
   has no `hash()`, and is refused where the interface is asked, with the code of that
   place -- `KQC-E306` where `collections.Set<struct Bag>` is named, `KQC-E260` at the call
   of a function constrained by it --, the message naming the first field that does not
   hold it (`'Bag' does not hold Hashable: its field 'items' (array<int32>) does not`).
   An extension of the struct that gives `==` or `hash()` is the struct's own, and nothing
   is made from its fields: a `hash()` made from every field, beside an `==` that reads
   only some of them, would give two `==` values two hashes. Such a struct holds what its
   extension says it implements (rule 1); one whose extension gives `==` and no `hash()`
   is refused as a key (`'Point' declares == by an extension: give hash() there too`).
   *(tested by `regression/lcg__a_struct_holds_hashable_by_its_fields`,
   `regression/lcg__a_struct_with_a_field_not_hashable`,
   `regression/lcg__a_struct_that_writes_eq_writes_hash`,
   `regression/lcg__a_struct_written_hash_wins`,
   `regression/lcg__a_struct_of_a_library_holds_hashable`)*

## 15.12 The interfaces of the kernel

1. The kernel (`root`, implicit in every program) declares six interfaces: `Iterable<T>` and `Closeable` (6.4, 6.7), and
   `Comparable<T> { operator < (other : T) -> bool }`, `Equatable<T> { operator ==
   (other : T) -> bool }`, `Hashable { fn hash() -> uint64 }` and `Printable { operator
   string () -> string }`. There is no `compare` or
   `equals` method: the operators are the mechanism. They are interfaces like any other
   (15.10 rule 1): a class implements them, a `struct` or an `enum` holds them by an
   extension (15.11), and a `struct` holds `Equatable` and `Hashable` by its fields too
   (15.11 rule 6). *(tested by `regression/lcg__the_base_types_hold_the_kernel_interfaces`)*
2. **The base types hold them**, by extensions of the standard library (`stdext`), one per
   family: the integers, the floating-point numbers, `string` and `char` hold the four;
   `bool` holds `Equatable`, `Hashable` and `Printable`, and is not ordered (`KQC-E260`
   for `isfrom Comparable<bool>`). Their operators and their text are the language's;
   `hash` is written in Koloq.
   *(tested by `regression/lcg__the_base_types_hold_the_kernel_interfaces`,
   `regression/lcg__bool_is_not_comparable`)*
2a. **`Printable`** is held only by a type that declares it, as `Comparable` is: a class
   by `implements Printable` (with its `operator string`, 8.9 rule 6), a `struct` or an
   `enum` by an extension that gives `operator string` and says `implements Printable`
   (15.11). In a generic function constrained by it (`<T isfrom Printable>`), `"{x}"` and
   `cast<string>(x)` write the value's text. A class that declares `operator string`
   without `Printable` still has its text, but does not meet the constraint; nor does an
   enum, a `struct`, a tuple or an array, which a formatted string writes by default
   (5.11) without an extension: each is refused at the call (`KQC-E260`). A generic body
   writes a value of its parameter only under that constraint, or one by `is`, or in the
   `then` block of `if T isfrom Printable` (15.9 rule 8, 3.15 rule 6).
   *(tested by `regression/lcg__printable_held_by_a_class_an_extension_and_the_base_types`, `regression/lcg__printable_not_held_by_an_operator_alone`,
   `regression/lcg__printable_not_held_by_a_struct_shown_by_default`,
   `regression/lcg__printable_not_held_by_an_array_shown_by_default`)*
3. **`hash`**: two values `==` give the same hash, whatever their type among the integers
   (an `int32` and an `int64` of one value); `0.0` and `-0.0` give one hash; a NaN equals
   nothing, and its hash says nothing. **The value of `hash()` is not guaranteed to stay
   the same from one version to the next**: it is a key for a collection, not a
   fingerprint to keep (`hash.of_string` is one, xxHash64). The module `hash` gives no
   `hash()` of its own on a string: there is one, the kernel's. *(tested by `regression/lcg__the_base_types_hold_the_kernel_interfaces`)*
4. **The standard library is written on them** (guide 138.12):
   - the forms of `sort` without a comparator (`sorted`, `sort_in_place`, `binary_search`,
     `is_sorted`, `min`, `max`) take `<T isfrom Comparable<T>>`; the `_by` forms take a
     comparator; an array's `sort()` uses `<` and its `sort_by(cmp)` the comparator;
   - `test.assert_eq` and `test.assert_ne` take `<T isfrom Equatable<T>>`: a tuple, an
     array, or an enum or a `struct` that holds no `Equatable`, is refused at the call
     (`KQC-E260`);
   - an array's `contains`, `index_of` and `remove_value` take an element `isfrom Equatable` and find it
     by `==`; its `sort()` takes an element `isfrom Comparable`, by an extension that
     constrains its element type (7.7 rule 9). An array of an enum, a `struct`, a tuple or
     a variant that does not hold the interface is refused at the call (`KQC-E260`), as
     `test.assert_eq` refuses it; `sort_by` takes a comparator for any element;
   - `collections.Set<T>`, `OrderedMap<K, V>` and `func.Memoizer<K, V>` take their member
     or key `isfrom Hashable` and `isfrom Equatable`: two members `==` are one, they are
     found by `hash()`; `0.0` and `-0.0` are one member, a NaN is never found; a struct
     whose fields hold both is a member or a key with no extension (15.11 rule 6);
   - `bigint.BigInt` declares `<` and `==`; it and `datetime.Date`, `Time`, `DateTime`,
     `decimal.Decimal`, `time.Duration`, `semver.Version`, `uuid.Uuid` implement
     `Comparable` and `Equatable`.
   *(tested by `sort/natural_order`, `collections/hashed_members`, `bigint/ordered`,
   `regression/lcg__assert_eq_takes_an_equatable_type`,
   `regression/lcg__assert_eq_on_an_enum_that_holds_equatable`)*
