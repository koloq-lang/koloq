# 4. Declarations and scopes

**Status: audited (2026-10-31).** Rules marked *untested* have no test program yet.

This chapter defines the three kinds of bindings, their values before any assignment,
what the compiler knows of each, and where a name is visible. Parameters and their
mutability are defined in chapter 7; attributes of classes in chapter 8.

Error tests named `core/…` are in `tests/lang/core/programs/`; run-time tests named
`vmlang/…` are in `tests/vm/lang/programs/`.

## 4.1 Bindings

1. **`var`** declares a variable: it may be assigned again, and what it holds may be
   changed (an element, a field, a mutating method).
2. **`val`** declares an immutable binding. It must be given a value at its declaration
   and is never assigned again; nothing reached through it can be changed either: not an
   element (`arr[0] = 5`), not a field (`box.v = 5`), not by a mutating method
   (`arr.append(3)`). A loop cannot use it as its variable. A `val` protects what is
   reached through its name: a map or an instance it shares with another name (3.1) can
   still be changed through that name. *(tested by `core/test_immutability_errors`,
   `core/mutating_receiver_errors`, `native_fixes__val_as_loop_variable`
   (tests/lang/regression))*

   Nor is it given to a parameter declared `var` whose type holds references: the
   function could change it (7.2 rule 5, `KQC-E326`). *(tested by
   `core/frozen_argument_errors`)*

   Nor is it changed through a `var` variable given it: `var x = p` makes a second name of
   the object `p` holds, not a copy, and a field assigned through `x`, a `var` method
   called on it, or `x` given to a `var` parameter would change what `p` protects. A
   function that does so is refused (7.2 rule 6, `KQC-E344`); it declares `p` with `var`,
   or takes a copy (`var x = clone p`). *(tested by `regression/lc7__alias_*`)*

   A `val` declared without a value, in a function or a module, is a compile-time error
   (`A val must be given a value`). *(tested by `core/val_and_bound_errors`)*

3. **`const`** declares a constant: its value is a constant expression (5.10), computed
   at compile time. A `const` without a value, or whose value is not constant, is a
   compile-time error (`Constant value is missing`, `Expression is not a constant`); so
   is an assignment to it. *(tested by `core/const_errors`)*
4. A declaration gives a type (`var x : int32 = 1`), or lets it be inferred from the
   value (`var y = 1`, 3.2 rule 3). With a type, the value must convert implicitly to it
   (3.14). *(tested by `core/type`)*
5. Several bindings may be declared in one statement, separated by commas:
   `val x : int8 = 1, y : int8 = 2`. *(tested by `vmlang/307_spec_declarations`)*

## 4.2 Zero values

A `var` declared without a value holds the **zero value** of its type:

| Type | Zero value |
|---|---|
| numbers, `char` | `0` |
| `bool` | `false` |
| `string` | `""` |
| `pointer<T>`, function types | `nil` |
| an array, a map, as a variable | a new empty array or map; a fixed-size array has its `N` elements, each zero |
| a struct, a tuple, a variant | each member zero |
| a class, an interface | `nil`, the null reference (8.8) |
| an actor reference (`Actor`, an actor class, an `actor interface`) | `nil`, the reference that designates no actor |

1. An array or a map **nested** in another value (a field, an element) is not created by
   a zero value: it is a null reference. A `var` whose zero value would hold one is a
   compile-time error unless it is given a value; a class attribute of such a type is
   assigned by a constructor (8.3). *(tested by `vmlang/213_zero_initialised_locals`,
   `vmlang/66_empty_array_nested`)*
2. An actor reference nothing was assigned to is `nil`, never `main`: a local, an
   attribute, an element, a struct member. A call to `nil`, whether it waits for the reply,
   takes a future or does not wait, raises `ActorException` where it is made; a clone of
   `nil`, and `nil` given to an actor, stay `nil`. The complete rule of `nil`, comparisons
   included, is 11.9. *(tested by `vmlang/375_nil_actor_reference`,
   `regression/nil__an_actor_never_assigned`)*

## 4.3 What the compiler knows

1. The value of a literal, a `const`, a `val` of a module and a `static val` of a class is
   known at compile time: it is folded into the expressions that use it, and checked
   there (an index outside a `val` array is a compile-time error).
   *(tested by `vmlang/240_formatted_const`, `vmlang/277_interpolated_constants`)*
2. A `var` has only its type at compile time, wherever it is declared; its value is known
   when the program runs. An attribute, even a `val` one, and the address a pointer
   holds are known when the program runs.
3. A constant expression must fit the type of the constant, declared or inferred, and
   64 bits on the way; otherwise it is a compile-time error, never a wrapped value
   (5.10). What counts is the value, not the type the operation was computed in:
   `const j : uint8 = 200 + 55` is 255. *(tested by `core/declaration_order_errors`,
   `vmlang/248_constant_casts`)*

## 4.4 Scopes

1. A declaration at the top level of a module is **global** to the module; one in a
   function, a block or a loop is **local** to it, from its declaration to the end of
   the block.
2. A local may shadow a global, a local of an enclosing block, or a type. Declaring the
   same name twice in one block, or a local with the name of a parameter of its
   function, is a compile-time error (`Identifier 'x' is already defined`).
   *(tested by `core/scope`)*
3. A local is used after its declaration only. Inside its block, its name is the
   local's from the start of the block: reading it earlier, or in its own value, is a
   compile-time error (`KQC-E229`), even when a global of that name exists.
   *(tested by `core/declaration_order_errors`)* A lambda that calls the variable it
   initializes (`var f = |x : int32| -> int32 { f(x) }`) reads it in its own value too.
   *(tested by `native_fixes__lambda_cites_itself`)*
4. `global.x` names the global `x` even where a local shadows it. *(tested by `core/scope`,
   `vmlang/307_spec_declarations`)* What follows the name reads and writes through it, as
   after the name written alone: `global.p.x = v`, `global.a[0] = v`, `global.b.items[1] += 1`.
   *(tested by `compiler_fixes__a_field_of_a_global_past_a_local`,
   `compiler_fixes__an_element_of_a_global_past_a_local`)*
5. In a class, `self` and `super` name members (chapter 8).

## 4.5 Globals

1. The globals of a module may be used before their declaration in the source. They are
   initialized before `main` runs, each after the globals its value uses, and otherwise
   in the order of the source. *(tested by `vmlang/193_chain_hoist_var_init_order`,
   `vmlang/307_spec_declarations`)*
2. Declarations whose values depend on one another in a cycle are a compile-time error
   (`Cycle between symbols`). Names in a signature are no such dependency: two classes
   whose fields, constructors or methods name each other -- in a parameter, in a result
   -- are no cycle; every signature is declared before any body. *(tested by
   `vmlang/324_methods_name_each_other`)*
3. An actor may read only some globals (11.1 rule 6).

## 4.6 Declaring by destructuring

1. **A tuple.** `val (a, b) = t` declares `a` and `b`, each of the type of its element of the
   tuple `t`. A name may carry a type (`var (n : int64, s) = t`): the element converts to it
   as in a declaration (4.1 rule 4). `_` skips an element, and targets nest
   (`val ((x, y), label) = …`). A target names as many elements as the tuple has
   (`KQC-E363`). *(tested by `lcg__a_declaration_destructures_a_tuple_or_a_struct`,
   `lcg__a_destructuring_of_another_size`)*
2. **A struct.** `val { x, y } = p` declares `x` and `y`, each of the type of the field of
   that name; a field left out is not read. A name that is no field of the struct is a
   compile-time error (`KQC-E204`). A name is the field's own: there is no renaming
   (`val px = p.x` gives another one). *(tested by `lcg__a_destructuring_names_no_field`)*
3. `val` or `var` applies to every name declared. The names are copies of the parts, as in
   a declaration of each: a `var` changes its own copy only.
4. Only a tuple or a struct is destructured (`KQC-E364`), and only in a function: a
   variable of a module is declared alone (`KQC-E364`). *(tested by
   `lcg__a_destructuring_of_no_tuple`, `lcg__a_destructuring_in_a_module`)*
5. A `for` destructures each element the same way (6.4 rule 7).

