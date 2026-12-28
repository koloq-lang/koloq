# 10. Memory

**Status: audited (2026-10-30); 10.5 written (2026-11-17); 10.2 rules 5 and 6, 10.3 rules 2 to 6, 10.4 rule 1, 10.5 rule 7 written (2026-11-18).** Rules marked *untested* have no test program yet.

This chapter defines what a program can observe of memory: which values are copied and
which are shared, the deep copy `clone`, the transfer `mov`, what the garbage
collector guarantees, and the frozen values every actor of the process reads (10.6). The categories of types are defined in 3.1; what crosses between
actors in 11.5.

Run-time tests named `vmlang/…` are in `tests/vm/lang/programs/`, `vm/…` in
`tests/vm/cases/programs/`, and `serialize/…` in `tests/lang/modules/serialize/programs/`.

## 10.1 Copies and sharing

1. Values of value types are copied; class instances, maps, iterators, futures and actor
   references are shared; an array is copied by an assignment and shared by a parameter
   or a capture; a string cannot be changed in place (3.1, 7.2, 7.5).
2. Nothing else is ever copied implicitly. A struct or a tuple that holds a reference
   copies the reference, with one exception: copying a value copies every array it
   holds, directly or through structs, tuples and the member a variant holds (3.1 rule
   3); maps, class instances, strings and pointers stay shared.

## 10.2 `clone`

1. `clone e` gives a deep copy of the value of `e`: a new object for every object
   reachable from it — fields, elements, values of maps — so that no change to the copy
   is seen through the original, nor the reverse. *(tested by `vmlang/203_clone_grown_array`,
   `vmlang/268_clone_inherited_fields`, `vmlang/311_spec_memory`)*
2. The copy keeps the shape of the original: two references to one object in the
   original are two references to one object in the copy, and a cycle stays a cycle.
   *(tested by `vmlang/195_clone_graph_gc`, `vmlang/311_spec_memory`)*
3. `clone` of a value type is the value itself; the compiler warns that it has no effect.
   `clone` of a frozen value (10.6) is a value of `T` that may change, copied out of the
   frozen region. *(tested by `vmlang/390_frozen_types`)*
4. An actor reference, a pointer and a function value are not deep-copied: `clone` copies
   the reference. *(pointer and function value tested by
   `native_fixes__clone_keeps_references`; an actor reference untested)*
5. **`clone` refuses an object of an exclusive class** (8.15). The compiler refuses it
   when the type it sees is or holds one (`KQC-E328`, `` `clone` of 'Handle', an
   exclusive class: its objects are never copied -- give it by `mov` ``), and the
   instantiation of a generic function or class does the same for its type arguments.
   The virtual machine refuses what the compiler cannot see -- an object reached through
   an interface, a base class or a reflection box (`lang.reflect.Any`) -- by
   `CloneException` (9.1), whose message names the class reached first, then
   why it is exclusive: `` `Shelf` is an exclusive class: it is not cloned (it holds
   `Handle` in `Shelf.h`) ``. Nothing is copied when it is raised. *(tested by
   `lc4__an_exclusive_class_is_not_cloned`, `vmlang/376_exclusive_and_transient`)*
   **A function value**: `clone` in the same actor copies the reference and keeps what the
   function captured shared (rule 4), and raises nothing. **Given to an actor** (a
   message, a reply, `spawn`), a function value that captured objects is copied with them,
   as an argument is (11.5): a captured object of an exclusive class is then given as `mov`
   gives it, the sender's original emptied (10.3 rule 2), since a copy to an actor gives
   what it reaches. *(tested by `vmlang/378_closure_crosses_actor`)*
6. The copy leaves each `transient` attribute zero, then gives it by its initializer
   (8.14), the base's first. *(tested by `vmlang/376_exclusive_and_transient`)*

## 10.3 `mov`

1. `mov x` gives the value of `x` to a message, a reply, a `return`, or another local
   variable (`var b = mov a`, `b = mov a`: no copy is made), and leaves `x` moved: it
   must not be read until assigned again. Its rules are in 11.5, rules 4 and 5.
   *(tested by `native_fixes__mov_into_assigned_local`,
   `native_fixes__mov_into_assigned_local_read_after`)*
2. **`mov` of an object of an exclusive class empties the original**: the receiver gets
   the object, and every field of the original is set to zero (its class kept), so that a
   reference kept elsewhere reads a closed object -- a file whose handle is zero -- and
   never shares the resource. Each class of the standard library raises an exception
   that says so when it is used that way (8.15 rule 6). *(tested by
   `vmlang/376_exclusive_and_transient`)*
3. **A local copy is given with it.** A local variable or a parameter that was given the
   same object (`var g = f`, `g = f`) names the object `mov` gives: a read of it after the
   `mov` is refused as a read of a moved variable (`KQC-E250`, `'g' is the same Handle as
   'f', which was given by `mov``, with a note at the `mov`). Assigning it another value
   first ends the link. *(tested by `lc4__a_local_copy_is_given_by_mov_too`)*
4. **A copy stored elsewhere refuses the `mov`.** When the object was stored in a field,
   an element of an array or a map, or a global, that place would still name it after the
   `mov`, which the compiler cannot follow: the `mov` itself is refused (`KQC-E329`, `'f'
   cannot be given by `mov`: a copy of it is stored in a field, an element or a global,
   which would still name the object -- give that place another value first`, with a note
   where the copy is stored). *(tested by `lc4__a_copy_kept_in_a_field_refuses_the_mov`)*
5. **Rules 3 and 4 follow the text, not the path taken**: a copy made anywhere before the
   `mov` in the function counts, in a branch that may not run, in a loop that may run no
   pass. They are stricter than the program needs, never less. A copy stored in one
   branch of an `if` refuses the `mov` that follows the `if`:

   ```koloq no-check
   var f : Handle = Handle(1)
   if f.fd > 0 {
       b.h = f                  // stored in a field, in one branch only
   }
   var k : Handle = mov f       // KQC-E329
   ```

   and a copy made in a loop is given with the object by the `mov` after the loop:

   ```koloq no-check
   while i < 2 {
       g = f                    // g names f's object from now on
       i = i + 1
   }
   var k : Handle = mov f
   var n : int32 = g.fd         // KQC-E250: 'g' is the same Handle as 'f'
   ```

   *(tested by `lc4__a_copy_kept_in_one_branch_refuses_the_mov`,
   `lc4__a_copy_made_in_a_loop_is_given_by_mov`)*
6. The rules see one function at a time: a copy given to a call that stores it
   (`kept.append(h)`, a constructor that keeps its argument), or a copy a method keeps in
   its object, is not seen. The emptied original (rule 2) is then what the program finds
   there.

## 10.4 The garbage collector

1. A program never frees memory: an object lives as long as the program can reach it
   (through a variable, a field, an element, a captured value, a pending message), and
   the collector reclaims it afterwards. A program writes no destructor and no
   finalizer: it cannot observe when an object is reclaimed. **The one exception is the
   native finalizer of a resource**, which the standard library attaches, not the
   program: an object that holds an open file, a socket, a TLS session or a child
   process's pipes (11.6 rule 6) releases it when it is reclaimed without having been
   closed. An actor that stops, or fails and is not restarted (11.7 rule 2), gives its
   heap back at once: what its objects still held is released then, while the program
   goes on. An object a running actor no longer reaches is reclaimed at the next
   collection of that actor's heap, which comes late for an actor that allocates little.
   A program that needs the resource released at a known point closes it (`close()`,
   `using`, 6.7). *(tested by `net.tls/failed_actor_closes`,
   `net.tls/failed_actor_closes_stop`, `net/sockets_owned`)*
   An object of an exclusive class (8.15) guarantees that the resource is released
   once: each copy of the object counts as an owner of the resource, which is released with
   the last one -- the copy `mov` gives an actor becomes an owner, and the emptied original
   gives its share back when it is reclaimed.
2. The collector may move objects. A pointer or a reference to a moved object is
   updated: it still designates the same object, and two pointers to one object still
   compare equal. *(tested by `vmlang/311_spec_memory`)*
3. Each actor has its own heap (chapter 11); an object is reachable from one actor only.
4. Running out of memory stops the program with exit status **1**; it does not raise an
   exception. The virtual machine writes, on its error output, `out of heap` and the
   option that gives more (`--heap-size`). *(untested: checked by hand on the four VMs)*
5. The module `lang.gc` lets a program request a collection or a compaction and read
   statistics; it changes when memory is reclaimed, never what a program computes.

## 10.5 Values written as bytes: `serialize`

The module `serialize` writes a value as bytes and reads it back, in this program or in
another. The bytes are defined by the stream format (`doc/format/serialize.md`); this
section defines what a program observes.

1. `serialize.serialize<T>(v)` gives an `array<uint8>`; `serialize.deserialize<T>(b)` gives
   back a value of type `T`. The value read is a deep copy (10.2): a new object for every
   object written, two references to one object are two references to one object, and a
   cycle stays a cycle. *(tested by `serialize/basics`)*
2. **What is written**: the primitive types, strings, structs, tuples, enums, variants,
   class instances (an instance of a derived class is read back as that class), arrays,
   and maps whose keys are integers or strings. An object held through a later base or
   an interface is read back as the same object, seen through the field's type.
   **What is refused**: a function value, a pointer, a future and an actor reference, met
   anywhere in the value; `serialize` raises `serialize.SerializeException`, naming the
   type and the field (`WithFunction.f: a function cannot be serialized`). A native
   address (3.9 rule 9) means something in this process only: the message names the field
   and its class (`` `_addr` of `lang_ffi_NativePtr` is a native address: it is not
   serialized ``). *(tested by `serialize/basics`, `serialize/maps`; an actor reference by
   `vm/actor_ref_fields`; a native address by `vmlang/380_native_address_paths`)*
3. **A stream is portable.** It holds no number of the virtual machine's type table and
   no address, and does not depend on the machine's byte order: another program that
   declares the same types, on another machine or on another virtual machine, reads it.
   *(tested by `vm/serialize_writer_writes_the_frozen_stream`,
   `vm/serialize_another_program_reads_the_stream`, `vm/serialize_the_bytes_of_an_int32`)*
4. **A stream is read by names.** Types are matched by their module-qualified name, the
   fields of a class or a struct by their names, whatever their order, and an enum's
   members by their names. A field the stream holds and the reader's type lacks is read
   and dropped; a field the reader's type has and the stream lacks takes the value its
   declaration gives it (for a class, its field initializers run before the fields read
   are written), or zero when it has none. A renamed type or field is a new one. *(tested
   by `vm/serialize_writer_writes_the_first_version`,
   `vm/serialize_the_second_version_reads_the_first`)*
   **A `#flags` value** (3.11 rule 6) that is no member is written as the set of the members
   that name its bits, and read as the OR of the reader's members of those names; a reader
   whose enum is not `#flags` refuses it. A value with a bit no member can name (a bit of no
   member, or only of a member with bits the value lacks) is refused when it is written,
   naming the value and those bits. *(tested by `serialize/flags`)*
   **A variant is read by its arms' shapes.** A field of a variant type, an element of an
   array of variants or a value of a map of variants is read when the reader declares a
   variant there too: the arm the value uses is looked for among the reader's arms by its
   shape (`int32`, `string`, a type by its name), whatever its rank. An arm added elsewhere,
   arms in another order, or an arm removed that the value does not use change nothing; a
   class an arm names is read by its own rule (its fields by name). A value that uses an arm
   the reader does not have is refused, naming the field, the arm and the variant:
   ``Msg.p: the arm `bool` of `variant<int32,string,bool>` is not known here``. A reader
   older than the writer thus refuses only the values of the arms it does not know; the
   stream's format and version do not change. *(tested by
   `vm/serialize_variant_writer_writes_the_frozen_streams`, `vm/serialize_variant_older`,
   `vm/serialize_variant_reordered`, `vm/serialize_variant_removed`,
   `vm/serialize_variant_typedef`)*
5. **What `deserialize` refuses**, by `serialize.UnreadableValueException` (a
   `serialize.SerializeException`) whose message says what and where, and whose fields
   `type_name`, `field` and `reason` (`serialize.UnreadableReason`) say it to a program:
   bytes that are not a stream, truncated or corrupt; another version of the format; a
   root whose type is neither `T` nor a class derived from it; a class the reader does
   not have; an enum member it does not have; a variant's arm it does not have (rule 4);
   a field whose type is not the same on both sides. A stream past the limits that protect the reader (the nesting of
   values, the number of objects, the number of types) is refused by a plain
   `SerializeException`: it is no fault of the bytes. No partly read value is ever
   returned. A value nested deeper than 64 levels (a chain of objects, each holding the
   next, counts one level per object) is refused when it is written as well. *(tested by
   `serialize/errors`, `serialize/unreadable_value`, `serialize/refusal_reasons`,
   `vm/serialize_a_renamed_enum_member_is_refused`,
   `vm/serialize_a_class_the_reader_lacks_is_refused`, `vm/serialize_reader_type_changed`;
   the nesting by `serialize/limits`; the limits on objects (1,048,576) and types (65,536)
   *untested*: a test would allocate a million objects, which the stress builds of the
   virtual machine collect at every allocation, or write more than 65,536 types)*
6. `serialize.peek_type_name(b)` gives the canonical name of the root's type and
   `serialize.format_version(b)` the version of the format, without reading the value;
   both raise `SerializeException` on bytes that are not a stream. *(tested by
   `serialize/basics`, `serialize/errors`)*
7. **`serialize` refuses an object of an exclusive class** (8.15), met anywhere in the
   value, by `SerializeException`, whose message names the class reached first, then why
   it is exclusive: `` `Shelf` is an exclusive class: it is not serialized (it holds
   `Handle` in `Shelf.h`) ``. `serialize<T>` and `deserialize<T>` declare `<T is not
   exclusive>`: a `T` whose declared types show one is refused when the program compiles
   (`KQC-E260`); a subclass that holds one is refused when it runs. What else `serialize`
   refuses -- an actor reference, a function value, a `future`, a pointer -- is refused when
   the program runs (10.7).
   `deserialize` gives each `transient` attribute by its initializer, after the other
   fields are read (8.14). *(tested by `vmlang/376_exclusive_and_transient`)*

## 10.6 Frozen values: `freeze` and `frozen T`

A frozen value is copied once into the **frozen region** of the process, read-only from then
on, and read in place by every actor of the process, without a copy. It suits data built once
and read everywhere: tables, configurations, catalogs.

1. `freeze e` copies the graph of the value of `e` once into the frozen region and gives a
   value of type `frozen T`, `T` the type of `e`. The copy is made from a `clone` of the value
   (10.2): each `transient` attribute it reaches is given by its initializer (8.14), a
   subclass's too, and the value given keeps what it held. A value that reaches no such
   attribute is copied once, straight into the region, without a copy in the heap of the
   actor that freezes it. Freezing a frozen value gives it back as it is. Any actor may
   freeze, under the size of the region, `kqvm --frozen-size` (64 MiB by default). *(tested by
   `vmlang/389_frozen_values`, `vmlang/390_frozen_types`,
   `vmlang/393_frozen_transient_of_a_subclass`)*
2. `frozen T` is a type: of a variable, a parameter, a field, a result, a `typedef`. On a type
   whose values hold no reference -- a number, `bool`, `char`, a string, an enum, a struct or a
   tuple of these -- `frozen T` is `T`: such a value is copied wherever it goes.
3. **Nothing changes a frozen value.** Through a value of type `frozen T`, a field or an element
   is not assigned, a `var` method is not called, and the value is not given to a `var`
   parameter (`KQC-E345`). What is read through it -- a field, an element, the variable of a
   loop over it, what a method of it returns, a `cast` of it to a class its own extends -- is
   frozen itself, unless its type holds no reference; `is` and `isfrom` test it as a `T`
   (`regression/frozen__is_and_cast`). A variable of type `frozen T` may be given another frozen value. A write the
   compiler cannot see (through a pointer, a native) stops the program: the region is sealed,
   and the virtual machine names the write and exits with code 70. *(tested by
   `regression/frozen__an_element_assigned`, `regression/frozen__a_field_of_an_element_read_from_it`,
   `regression/frozen__a_var_method_of_the_language`, `regression/frozen__a_var_method_of_a_class`,
   `regression/frozen__an_element_of_a_field`, `regression/frozen__given_to_a_var_parameter`,
   `regression/frozen__the_variable_of_a_loop_over_it`, `regression/frozen__a_cast_of_it_written`,
   `vm/frozen_write`)*
4. **A frozen value goes only where `frozen` is written.** A value of `frozen T` is not given
   where a `T` is expected (`KQC-E346`): a `clone` of it is a `T` that may change. Only
   `freeze` makes a frozen value: a `T` does not go where a `frozen T` is expected
   (`KQC-E240`). *(tested by `regression/frozen__given_where_a_value_that_may_change_is_expected`,
   `regression/frozen__a_value_that_may_change_into_a_frozen_place`)*
5. **What does not enter.** An actor reference, a function value, a `future`, a pointer and an
   iterator are refused (10.7): the compiler refuses `freeze` of a type that holds one
   (`KQC-E347`, naming the field), and the virtual machine refuses what the declared types do
   not show (a subclass that holds one) with `FrozenException`. A `transient` field counts:
   its initializer is evaluated again and what it gives is frozen. An object of an exclusive
   class is refused as by `clone` (`KQC-E328`, 8.15), and in a `transient` field by
   `KQC-E347`. A full region raises `FrozenException`, whose message names `--frozen-size`.
   *(tested by `regression/frozen__an_actor_frozen`, `regression/frozen__a_function_value_frozen`,
   `vmlang/389_frozen_values`, `vm/frozen_region_full`)*
6. **Between actors**, a frozen value crosses as itself (11.5 rule 2 bis). The region belongs
   to the process: a frozen value is never written into a file or sent to another process as
   itself. To an actor of another node (`net.link`), it goes as its content, and the node
   that receives it freezes it again, within two bounds: its region, and the share of the region
   that the values frozen for messages from other nodes may hold while they live
   (`kqvm --frozen-remote-share`, 25 % by default). A message whose frozen value finds no room is
   refused, and nothing of it runs: its caller gets `FrozenException`, whose message says what
   lacked room -- the region or the share --, on which node, for which actor. A reply whose
   frozen value finds no room on the caller's node raises the same there. *(tested by
   `vmlang/391_frozen_across_actors`, `modules/net.link/frozen_remote`)*
7. **A frozen value lives as long as something holds it.** The collector never moves it. A
   frozen value that no actor holds any more -- in its heap, in a module global, in a message
   in transit, or through another frozen value -- is released lazily: once every actor alive
   has run a full collection that did not reach it (the virtual machine asks an actor at rest,
   and the program waiting for a reply, to run one), its pages are given back and taken by the
   next values frozen. A module `val` frozen at its initialization (rule 8) is held by its
   global as long as its module is loaded. *(tested by `vm/frozen_blocks_released`,
   `vm/frozen_values_in_transit`, `vm/frozen_release_with_actors_at_rest`,
   `vm/frozen_release_while_the_root_waits`)*
8. **A module `val` of plain data is frozen** once the module's initialization gives it its
   value -- plain data as 11.1 rule 6 says: numbers, strings, enums, and arrays, maps, tuples
   and structs of those. Its type stays as declared: a `val` is never changed already (4.1),
   and a slice or a `clone` of it is a value that may change. Every actor reads it in place.
   *(tested by `vmlang/392_frozen_module_vals`, `vmlang/288_actor_reads_module_val`)*
9. **A module `val` of a `frozen T`** is read by an actor in place, as a `val` of plain data
   (11.1 rule 6): `val routes : frozen map<string, Route> = freeze build_routes()`. A module
   `var` of a `frozen T` is not: the root may give it another value. A frozen value stored
   by an actor into a module global is stored (11.1 rule 6).
   *(tested by `lang/frozen__an_actor_reads_a_frozen_val`, `lang/frozen__an_actor_reads_a_frozen_var`)*

## 10.7 What a copy may hold: one table

`clone`, `freeze`, `serialize` and a message of an actor interface (or a signal, 15.7 rule 3,
11.13) copy a value out of its place. One table says what each refuses; the compiler applies
it where the declared types show the value, the virtual machine where they do not (a subclass
behind a field typed by its base).

| a value holds, at any depth | `clone` | `freeze` | `serialize` | a message |
|---|---|---|---|---|
| an object of an exclusive class | refused | refused | refused | refused |
| a reference typed by an actor class | yes | refused | refused | refused |
| a reference typed `Actor` or by an actor interface | yes | refused | refused | yes |
| a function value | yes | refused | refused | refused |
| a `future`, a pointer, an iterator | yes | refused | refused | refused |
| numbers, strings, arrays, maps, structs, tuples, variants, objects of other classes | yes | yes | yes | yes |

1. **At any depth**: the elements of an array, the entries of a map, the fields of a struct,
   of an object and of its class's parents, the arms of a variant, the items of a tuple. A
   static field is the class's, not the value's.
2. **A `transient` field** is not copied: it is evaluated again by its initializer. `clone`,
   `serialize` and a message pass over it; `freeze` counts it, since it freezes the value
   the initializer gives (10.6 rule 5).
3. **The codes**: an exclusive class `KQC-E328` (`clone`, `freeze`), `KQC-E260` (`serialize`,
   by `<T is not exclusive>`), `KQC-E324` (a message); the rest of `freeze` `KQC-E347`, of a
   message `KQC-E324`. The rest of `serialize` is judged when the program runs
   (`SerializeException`). When the program runs: `CloneException`, `FrozenException`,
   `SerializeException`.
   *(tested by `vm/portable_coherence`, which checks each cell against the compiler and the
   virtual machine)*
4. **One table in the virtual machine too**: the deep copy (`clone`, `freeze`, the copy of a
   message to the receiver's heap) and `serialize` consult the same one. A message is judged
   where it is declared: when the program runs, the copy of a message to another actor of the
   process refuses only a `future`, which stays with the actor awaiting it (11.5 rule 6).
   *(tested by `vm/portable_coherence`)*
