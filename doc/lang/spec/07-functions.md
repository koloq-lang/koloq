# 7. Functions

**Status: audited (2026-10-31).** Rules marked *untested* have no test program yet.

This chapter defines functions: their declaration, parameters and calls, overloading,
function values and lambdas, generators, and extensions. Methods are functions of a
class (chapter 8); handlers are methods of an actor (chapter 11).

Error tests named `core/…` are in `tests/lang/core/programs/`; run-time tests named
`vmlang/…` are in `tests/vm/lang/programs/`.

## 7.1 Declaration

1. `fn name(p1 : T1, …, pn : Tn) -> R { body }` declares a function; without `-> R` it
   returns nothing. A function may be used before its declaration. It takes at most 255
   parameters, `self` counting as one for a method (`KQC-E311`); its locals are not
   limited. *(tested by `core/parameter_count_errors`, `vmlang/302_many_locals`)*
   *(tested by `core/function_decl`, `core/function_decl_errors`, `vmlang/08_function`)*
2. A function with a result type returns a value on every path (6.6 rule 3).
3. A function declared with `#native(…)` or `#extern(…)` has no body: it is provided by
   the virtual machine or an external library (chapters 12, 13).

## 7.2 Parameters

1. A parameter is immutable unless it is declared `var`: it cannot be assigned, nothing
   reached through it can be changed, and no mutating method can be called on it
   (as a `val`, 4.1). `val p : T` says the default explicitly. *(tested by
   `core/test_immutability_errors`, `core/test_mutability_calls`)*
2. **What a parameter receives.** A value type (3.1) is copied: a `var` parameter
   changes its own copy only. A reference type is shared: through a `var` parameter, the
   function changes the caller's array, map or object (an element, a field, `append`);
   assigning the parameter itself (`a = [7]`) changes only the parameter. A struct or a
   tuple is copied field by field, and what a field holds is given as a parameter is: the
   array, the map or the instance a field holds is shared with the caller (an element
   appended or written through the parameter reaches the caller), while the field itself
   given another array, like every other field, changes the copy only.
   *(tested by `vmlang/45_var_arg_inplace_mutation`, `vmlang/309_spec_functions`,
   `regression/var_copy__*`, `regression/struct_array__copied_or_shared`)*
3. A fixed-size array is not accepted for a parameter `array<T>` (3.5 rule 3).
4. **Default values.** `p : T = e` gives `p` a default value, used when the call omits
   the argument. `e` is a constant expression -- a tuple, an array or a map literal of constants
   included --, or the address of a global, or `nil` for a pointer or a function: an array or a map has no `nil` value. *(tested by
   `native_fixes__nil_default_of_an_array`)*
   *(tested by `vmlang/114_enum_default_arg`, `vmlang/124_primitive_default_arg_cast`,
   `vmlang/181_constructor_default_arguments`, `vmlang/405_imported_map_defaults`)*

5. **What a `var` parameter is given.** Since a `var` parameter of a type that holds
   references (an array, a map, a class instance, a struct holding one) changes what the
   caller holds, its argument is a place the caller may change: not a `val` variable, a
   constant, a parameter that is not `var`, what is reached through a `val` attribute or an
   element of a `val` array, nor `self` in a method that is not `var` (8.4). Otherwise
   `KQC-E326`, which says what to declare `var`, or to give a `clone`. A literal, what a call
   returns, a `clone`, and a value of a type without references may be given; so may a
   string, which never changes in place (a `var` parameter of type `string` only names
   another string). The rule holds for a function of a library, whose metadata says which
   parameters are `var`. *(tested by `core/frozen_argument_errors`,
   `regression/frozen_arguments__*`)*

6. **A `var` variable does not change a protected reference.** A *protected reference* is
   what a `val`, a parameter that is not `var`, a `val` attribute (outside the
   constructors of its class), or `self` in a method that is not `var` holds -- or reaches
   through a field or an element -- when its type holds references: an instance of a
   class that is not an actor, a map, or a struct, a tuple or a variant that holds one of
   those. A string (it never changes in place) and an array are not. A local `var`
   variable given a protected reference (`var req = request`) is a second name of the
   object, not a copy: a field assigned through it (`req.url = u`, `req.box.v += 1`), a
   `var` method called on it (`req.headers.clear()`), or the variable given to a `var`
   parameter (`prepare(req)`) is a compile-time error, `KQC-E344`. The message names the
   variable, where its object came from and the change, and says what to write: declare
   the parameter, the `val` or the attribute `var` (the sharing is intended, and said),
   or take a copy (`var req = clone request`). A struct is copied (3.1): changing a field
   of the copy itself is allowed, changing an instance or a map it holds is not.
   Allowed: a constructor or a setter that stores its parameter in a `var` attribute; a
   `var` that is only read (where `val` would do); a traversal or a swap that changes only
   what the variable names (`cur = cur.parent()`); the inverse, a `var` object lent under
   a `val` name; a `clone`, a fresh object; a variable given another value before it
   changes it. A variable given the value of a variable that holds a protected reference
   holds it too. *(tested by `regression/lc7__alias_*`)*

   The rule looks at one function at a time, in the order its statements are written: a
   variable given another value inside a block that may not run (a branch, a loop's body)
   may still hold the protected reference after that block. Its limits: an object a
   constructor stores, then another method changes, is not seen; nor what a function
   returns, even when it returns its parameter; nor an element taken out of a collection
   by a call (`list.get(i)`) or a loop variable; nor what an accessor (a method returning
   a field) gives. The rule holds for a function of a library, whose metadata says which
   parameters are `var`.

7. **A field assigned through a `var` copy is read.** A `var` parameter of a struct or of
   a tuple is the function's own copy (rule 2): a field of it assigned (`total.ok += 1`,
   `total.last.n = 0`, `range[0] = 1`, the array field given another array) changes the
   copy, never what the caller holds. A function, a method or a lambda that assigns a
   field of such a parameter and never reads the parameter loses what it wrote: a
   compile-time error, `KQC-E378`, at the first of these assignments. The message names
   the parameter and says what to write: return the struct and let the caller assign it
   (`total = add_status(total, …)`), or make the type a class, which is shared.
   Reading the parameter is naming it anywhere else: a field in an expression
   (`return total.ok`, `total.fail = total.ok + 1`, a formatted string), the parameter
   returned, given to a call, copied into a variable or captured by a lambda. A name that
   resolves to another variable -- a local of an inner block or a parameter of a lambda
   that bears the parameter's name -- is no reading of it. Nor is the place of an
   assignment named in the value it is given, read to be written back: `+=`, `++` and the
   other compound assignments, and the same written out (`total.ok = total.ok + 1`), for
   a field or an element of a primitive type (3.2, 3.3). Nor is a change of what the copy
   shares with the caller: an element written or a `var` method called on an array, a map
   or an instance a field holds (`total.codes.append(c)`). A field given a map or an
   instance that another may hold -- a variable, what a call returns, a conversion, a
   choice between two (`total.box = other`, `total.box = first ? a : b`) -- then changed
   through that field (`total.box.v = 8`), is not counted among the assignments lost: the
   other holder sees the change. A field given an array, which an assignment copies, or a
   value the assignment builds (a map literal, a call of a constructor, a `clone`, `nil`)
   is counted, changed afterwards or not.
   *(tested by `regression/var_copy__a_field_assigned_and_never_read`,
   `regression/var_copy__a_parameter_read_is_accepted`)*

   The rule looks at one function at a time and at what its names resolve to, not at the
   order of its statements, except that a field is changed through after it is given, in
   the order the statements are written: in a loop, `total.box.v = 1` written before
   `total.box = other` is not seen as coming after it on the next turn, and the function
   is refused.
   Its limits: a field assigned then read only inside the function (`total.ok += 1` then
   `if total.ok > 9 { … }`) is accepted, the copy being used as a variable of the
   function, though the caller sees nothing of it either; a field named in the value it
   is given inside a call or a formatted string (`total.ok = next(total.ok)`) is a
   reading; a function that is itself generic, and a method of a generic class, are not
   checked. A parameter whose type is a generic struct with its type arguments
   (`var pair : struct Pair<int32>`) is checked as any other.

## 7.3 Calls

1. A call gives arguments by position, then by name (`p = e`). A named argument goes to
   that parameter; a parameter not given takes its default value. A call is a
   compile-time error when it names a parameter the function does not have, gives a
   parameter twice, puts a positional argument after a named one, or leaves out a
   parameter without default. *(tested by `core/function_args`, `core/function_call`)*
2. Each argument must convert implicitly to the type of its parameter (3.14).
3. The arguments are evaluated from left to right, then the function is called.
   *(decision L1; tested by `vmlang/336_argument_order`)*

## 7.4 Overloading

1. Several functions may share a name if their parameter lists differ in number or in
   types.
2. A call selects among them:
   - a function whose parameter types are exactly those of the arguments is chosen;
   - otherwise the function to which the arguments convert implicitly is chosen, if
     there is exactly one;
   - when several accept the arguments equally, the call is a compile-time error
     (`Ambiguous function call`). An `int8` given to `f(int16)` and `f(int32)` is
     ambiguous; so is a literal that fits both.
   *(tested by `core/function_ambiguity`, `core/function_ambiguity_errors`,
   `vmlang/309_spec_functions`)*
3. A generic function and non-generic overloads may share a name (3.13), unless the
   generic has as many type parameters as the other has parameters: the second declared
   is refused (`KQC-E265`). *(tested by `core/function_generic_errors`)*

## 7.5 Function values and lambdas

1. A function type is written `fn(T1, …, Tn) -> R` (`fn(T1, …)` without result). A named
   function is a value of its function type; an overloaded name is resolved by the type
   it is given to. A function value is called like a function, with exactly its number of
   arguments. Its zero value is `nil`, which it compares with. A method is not a value:
   named without its call (`t.name`), it is a compile-time error (`KQC-E210`, "'name' is
   a method: call it"); a lambda that calls it is one (`|| -> string { t.name() }`).
   *(tested by `core/function_type`, `vmlang/163_fn_value_call_chain`,
   `native_fixes__function_values_in_composites`,
   `classes__method_named_without_its_call`)* A variable, a parameter or an attribute of
   another type is not called, even when it hides a function or a method of its name (4.4
   rule 2, 8.4 rule 1): it is a compile-time error (`KQC-E260`, "'notes' is an attribute of
   type array<string>, not a function") that names the function it hides and how to reach
   it (`global.notes()`, `self.area()`).
   *(tested by `compiler_fixes__a_value_named_like_a_function_is_not_called`,
   `compiler_fixes__a_function_hidden_by_a_value_is_called_through_global`)*
2. **A lambda** `| p1 : T1, … | -> R { e }` is a function value whose body is one
   expression, `e`, whose value it returns. Without parameter it is written `|| -> R { e }`
   or `| | -> R { e }`. *(tested by `core/lambda_function`,
   `native_fixes__lambda_without_parameter`)*
2 bis. **A long lambda.** A body that is not one expression alone is a block of statements,
   as a function's: `return e` gives its value, and with a result type every path ends with
   `return` or `throw` (`KQC-E242`). Its variables are its own. *(tested by
   `lcg__a_lambda_with_statements`)*
2 ter. **Its types given by its place.** A parameter may be written without its type
   (`| x | { x > 1 }`), and `-> R` left out. A lambda has an expected type when its place is
   of a function type `fn(T1, …) -> R`: a parameter of the function called, a declaration
   with its type, a `return` of a function whose result is a function type.
   - A parameter without its type takes the type of the parameter of the same rank; one
     written keeps it, and the lambda then goes into its place as any function value does
     (`KQC-E240`), as many parameters as the place's included.
   - Without `-> R`, its result is the place's, or none when the place has none. With no
     expected type, a body that is a call gives nothing, as before; a body that is another
     expression gives its type, a number written the type a variable would have; a long
     lambda gives nothing unless it writes `-> R`.
   - A parameter whose type nothing gives is refused (`KQC-E375`).
   - **A generic function**: its other arguments bind its type parameters first, then the
     lambda takes the types bound; its result binds those left
     (`xs.transform(| x | { "<{x}>" })` binds `U` to `string`). A type parameter only the
     lambda's parameters could bind is refused (`KQC-E375`).
   - **Overloads**: a lambda without its types that more than one function of the name
     could take, with parameters of different types, makes the call ambiguous (`KQC-E260`):
     its types are written.
   *(tested by `regression/lambda_infer__the_places_give_the_types`,
   `regression/lambda_infer__long_lambdas`, `regression/lambda_infer__no_place_gives_the_type`,
   `regression/lambda_infer__more_parameters_than_the_place`,
   `regression/lambda_infer__an_ambiguous_call`)*
3. **Captures.** A lambda may read the locals and parameters of the functions and
   blocks around it. It captures them when the lambda is evaluated, **by value**: it
   sees the value a variable of a value type had then, not later assignments; for a
   reference type (an array, a map, an object), it captures the reference, and sees the
   later changes made to that object. A lambda cannot assign a captured variable
   (`KQC-E365`): it would change its copy only. Globals
   are not captured: they are read when the lambda runs. A closure may outlive the
   function that created it. *(tested by `vmlang/160_closure_capture`,
   `vmlang/162_closure_nested_and_struct`, `vmlang/309_spec_functions`)*
3 bis. **A lambda does not call itself through a variable.** A lambda assigned to a local
   variable or a parameter that it reads (`f = | n : int32 | -> int32 { … f(n - 1) }`) would
   capture the value the variable held before the assignment (`nil`, or another function),
   not itself: it is refused (`KQC-E354`). Written in the declaration
   (`var f = | … | { … f(…) }`), the name is not declared yet (`KQC-E229`). A function, or a
   local function (7.9), recurses instead. *(tested by `reported_errors__a_lambda_assigned_to_the_variable_it_calls`,
   `native_fixes__lambda_cites_itself`)*
4. A lambda that captures cannot be a callback of the native interface (decision L18,
   chapter 13).

## 7.6 Generators

1. A function whose result type is `iterator<T>` and whose body uses `yield e` is a
   **generator**. Calling it runs nothing yet and gives an iterator. Each request for
   the next value (a pass of `for … in`, 6.4) runs the body until the next `yield`, whose
   value is the next element; `return`, or the end of the body, ends the iterator.
   A loop on a generator may be inside another loop. Its variables, of any type, keep
   their values across a `yield`. *(tested by
   `core/iterator`, `vmlang/11_iterator`, `vmlang/58_generator_args`,
   `vmlang/60_generator_for_loop`, `native_fixes__generator_forms`,
   `native_fixes__generator_loop_in_a_loop`)*

   A struct passed by value is the generator's own copy. *(tested by
   `native_fixes__generator_struct_argument`)*
2. An iterator is a value: it may be stored, passed and returned, by a function, a method
   or a lambda that is no generator. *(tested by
   `vmlang/73_generator_consumes_iterator`, `native_fixes__iterator_returned`)*
3. A generator may hold a `try` with no `yield` in it; a `yield` in a `try`, its `catch`
   or its `finally` is a compile-time error (`KQC-E242`). *(tested by
   `native_fixes__try_in_a_generator`, `native_fixes__yield_in_a_try`)*

## 7.7 Extensions

1. `extension< r : X is T > { … }` adds methods to the type `T`; `isfrom T` adds them to
   `T` and to the types made from it (typedefs, subclasses, and with a generic `T`, all
   its instances). In the methods, `r` is the value the method is called on, and `X` its
   type. *(tested by `core/extensions`, `core/extensions_error`)*
2. An extension may target a primitive type, a composite type, a struct, an enum, a
   class, or a generic type (`array<T>`, `map<K, V>`, `pointer<T>`). Several extensions
   of a type add up.
3. A method that changes its receiver carries the `var` suffix (8.4). It may assign the
   receiver itself; the new value is stored back into the receiver when that is a
   variable, a field or an element indexed by a constant or a variable.
   *(tested by `vmlang/235_var_extension_receiver_write_back`)*
4. A method of a class wins over an extension method of the same name and parameters
   (8.10).
5. An extension declared `export` in a module is available to the modules that import
   it (chapter 12).
6. **One method given by several places.** Two extensions give a type the same method
   when they give it the same name and the same parameter types (with other parameter
   types, they are overloads, 7.4). Where an extension comes from decides between them:
   the program or the library being compiled (the *unit*), a module it imports, or the
   language itself -- the methods every program has without an import (those of
   `string`, the numbers, `array`, `map`...), which no program names a module for.
   - **A unit sees its own extensions first.** An extension the unit declares wins, for
     the unit's calls, over one of the same signature from a module it imports or from
     the language. The compiler warns at the unit's extension (`KQC-W005`), naming the
     module, or "the language".
   - **Two that come from elsewhere are ambiguous at a call.** Two imported modules give
     a type the same method: importing both is not an error, a call that names neither
     is (`KQC-E343`), and so is a call of a method the language gives that an imported
     module gives too -- the imported one does not win. The message names both and the
     qualified forms that choose one.
   - A program compiled earlier keeps the method it was compiled to call: the choice is
     made by the compiler, never at run time. A library's generic code made for a
     program calls the library's own extension, as when the library was compiled.
   *(tested by `lc7__extensions_the_unit_s_own_wins_over_an_imported_one`,
   `lc7__extensions_the_unit_s_own_wins_over_the_language`,
   `lc7__extensions_two_imported_ones_are_ambiguous`,
   `lc7__extensions_the_language_and_an_imported_one_are_ambiguous`,
   `lc7__extensions_other_parameters_are_an_overload`,
   `lc7__extensions_the_unit_s_own_wins_through_a_dynamic_library`,
   `lc7__extensions_ambiguous_through_a_dynamic_library`)*
7. **Qualified forms.** A call names the extension it means, the value it is called on
   written as the first argument:
   - `module.method(value, args…)` for one an imported module gives (`ma.shout(s)`; the
     module named as the file names it, by its alias when it has one);
   - `type.method(value, args…)` for one the language gives, `type` the name of the
     value's own type: `string.hash(s)`, `int32.abs(n)` for an `int32` (the type, not the
     family of numbers), `array.contains(a, x)`, `map.contains(m, k)`. Only the methods the
     language gives that type are looked at.
   A qualified call of a `var` method changes its value as `value.method(…)` does. The
   module, or the language, gives the value's type a method of that name, and a type's
   name is that of the value's type (`KQC-E204` otherwise). A value that is not a
   variable, a field, an element or a call's result -- a literal, an operation -- is
   evaluated once, before the statement; there the qualified form is not written in the
   condition of a `while`, the right operand of `and` or `or`, a branch of `?:` or a
   lambda (`KQC-E204`): give the value a variable first.
   *(tested by `lc7__extensions_qualified_by_a_module`,
   `lc7__extensions_qualified_by_the_language`,
   `lc7__extensions_a_qualified_call_names_the_type_of_its_value`,
   `lc7__extensions_a_qualified_call_names_a_module_that_gives_the_method`)*
8. **How the language's methods evolve.** A method enters the language's own modules
   only if no module of the standard library already gives it to the same type, and the
   language extends only its own types (strings, characters, booleans, numbers, arrays,
   maps, pointers, iterators, tuples): a program that imports a standard module then never
   finds a call of a new method of the language ambiguous. The build checks both
   (`tests/frozen/check_implicit_extensions.sh`).
9. **An extension may constrain what its type holds.** The type parameters the extended
   type introduces -- `T` of `array<T>`, `K` and `V` of `map<K, V>` -- take constraints
   written after it, as a generic function's are (3.13, 15.9):
   `extension<a : A isfrom array<T>, T isfrom Equatable<T>> { … }`.
   - A constraint names only a parameter the extended type introduces (`KQC-E349`
     otherwise).
   - A method of the extension applies only to a value whose type meets its constraints.
     Otherwise the call is refused (`KQC-E260`), and the message names the constraint the
     type misses. This holds for the qualified form too (rule 7).
   - Two extensions of one type under different constraints add up (rule 2). Two that give
     it the same method fall under rule 6, whatever their constraints.
   - A library carries the constraint with the extension: a program that uses it, through
     a `.kqs` or a `.kqd`, meets it. The format does not change.
   The language's arrays use it: `contains`, `index_of` and `remove_value` take an
   `Equatable` element, `sort()` a `Comparable` one (15.12 rule 4). A `struct` is
   `Equatable` by its fields (15.11 rule 6) or by an extension, an enum only by an extension
   (15.11); a tuple or a variant never is, although `==` compares two of them without it.
   *(tested by `extension_constraint_applies`, `extension_constraint_refuses_an_enum`,
   `extension_constraint_refuses_a_variant`, `extension_constraint_refuses_sort_on_bool`,
   `extension_constraint_refuses_a_library_element`, `extension_constraint_refuses_a_qualified_call`,
   `extension_constraint_names_its_type_parameters`)*

## 7.9 Local functions

1. `fn name(p1 : T1, …) -> R { … }` written in the body of a function, a method or a long
   lambda, where a statement is written, declares a **local function**: a `val` named `name`
   holding a long lambda (7.5 rule 2 bis), visible in the rest of the block. *(tested by
   `lcg__a_local_function_calls_itself`)*
2. It **calls itself by its name**, which a lambda cannot (7.5 rule 3 bis). It calls the local
   functions declared before it, through their values; two local functions do not call each
   other (one is not declared yet).
3. It captures, by value and where it is declared, what it reads of the function around it,
   as a lambda does, and cannot assign it (`KQC-E365`). *(tested by
   `lcg__a_lambda_assigns_a_capture`)*
4. It has no type parameter (`KQC-E366`), no overload (a second one of its name in the block
   is a name declared twice, `KQC-E201`), no `export` and no annotation. It is a value:
   `val f = name`. *(tested by `lcg__a_local_function_is_not_generic`)*

