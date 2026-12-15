# 3. Types

**Status: audited (2026-10-31).** Rules marked *untested* have no test program yet.

This chapter defines the types of Koloq, how their values are copied or shared, how a
value converts from one type to another, and the type tests. The zero value of each type
is defined in chapter 4; classes in chapter 8; function types and lambdas in chapter 7;
actor references in chapter 11.

Error tests named `core/…` are in `tests/lang/core/programs/`; run-time tests named
`vmlang/…` are in `tests/vm/lang/programs/`.

## 3.1 Values and references

1. **Value types** are copied whenever they are assigned, passed or returned: numbers,
   `bool`, `char`, enums, and structs and tuples, field by field.
2. **Reference types** designate an object: class instances, `string`, arrays, maps,
   iterators, futures, actor references.
   - A **class instance** and a **map** are shared by an assignment: `var m2 = m` makes
     `m2` and `m` the same map, and a change through one is seen through the other.
   - An **array** is copied by an assignment: `var b = a` makes `b` an array of its own.
   - A **string** cannot be changed in place: sharing it is not observable.
   - A parameter shares the argument it is given, an array or a map included: a `var`
     parameter (chapter 7) changes the caller's array or map.

   *(decision L25; tested by `vmlang/306_spec_types`)*
3. A struct or a tuple that holds a reference copies the reference, not the object
   (a shallow copy). `clone` makes a deep copy (chapter 10). An array is the exception:
   copying a value copies every array it holds, directly or through structs, tuples and
   the member a variant holds, at any depth; maps, class instances, strings and
   pointers stay shared.
4. Between actors, only copies cross (chapter 11).

## 3.2 Numbers

1. **Integers.**

   | Type | Bits | Range |
   |---|---|---|
   | `int8`, `int16`, `int32`, `int64` | 8, 16, 32, 64 | −2^(n−1) to 2^(n−1)−1, two's complement |
   | `uint8`, `uint16`, `uint32`, `uint64` | 8, 16, 32, 64 | 0 to 2^n−1 |

   Their arithmetic is defined in 5.3. *(tested by `vmlang/02_simple_types`)*
2. **Floats.** `float32` and `float64` are IEEE 754 binary32 and binary64 (5.4).
3. **An integer literal** takes the type its context requires when it fits it (a
   declared variable, a parameter, the other operand of an operator). Without one, it
   is an `int32` if it fits, else an `int64`. A float literal without context is a
   `float64`. *(decision L13; tested by `vmlang/207_int32_result_type`,
   `vmlang/252_list_widest_type`)*
4. A constant declared without a type takes the type of its expression, an integer type
   narrower than 32 bits becoming `int32` -- but a `typedef`, which is kept: with
   `typedef integer int8` and `cb : integer`, `const cg = cb + 5` is an `integer`: `const ci = cb / 2`, with `cb : int8`, is an
   `int32` constant, and `const a = cast<int8>(1)` too; `const r = big / big`, with
   `big : int64`, is an `int64` whatever its value; `const f = a * 2`, with `a : float32`,
   is a `float32`. *(tested by `native_fixes__computed_number_keeps_its_type`)*
5. A variable declared without a type takes the type of its value: a number written is an
   `int32` or an `int64` by rule 3; a value computed keeps its type, `a + 1` for
   `a : int8` is an `int8`. *(tested by
   `native_fixes__computed_number_keeps_its_type`)*

## 3.3 `bool`, `char`, `string`

1. `bool` has the two values `true` and `false`.
2. `char` holds one Unicode code point. It compares by code point (5.5).
3. `string` holds a sequence of Unicode characters, stored as UTF-8. Its length and its
   indices count characters (code points). It is never null: a `string` never assigned
   is the empty string. *(tested by `vmlang/216_null_string_and_pointer`)*
4. `string<N>` is a `string` of at most `N` characters, `N` a constant integer that is not
   negative; `string<0>` is a `string` without a bound. A constant longer than `N` given to it is a compile-time error; a longer value
   assigned or passed to it at run time raises `OutOfBoundException`. *(decision L28; tested
   by `core/val_and_bound_errors`, `vmlang/320_string_bound`,
   `native_fixes__string_size_constant`, `native_fixes__string_constant_argument`
   (tests/lang/regression))*

## 3.4 Type families

1. The families group the numeric types, for type tests (3.15) and constraints
   (3.13): `int` (all integers), `signed`, `unsigned`, `float`, and `numeric` (all of
   them). `float32` and `float64` are neither `signed` nor `unsigned`. A family is no type
   of a value: a variable, a parameter, a result or a typedef written with one is a
   compile-time error (`KQC-E313`). *(tested by `core/type`,
   `native_fixes__family_as_parameter`, `native_fixes__family_in_typedef`
   (tests/lang/regression))*
2. **`actor interface`** is a family for constraints only (`<I is actor interface>`): the
   actor interfaces, and the instances of a generic actor interface; no class (an actor
   class neither), no interface of objects, no other type (15.9 rule 5). There is no
   family `interface`. *(tested by `regression/lcg__is_actor_interface_holds_an_actor_interface`,
   `regression/lcg__is_actor_interface_refuses_interface`,
   `regression/lcg__is_actor_interface_refuses_actor`,
   `regression/lcg__is_actor_interface_refuses_number`)*

## 3.5 Arrays

1. `array<T, N>` is an array of `N` elements of type `T`, a **fixed-size** array;
   `array<T>` (or `array<T, 0>`) is a **dynamic** array, whose size may change
   (`append`, `remove`…).
2. An array is assigned to an array of the same element type. A dynamic variable takes
   an array of any size; a fixed-size variable takes one of its own size only.
   *(tested by `core/array_errors`)*
3. A fixed-size array is not accepted for a parameter `array<T>` (`KQC-E268`): the
   function could change its size. *(tested by `core/call_mutation_errors`)*
4. **Indexing** starts at 0. An index outside the array raises `OutOfBoundException`; on
   a fixed-size array, a constant index outside it is a compile-time error.
   *(tested by `core/static_checks_errors`, `vmlang/04_array`)*
5. **Slices.** `a[i:j]` is a new array of the elements `i` to `j − 1`; `a[:j]`, `a[i:]`
   and `a[:]` omit a bound. `a[:]` (and `a[0:]`) has the type of `a`, its size included;
   a slice with a bound has no fixed size. A bound outside the array raises
   `OutOfBoundException`, or is a compile-time error on a fixed-size array. A slice is a
   copy, not a view: assigning to one is a compile-time error.
   *(tested by `core/test_slice_assignment_errors`, `vmlang/200_compaction_array_slice`)*
6. **Concatenation** `a + b` of two arrays of the same element type is a new dynamic
   array. *(tested by `vmlang/241_array_concat_operand`)*
7. **Equality** `==`, `!=` compares the elements in turn (5.5). Arrays have no ordering.
   *(tested by `vmlang/150_array_structural_equality`)*
8. **A list literal** `[e1, e2, …]` takes the element type its context requires. Without
   one, it takes the widest type of its elements: a float over an integer, the larger
   integer, and for mixed signs the smallest signed type holding both (5.3). Elements
   with no common type are a compile-time error. *(tested by `vmlang/252_list_widest_type`)*

## 3.6 Tuples

1. `tuple<T1, …, Tn>` holds `n ≥ 2` values of the given types; `(e1, …, en)` builds one.
   `(e)` is a parenthesized expression, not a tuple.
2. `t[i]`, with `i` a constant, is element `i`; an index outside the tuple is a
   compile-time error. *(tested by `core/tuple`, `vmlang/250_tuple_constant_access`)*
3. A tuple is a value: it is copied (3.1). Equality is element by element (decision L15).
   *(tested by `vmlang/251_tuple_structural_equality`)*
4. `(a, b) = t` assigns the elements of `t` to `a` and `b`; `_` skips one.
   *(tested by `vmlang/49_tuple_destructuring`)*

5. A tuple literal may be indexed (`(1, 2)[0]`), and `x is tuple<…>` tests a tuple type.
   Two tuple literals whose element types differ compare element by element when each
   pair widens without loss (`(1, 2) == (1, 300)`); two tuples of declared types that
   differ do not compare (`KQC-E210`). *(decision L4; tested by
   `vmlang/301_tuple_literal_forms`, `core/tuple_compare_errors`)*

## 3.7 Maps

1. `map<K, V>` associates keys of type `K` with values of type `V`. `{k1: v1, …}` builds
   one; `{}` is an empty map. Without a declared type, a map literal takes the types of
   its first entry.
2. `m[k]` reads the value of key `k`; a key the map does not hold raises
   `KeyNotFoundException`. `m[k] = v` sets it. A key of another type is a compile-time
   error (`Invalid map key type`). *(tested by `core/maps`, `vmlang/06_map`,
   `vmlang/226_map_literal_keys`)*
3. A member of a value held by a map is read or written in place through its key
   (`m[k].a = 30`). *(tested by `vmlang/255_map_value_members`)*
4. A map is shared by an assignment (3.1). The order of `keys()` is not defined.
5. A key is a number, a `bool`, a `char`, a `string`, an enum, or a typedef of one of them;
   any other key type is a compile-time error (`Invalid map key type`). *(tested by
   `native_fixes__map_tuple_key`, `maps__keys_of_every_kind`)*
6. In a map literal, two keys that are equal constants (literals, `const`, members of an
   enum) are a compile-time error (`The key "a" is given twice`); for keys computed when
   the program runs, the last one given wins. *(tested by
   `native_fixes__map_key_twice`)*

## 3.8 Variants

1. `variant<T1, …, Tn>` holds a value of one of its member types at a time; the members
   are distinct (`Variant contains duplicate type`). *(tested by `core/static_checks_errors`)*
2. A value of a member type is given to the variant as it is. A variant takes part in
   no operation -- but a module `val` known at compile time, folded into the expressions
   that use it (4.3): `cast<Ti>(v)` reads it as one of its members.
   *(tested by `core/variant_errors`, `vmlang/05_variant`)*
3. `cast<Ti>(v)` when `v` does not hold a `Ti` raises `TypeCastException`. `v is Ti`
   tests it first. *(decision L27; tested by `vmlang/319_variant_cast_check`)*

4. Equality of two variants compares the member held, then the value (decision L15).
   *(tested by `vmlang/287_variant_structural_equality`,
   `vmlang/297_variant_equality_and_operator_operands`)*
5. A list, a tuple or braces given to a variant go into the one member that takes them; when
   more than one does, the literal says nothing of which, and it is a compile-time error.
   *(tested by `native_fixes__literal_into_variant`,
   `native_fixes__literal_into_two_members`)*
6. A struct or a tuple may be a member: given by value, tested with `is`, read back with
   `cast` (`TypeCastException` for another member). *(tested by
   `native_fixes__record_in_variant`)*
7. **Sum types.** A struct written in the `variant` of a typedef is a **case** of it:
   `typedef Shape variant<struct Circle { r : float64 }, struct Empty { }>`. A case is named
   by its typedef, `Shape.Circle`, wherever a type is written (a declaration, a pattern,
   `is`, `cast`); its name does not enter the module's names, so two typedefs may each have
   a case `Empty`. A case is exported with its typedef. Two cases of one name in a typedef
   are a compile-time error (`KQC-E362`), and so is a case without a name (`KQC-E101`).
   A variant whose structs are declared apart (`typedef Node variant<struct Text, struct
   Hold>`) has no cases: `Node.Text` is a compile-time error (`KQC-E290`), and such a member
   is written by its type, `struct Text`.
   *(tested by `lcg__a_sum_type_writes_its_cases_in_line`, `lcg__a_case_named_twice`,
   `lcg__a_case_has_a_name`, `reported_errors__a_case_of_structs_declared_apart`)*
8. `Shape.Circle { r: 2.0 }` builds a case: a struct literal headed by the case's name, its
   fields as rule 3.10.2 asks. Bare braces go into the one case whose fields they name
   (rule 5).
9. A case may hold its typedef through an array or a map, to make a tree
   (`struct Add { args : array<Expr> }`); a case that holds it in place, through its fields,
   a tuple or a variant, would hold a value without end: a compile-time error
   (`KQC-E227`). *(tested by `lcg__a_case_holds_its_typedef_in_place`)*
10. A variant shows the member it holds as the member shows alone (5.11): a struct by its
    name and its fields (`Circle { r: 2.0 }`, the case's own name), an enum by its member's
    name, an array by its elements, through as many levels as a tree has. Two variants are
    equal when they hold the same member with equal values, a struct field by field.
    *(tested by `lcg__a_variant_shows_the_member_it_holds`)*
11. An extension may be written for a typedef of a variant
    (`extension<s : S is Shape> { … }`): its methods are called on any value of the
    typedef, and its `operator string` replaces the text rule 10 gives. *(tested by
    `lcg__a_sum_type_has_an_extension`)*

## 3.9 Pointers

1. `pointer<T>` holds the address of a value of type `T`, or `nil`. `&x` gives the
   address of a variable; `new T(v)` (or `new T`) allocates a value and gives its address.
2. **Automatic dereference.** A pointer used where a `T` is expected is the value it
   points to: read as a value, an operand of a calculation or of a comparison with a value
   that is no pointer (`p + 1`, `p > 5`), written to (`p = 5` writes through `p`), and
   reached through by a member access, an index or a slice. `@p` is the address itself, as
   a `pointer<T>`: compared with `nil`, copied, tested with `is`; it is never assigned
   (`p = &x` gives the pointer an address). A pointer is gone through once: an index on a
   pointer to a pointer is a compile-time error, the pointer it points to is read first
   (`var q = pp`). An address goes only into a pointer of its very type; a `pointer<T>`
   named, assigned to a `pointer<pointer<T>>` (`pp = p`), is written where that one points.
   *(tested by `compiler_fixes__an_address_for_a_pointer_to_a_pointer`,
   `compiler_fixes__a_pointer_written_through_a_pointer_to_a_pointer`,
   `native_fixes__pointer_as_value`,
   `native_fixes__assign_to_pointer_address`, `native_fixes__index_through_two_pointers`)*
3. A pointer not declared `var` (a `val`, a parameter) keeps its address, not the value
   it points to: `p = 5` and `p.x = 1` write through it, `p = &y` is an error.
   *(tested by `native_fixes__pointer_keeps_its_address`)*
4. The first value of a pointer is an address or `nil`: `var p : pointer<int8> = x` is a
   compile-time error.
5. Reading or writing through `nil` raises `NullPointerException`.
6. A struct names itself in its own fields only through a typedef.
7. A pointer cannot cross between actors (11.5).
8. The address of a variable or a parameter of a function cannot leave it: returned, or
   put in an attribute or a variable of the module, it is a compile-time error, the
   variable being gone when the function returns. *(tested by
   `native_fixes__escaping_address`, `native_fixes__escaping_address_field`)*
9. **A native address.** A pointer to the struct `__ffi_native` (`lang.ffi.NativeAddress`,
   held by `lang.ffi.NativePtr`) holds an address in a native library's memory, never one
   of the program's values: it is compared with `nil` and copied, never gone through. The
   collector does not follow it, the compaction does not move it, a copy of the object that
   holds it -- `clone`, a message to an actor and its reply -- keeps the same address, and
   `serialize` refuses it (10.5 rule 2). The struct `__ffi_native` is the target's name only:
   no program makes a value of it, and no native reads one; an integer does not convert to
   a `NativeAddress` (`cast` refuses it), `lang.ffi` alone makes one. *(tested by
   `vmlang/380_native_address_paths`)*

*(tested by `core/pointer`, `core/pointer_errors`, `vmlang/07_pointer`)*

## 3.10 Structs

1. A struct groups named fields: `struct S { a : int8, b : string }`, written
   `struct S` as a type, or declared through a typedef (`typedef P struct { … }`,
   `typedef L struct S { … }`). It has no methods; an extension can add some (chapter 7).
2. `{ a: 1, b: "x" }` builds a struct, every field named once: a field left out or named
   twice is a compile-time error. *(tested by
   `native_fixes__struct_field_missing`, `native_fixes__struct_field_twice`)*
3. A struct is a value: copied by assignment (3.1). Equality is field by field
   (decision L15). *(tested by `core/struct`, `core/struct_errors`,
   `vmlang/211_nested_struct_copy`, `vmlang/221_copy_struct_enum_map_variable`)*
4. A struct may have no field: `struct Done { }`, given `{ }`, shown `Done {}`; all its
   values are equal. *(tested by `lcg__a_struct_may_have_no_field`)*

## 3.11 Enums

1. `enum E { A, B = 5, C }` declares named integer values; a value without `= n` is the
   previous one plus one, the first is 0. A value is a constant integer expression; it
   cannot name another value of its enum, and two values cannot be equal. A value fits an
   `int32`, the base type of every enum: an enum is stored on 32 bits. *(decision L10;
   tested by `core/enum_errors`, `core/enum_value_errors`,
   `native_fixes__enum_value_too_wide`)*
2. Its values are written `E.A`; the type is written `enum E` (or its typedef).
3. `cast<int32>(E.A)` gives the integer. `E | E`, `E & E`, `E ^ E` and `~E` operate on the
   integers and give an `int32`. Enums compare by their integer (5.5). *(decision L14;
   tested by `vmlang/117_enum_bitflags`, `vmlang/31_enum_compare`,
   `native_fixes__enum_bitwise_integer`)*
4. `cast<E>(n)` of an integer gives the member of that value; an integer no member has
   raises `TypeCastException`, a constant one is a compile-time error: an enum holds its
   members only. *(tested by `native_fixes__enum_cast_checked`,
   `native_fixes__enum_cast_constant`)*
5. A value shows the name of its member: `"{c}"` and `cast<string>(c)` give `GREEN`, with a
   format specifier as without; a value no member has (`cast<E>(n)` made it) shows its
   number. `cast<int32>(c)` gives the number. A string does not convert to an enum
   (`KQC-E230`): an enum is made from an integer. *(tested by `enums__shown_by_their_name`,
   `enums__not_made_from_a_string`)*
6. An enum marked `#flags` (12.4) holds sets of bits. A value without `= n` is the power of
   two after the highest bit of the previous one, the first is 1 (`#flags enum P { R, W, X,
   ALL = 7 }`: 1, 2, 4, 7). Its values are the 32 bits of an `int32`: bit 31, the value after
   2^30 or one written from 2^31 to 2^32 - 1, is held as a negative `int32`; a member given no
   value after bit 31, or after a negative member, has no bit left (`KQC-E224`). `|`, `&`, `^` and `~` on its values give a value of the enum
   (rules 3 and 4 otherwise hold), not an `int32`; `cast<E>(n)` takes any combination of its
   members' bits, 0 included, and an integer with another bit raises `TypeCastException`. Its
   text is the name of the member that has the value, else the names of its members of one
   bit the value holds, joined by `|` in their order, then the bits no member names as a
   number (`R|W`, `R|8`); 0 that no member has shows `0`. A `match` on it compares exact
   values: it needs no branch for each member, and is complete with `_` only. *(tested by
   `enums__flags`, `enums__flags_bits`, `enums__flags_no_bit_left`)*

## 3.12 `typedef` and `typealias`

1. `typedef N T` declares a new type `N` made from `T`. A value converts implicitly
   between `N` and `T` (assignment, argument, operand), and `N` keeps the operators of
   `T`, unary ones included. `N` is distinct from `T` for `is`: `x is N` is true and
   `x is T` false for an `N` value; `N isfrom T` is true. An operation between an `N`
   and a `T` has the type of its **left** operand: `n + t` is an `N`, `t + n` a `T`. *(decision L11; tested by `core/basic_typedef`,
   `vmlang/295_char_constant_and_typedef_unary`, `vmlang/306_spec_types`)*
2. `typealias N T` gives `T` a second name: `N` and `T` are the same type, for `is` too.
   *(tested by `core/typealias`)*
3. A typedef or an alias of a value type is no function: `N(3)` is a compile-time error;
   a value is given to it, or converted with `cast<N>(...)`. *(tested by
   `native_fixes__typedef_called`)*
4. **A generic typedef or alias** takes type parameters as a generic struct does
   (`typedef Result<T> variant<struct Ok { value : T }, struct Err { message : string }>`,
   `typealias Pair<T> tuple<T, T>`), constraints included (3.13 rule 2), and names them in
   its type wherever a type is written.
   - `Result<int32>` is its **instance** for those types: the typedef with `int32` for `T`,
     made once whatever writes it, a type of its own for each set of types. What a typedef
     is for `is` does not change (rule 1); `typealias` gives the instance a second name
     (rule 2).
   - Its types are always written where it is named -- a declaration, a parameter, a
     result, `is`, `cast`, a type argument --: `Result` alone, or with another number of
     types, is refused (`KQC-E372`). An instance whose types do not meet a constraint is
     refused where it is named (`KQC-E306`, 15.9 rule 3).
   - **Its cases** (3.8 rule 7) are those of each instance: `Result<int32>.Ok` names the case
     of that instance, as a type, before braces and on the right of `is`. Where the
     instance is known -- the type of the place a literal goes (a declaration, an
     argument, a `return`), the subject of a `match` or the left of `is` -- `Result.Ok`
     names the case of that instance: `return Result.Ok { value: 3 }` in a function that
     gives a `Result<int32>`, `Result.Ok:` in a `match` on one, the branch narrowing the
     subject to it (6.5 rule 6).
   - It names itself in its type through an array or a map (3.8 rule 9) with its own
     parameters only, in their order: `List<T>` in `List<T>`; with other types it would
     make instances without end (`List<array<T>>`, `KQC-E373`).
   - An extension is written for every instance (`extension<r : R is Result<T>>`), made
     for each instance it is called on, or for one (`extension<r : R is Result<int32>>`).
   - A library exports it with its parameters, as the text of its declaration; the unit
     that names an instance makes it, its cases with it, and two units that name
     `Result<int32>` make the same type, named by its types.
   *(tested by `regression/gtypedef__result_and_pair`,
   `regression/gtypedef__lists_extensions_and_named_cases`,
   `regression/gtypedef__of_a_static_library`, `regression/gtypedef__of_a_dynamic_library`,
   `regression/gtypedef__named_without_its_types`, `regression/gtypedef__a_constraint_not_met`,
   `regression/gtypedef__names_itself_with_other_types`)*

## 3.13 Generics

1. A function, a struct or a class may take type parameters, `<T, U>`, given explicitly
   where it is used (`add<int16>(1, 2)`, `Box<int8>`). Each set of arguments is a
   distinct instance.
2. A parameter may be constrained by a type or a family: `<T is int>`; by an interface it
   holds: `<T isfrom Comparable<T>>` (15.9); by several, its name written again
   (`<T isfrom Hashable, T isfrom Equatable<T>>`, 2.3 rule 3). A function given a type
   outside a constraint is not a candidate for the call, and the call says which
   constraint is not met (`KQC-E260`); a struct or class so given is a compile-time error
   where the type is given (`KQC-E306`). A body whose parameters are all constrained by
   interfaces is checked once, on them (15.9 rule 4); any other is checked on each
   instance.
   **`<T is not exclusive>`** asks a type whose values may be copied: no exclusive class
   (8.15) in it -- the type itself, a class it extends, a field that is not `transient`, an
   element of an array, a key or a value of a map, a field of a struct, an item of a tuple,
   the member of a variant, at any depth. It is written wherever a type parameter is (a
   function, a method, a class, a struct, an interface or an extension), combined with the
   other constraints (`<T isfrom Hashable, T is not exclusive>`); it is the one negative
   constraint, and `not` combines with no other. A function given a type that holds an
   exclusive class is refused at the call (`KQC-E260`), a class or a struct where the type
   is given (`KQC-E306`); the message names the class and the way to it (`'Holder' holds it
   in its field 'h': 'Handle' is exclusive`). Nothing of it is written in a binary: an
   exported generic is compiled again by its importer (12.2 rule 1), constraint included. *(tested by
   `lc7__not_exclusive_is_met`, `lc7__not_exclusive_refuses_an_exclusive_class`,
   `lc7__not_exclusive_refuses_a_field_that_holds_one`,
   `lc7__not_exclusive_refuses_a_parent_that_holds_one`,
   `lc7__not_exclusive_refuses_one_held_at_depth`,
   `lc7__not_exclusive_refuses_a_class_instance`, and through a static and a dynamic
   library by `lc7__not_exclusive_is_met_through_a_library`,
   `lc7__not_exclusive_is_refused_through_a_library` and their `dynamic_library` twins)*
   **It is carried on**: a generic function that gives one of its type parameters to a
   parameter constrained `is not exclusive` -- written (`keep<T>(x)`), inferred from an
   argument (`keep(x)`), or naming a generic class (`Box<T>`) -- declares the constraint
   itself, or is refused at its declaration, without any instance (`KQC-E338`). The
   compiler finds such a call by analysing the body once, each parameter not so
   constrained standing for an exclusive class. What that analysis does not follow -- a
   method of a generic class, a call it cannot resolve without the types an instance
   gives -- is still refused on each instance that binds an exclusive class, by the
   constraint of the generic it calls. *(tested by `lc7__not_exclusive_is_carried_on`)*
3. A generic class may extend a class, and a class may extend an instance of a generic
   class. A generic class's parents may name its type parameters (`class Named<T> extends
   Pair<string, T>`): each instance extends the instance of the parent its arguments give
   (15.2 rule 2).
4. An actor class and an interface, of objects or of actors, may be generic too
   (11.1 rule 7, 15.2, 15.7).
5. **The types of a generic class inferred.** `C(…)` and `new C(…)`, written without the
   types of the generic class `C`, take them from, in this order:
   - the type of the place the object goes to, when it is an instance of `C`: a declaration
     with its type (`val w : Box<int64> = Box(3)`), the result of the function a `return`
     is in;
   - else the arguments of its constructor, bound as a generic function's are (rule 6).
   `Box(3)` is a `Box<int32>`, `Pair("Ada", 2.5)` a `Pair<string, float64>`. A type
   parameter no argument gives (`Stack()`), or that two arguments give two types
   (`Same(1, "a")`, no widening), is refused (`KQC-E260`, the message naming it); the types
   inferred meet the constraints (`KQC-E306`). The types are written all or none; `spawn`,
   a struct and a generic typedef are not inferred so. The instance is the one its types
   written would name. *(tested by `regression/infer__classes_made_without_their_types`,
   `regression/infer__a_parameter_given_two_types`, `regression/infer__a_constraint_not_met`,
   `regression/infer__a_class_of_a_static_library`, `regression/infer__a_class_of_a_dynamic_library`,
   `regression/reported_errors__a_generic_class_created_without_its_types`)*
6. **A number written, given to a type parameter**, binds it to the type a variable given
   it would have (3.2 rule 3): an `int32` when it fits, else an `int64`; a `float64`. `one(3)`
   for `fn one<T>(a : T) -> T` binds `T` to `int32`, not to the smallest type that holds 3.

*(tested by `core/function_generic`, `core/function_generic_errors`,
`core/struct_generic`, `core/class_generic`, `vmlang/16_class_generic`)*

## 3.14 Conversions

1. **Implicit conversions** — in an assignment, an argument, an element or a field:
   - an integer to a wider integer of the same signedness, or to a signed integer wider
     than it;
   - any integer, or a `float32`, to a `float64`; an integer of at most 32 bits to a
     `float32`. These may round (an `int64` above 2^53, an `int32` above 2^24);
   - an integer constant to any integer type that holds its value, and a constant to any
     float type: a float constant does not go into an integer type, `var c : int32 = 2.0`
     is an error;
   - a typedef to and from the type it is made from, along its chain (3.12). Two typedefs
     neither of which is made from the other need a `cast`, even of one type;
   - an instance to one of its base classes (chapter 8).

   A signed value to an unsigned type, an unsigned value to a signed type that is not
   wider, an `int64` or a `float64` to a `float32`, and a float to an integer need a
   `cast`. *(decision L16; tested by `core/sign_conversion_errors`,
   `vmlang/253_implicit_float_conversion`, `vmlang/294_sign_conversions`,
   `native_fixes__float_into_integer`, `native_fixes__several_targets_converted`,
   `native_fixes__return_converts_a_number` (tests/lang/regression))*
2. **`cast<T>(e)`** converts explicitly:

   | From | To | Result |
   |---|---|---|
   | integer | integer of the same width, other sign | the same bits (`cast<uint8>(x)` is 255 for `x : int8 = -1`) |
   | integer | narrower integer | **saturates** to the bounds of `T` (`cast<int8>(300)` is 127) |
   | integer | wider integer, float | the value; a negative value to an unsigned type saturates to 0 |
   | float | integer | rounded toward zero, saturating to the bounds of `T`; a NaN gives 0 |
   | number, `bool`, `char` | `string` | its text (`"124"`, `"true"`) |
   | `string` | integer | the number it writes, spaces around it allowed; `TypeCastException` if it writes none, or one that `T` cannot hold (decision L26) |
   | `string` | float | the number it writes, spaces around it allowed, or `TypeCastException` |
   | `string` | `char` | its first character; `TypeCastException` if it is empty |
   | integer | `char` | the character of that code point; `TypeCastException` for a value that is none: negative, above U+10FFFF, a surrogate. On a constant, a compile-time error |
   | enum | integer | its integer |
   | variant | a member | 3.8 rule 3 |
   | class instance | a base class | the same instance, seen as its base |
   | actor reference | an actor class | the same reference; `TypeCastException` if the actor is of another class (11.9) |
   | `nil` (a null reference, an actor reference that designates no actor) | a class, an interface, an actor class, an actor interface | `nil` |

   A number written in a `cast` has the type it has without a context (3.2 rule 3):
   `cast<uint8>(-1)` narrows an `int32`, and is 0, as with `const n = -1`.

   A `cast` of a constant is computed at compile time, and a string constant that writes
   no number, or one `T` cannot hold, is a compile-time error. *(tested by `vmlang/113_cast_operand_constant_folding`,
   `vmlang/179_cast_reinterpret_and_float32_store`, `vmlang/248_constant_casts`,
   `vmlang/267_cast_char_from_string`, `vmlang/29_string_char_cast`,
   `vmlang/306_spec_types`, `native_fixes__string_constant_out_of_range`,
   `native_fixes__char_constant_code_point`, `native_fixes__enum_member_cast`
   (tests/lang/regression), `vmlang/377_cast_nil`)*

## 3.15 Type tests: `is` and `isfrom`

1. `x is T` is true when the type of `x` is exactly `T`:
   - for a class instance, the class it was created as (8.8); for an actor, the class it
     was spawned as (11.9);
   - for a variant, the member it holds — never the variant type itself;
   - for a pointer, the type it points to (`@p is pointer<T>` tests the pointer);
   - for a family, membership (`int8 is int`);
   - otherwise the static type of `x`, a typedef being distinct from its base (3.12), and
     `string<N>` from `string` and from `string<M>`.
2. `x isfrom T` is true when the type of `x` is `T` or is made from it: a subclass, a
   typedef chain followed down, a variant's declared type and those it is made from. A
   type tested against an interface (`int32 isfrom Printable`) is true when the type holds
   it, as the constraint `<T isfrom I>` asks (15.9): a class that implements it, or a base
   type, a `struct` or an `enum` an extension makes hold it.
3. The left operand may be a type (`int8 is int`). The right operand is a type, never a
   value. A test whose answer is known at compile time is computed then; the others when
   the program runs. A variant tested against a family (3.4) is true when the member it
   holds is in the family.
4. A null reference is of no type: `x is T` and `x isfrom T` are `false` when `x` is
   `nil`, an object, an interface view or an actor alike. A number or an enum worth 0 is
   not a null reference.

*(tested by `core/type`, `vmlang/293_actor_type_tests`,
`native_fixes__instance_test_in_expressions`, `native_fixes__is_of_written_types`,
`native_fixes__family_of_a_variant` (tests/lang/regression), `vmlang/377_cast_nil`)*

5. **Narrowing.** When the condition of an `if` is `x is T` or `x isfrom T`, or such a test
   on the left of an `and`, the name `x` has the type `T` in the `then` block and on the
   right of the `and`, without a cast: `T` a member of the variant `x` is declared with, or
   a class deriving from its class. `x` is a parameter, a `val`, or a local variable the
   block (and the right of the `and`) does not assign; a field, an element or a call are
   not narrowed -- give them to a `val` first. With a test alone on a variant of two
   members, the `else` block sees the other member. Nothing is narrowed after `or` or
   `not`, nor past an `if` that leaves early. The name read is the same value: a
   `cast<T>(x)` written by hand still means the same. A `match` narrows the same way
   (6.5 rule 6). A variable the block assigns keeps its declared type in the whole block,
   before the assignment too: an error on a member of it there says so (`` `x` is not
   narrowed: the branch assigns it ``), and a field of a variant read without narrowing is
   refused (`KQC-E204`).
   *(tested by `regression/lcg__is_narrows_a_name`,
   `regression/lcg__is_does_not_narrow_after_or`, `lcg__a_reassigned_name_is_not_narrowed`)*
6. **A type parameter tested against an interface.** When the condition of an `if` is
   `T isfrom I` alone, `T` a type and `I` an interface, the `then` block is compiled only
   for a `T` that holds `I`, and `T` holds `I` there: a generic body may use what `I`
   declares on a value of `T` in that block (`"{x}"` with `I` `Printable`), whatever `T`'s
   own constraints. For a `T` that does not hold `I` -- an instance of the generic for such
   a type, or a type written so --, the `then` block is neither checked nor generated, and
   the `else` block runs. Outside the `then` block, `T` keeps its constraints. A test
   combined with `and`, `or` or `not` does not do so.
   *(tested by `regression/lcg__isfrom_an_interface_holds_it_in_the_then_block`,
   `modules/test/basics`)*
