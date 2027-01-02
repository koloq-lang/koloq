# 11. Actors

**Status: audited (2026-10-31); 11.6 rule 6, 11.8 rule 3, 11.9 rules 4 and 5, 11.11 written (2026-11-17).** Rules marked *untested* have no test program yet.

An actor is an instance of an actor class that runs isolated from every other: it owns
its state, receives messages one at a time, and shares no mutable object with anyone.
This chapter defines actor classes, their creation, messages and futures, what crosses
between actors, their lifecycle, and supervision. Classes in general are defined in
chapter 8; `mov` and `clone` as values in chapter 10.

Error tests named `core/…` are in `tests/lang/core/programs/`; run-time tests named
`vmlang/…` are in `tests/vm/lang/programs/`, `vm/…` in `tests/vm/cases/programs/` (the
C VM's cases), and `native_fixes__…` in `tests/lang/regression/programs/`.

## 11.1 Actor classes

1. `actor class C extends Actor { … }` declares an actor class. `actor` modifies a class
   declaration only. *(tested by `core/actor_basic_errors`)*
2. An actor class extends `Actor` or another actor class; a class that is not an actor
   cannot extend an actor class. With multiple inheritance, `Actor` is merged once.
   *(tested by `core/actor_inheritance_errors`, `vmlang/25_actor_inheritance`)*
3. The rules of chapter 8 apply, except where this chapter says otherwise. In
   particular a handler that assigns a field carries the `var` suffix (8.4).
4. An actor class need not declare a constructor. If it declares some, they are chosen
   by the arguments of `spawn` (11.2). `Actor` has no constructor, nor has an actor class that
   declares none: a constructor of a class that extends one calls no `super.init()` for it
   (`KQC-E271`). *(tested by `vmlang/23_actor_basic`; the refusal by
   `regression/actors__super_init_with_no_constructor`)*
5. Every method of an actor class that is not a lifecycle hook (11.6) or a built-in
   operation is a **handler**: calling it on an actor reference sends a message
   (11.3). A `virtual` handler is dispatched on the class the actor was spawned as,
   whatever the type of the reference the message is sent through (8.8 rule 1).
   *(tested by `vmlang/318_actor_virtual_handler`)*
6. **Module globals.** Code written in an actor class — handlers, constructors, field
   initializers and the lambdas they contain — may read a `const`, a module `val`
   whose value is plain data (numbers, strings, enums, and arrays, maps, tuples and
   structs of those), and a module `val` of a `frozen T` (10.6). It reads that value in
   place: the module freezes a `val` of plain data once it has its value (10.6 rule 8).
   Any other use of a module global is
   a compile-time error: a `var` (a `var` of a `frozen T` too: the root may give it another
   value), read or written, and a `val` whose value reaches a class instance or a pointer
   and is not a `frozen T`. A function the actor calls is not checked by this rule at
   compile time; at run time, such a function that stores into a module global an object
   of the actor's own heap -- a string built at run time, an array, a map, a class instance,
   or a struct or tuple holding a string or a reference -- raises `ActorException` naming
   the global, and nothing is stored. A number, a bool, an enum, a literal string or a
   frozen value is stored. *(tested by `vmlang/373_actor_global_store`,
   `lang/frozen__a_map_of_frozen_values`)*
   *(decisions L2; tested by `core/actor_globals_errors`, `core/actor_globals_ok`,
   `vmlang/288_actor_reads_module_val`, `lang/frozen__an_actor_reads_a_frozen_val`,
   `lang/frozen__an_actor_reads_a_frozen_var`)*
6 bis. **No static member.** An actor class and an actor interface declare no `static`
   member -- no `static var`, no `static val`, no `static fn`: what a class holds once would be
   reached by all its actors, which share no state. It is a compile-time error,
   `KQC-E298` ("an actor class cannot declare a static member: actors share no state; use a
   field, a `const` or a module function"). A module function or a `const` takes the place of
   a static one. *(tested by `lc12_replyto__in_a_static_method`,
   `lc12_replyto__a_static_reply_method`, `signals__emitted_from_a_static_method`)*
7. **A generic actor class.** An actor class may have type parameters, as any class
   (3.13): `actor class Cell<T> extends Actor`, created by `spawn<Cell<int32>>(4)`. Each
   instance is an actor class of its own; a generic actor class may extend another
   (`actor class Named<T> extends Cell<T>`), and an instance's reference crosses in a
   message as any actor reference (11.9 rule 2). A library exports a generic actor class as
   any generic class. *(tested by `actor_generics__a_generic_actor_class`,
   `actor_generics__a_generic_actor_class_of_a_library`,
   `actor_generics__a_generic_actor_class_of_a_dynamic_library`, in
   `tests/lang/regression/programs/`)*

8. **A handler called on `self` is a direct call.** In a method of an actor class,
   `self.m(...)`, or `m(...)` named alone, runs the handler at once, inside the message
   being handled, as a method of an ordinary class: no message, no mailbox. It is written
   as a statement, or its result given with `=` (`var x = self.m()`); `await self.m()` and
   `async self.m()` are refused (`KQC-E297`), with the help "`self.m()` is a direct call;
   to send a message to this actor, use a reference: `var me = self()`, then
   `async me.m()`". `self()` is the actor's reference (11.6 rule 2): `self().m(...)`, as
   `var me = self()` then `me.m(...)`, is a message in the three forms of 11.3. Sent, it is
   handled after the current message ends; `async self().m()` gives a future resolved
   then; `await self().m()` waits for the actor itself, a cycle of one (11.3 rule 4), and
   raises `ActorException`; `var x = self().m()` is `KQC-E299`, as for any message.
   *(tested by `core/actor_self_call_errors`,
   `regression/actor_self_calls__a_direct_call_and_a_message_to_itself`,
   `regression/actor_self_calls__a_message_to_itself_is_not_given_with_assign`)*

## 11.2 Creating an actor

1. `spawn<T>(args)` creates an actor of class `T` and returns a reference to it, typed
   `T`. It is the only way: `T(args)` is a compile-time error, and so is `spawn<T>` for
   a class that is not an actor class. `spawn<I>` of an actor interface (15.7) is `KQC-E322`: an
   actor is spawned as a class that implements it. *(tested by `core/actor_spawn_errors`)*
2. The arguments of `spawn<T>` are checked as those of a call `T(args)`: overloads,
   conversions, number. *(decision L7; tested by `core/actor_supervision_errors`,
   `core/spawn_constructor_errors`)*
3. **Options.** After its arguments, a spawn takes options, each `<word>: <string>`, in any
   order: `pool: "name"` places the actor in a worker pool (11.8); `name: "worker-1"` names
   it at its creation, as `lang.actor.register` would once it exists (11.9 rules 5 and 6):
   the name is unique in the program, and a name taken refuses the spawn with
   `ActorException` (`spawn: the name 'worker-1' is taken`), no actor created. Another word, an
   option written twice, or a value that is not a string is `KQC-E333`. Both options travel
   in one form of the virtual machine, `actor_spawn_with`, by pairs (`doc/format/opcodes.md`);
   `pool:` alone keeps `actor_spawn_pool`. *(tested by `vmlang/384_actor_spawn_name`,
   `regression/lc6_find__an_actor_interface_of_a_dynamic_library`,
   `regression/lc6_spawn__an_unknown_option`, `regression/lc6_spawn__an_option_given_twice`,
   `regression/lc6_spawn__an_option_that_is_not_a_string`)*
4. One `spawn` creates exactly one actor, whatever the depth of its class hierarchy.
5. Creating an actor runs, in order: the construction of its object (8.2 rule 4) with
   the chosen constructor, then `onStart()`. Only then does it receive messages.
   *(tested by `vm/actor_on_restart_before_on_start`)*
6. A `spawn` that cannot reserve the actor's heap and stack, the address space being
   exhausted, raises `ActorException` in the spawner, naming the sizes and the reason, and
   creates no actor; before that, it gives the actor a smaller heap (11.8 rule 3).

## 11.3 Messages

1. A call of a handler on an actor reference is a **message** (a call on `self` is not one,
   11.1 rule 8). It takes one of these forms:

   | Form | Meaning |
   |---|---|
   | `a.m(args)` | send, and do not wait; a result is dropped |
   | `var f = async a.m(args)` | send, and keep a `future<T>` for the result (11.4) |
   | `var x = await a.m(args)`, `x = await a.m(args)` | send, and wait for the result |
   | `await a.m(args)` | send, and wait for the handler to finish |
   | `async a.m(args) replyto self.k` | send, and have the reply come back as a message to `k` (rule 7) |

   `= a.m(args)` is a compile-time error; so are `await` on a value that is neither a
   message nor a future, `async` on anything but a message, and a target of `await` whose type
   is not the handler's result type. A handler that returns nothing has no value to
   bind: only `await` waits for it. *(tested by `core/actor_s9_errors`,
   `core/actor_s10_errors`, `core/actor_s11_errors`, `core/actor_s12_errors`,
   `vmlang/24_actor_sequencing`)*
2. **One message at a time.** An actor runs one handler at a time, to its end. While a
   handler waits at an `await`, the actor stays busy with it: other messages wait in its
   mailbox. A handler's fields are therefore never changed by two handlers at once.
3. **Order.** Messages sent by one sender to one actor are handled in the order they
   were sent, whether that sender waits for them or not. *(tested by
   `vmlang/305_spec_actors`)* No order is defined between messages from different
   senders.
4. **Cycles of waits.** An `await` that would close a cycle of actors waiting for one another
   (`A` waits for `B`, which waits for `A`), or a wait on a future that would, raises
   `ActorDeadlockException` (an `ActorException`) at once in the actor that would close it,
   naming the cycle by the classes of its actors: `deadlock: B -> A -> B`. The call is not sent. The exception
   then goes back up the waits as any other (rule 5). An actor that waits for itself is
   a cycle of one. The waits of `all_responses` and `first_response` are checked as `await` on each
   future, and so is a wait made inside a nested call of the virtual machine (a callback
   of the native interface, a reflected call). With a timeout, a wait of `all_responses` or
   `first_response` is checked but not seen by the other actors: a cycle that another closes
   through it ends at the timeout. *(decision L24; tested by `vmlang/315_actor_wait_cycle`,
   `vmlang/349_actor_wait_cycle_await`)*

5. **Failure of a handler.** When a handler lets an exception escape, the actor's
   `onError` runs, then:
   - if the sender waits for the reply (`await` or a future), the exception is raised at
     the sender's `await`, with its type and fields; the actor is otherwise not affected
     and goes on with its next message;
   - otherwise the actor has **failed**, and supervision decides (11.7).
   *(tested by `vmlang/189_actor_callee_crash`, `vm/actor_on_error_reply_expecting`,
   `vm/actor_on_error_fire_and_forget`, `vm/restart_policy_…`)*

   **A fault of the virtual machine** in a handler -- a stack overflow, a heap run out, an
   instruction that faults -- is a failure too, and never a silent one: it is written on the
   error output, as the root's is (`kqvm: actor 2 (Runner): stack overflow at opcode 0xA0 in
   Runner@deep at word 2`), and a sender that waits receives an `ActorException` that names
   it (`the called actor Runner faulted: stack overflow at opcode 0xA0 in Runner@deep at word
   2`). The actor goes on with its next message. A sender that does not wait receives
   nothing; supervision decides, as for an exception. *(tested by
   `vmlang/378_closure_crosses_actor`)*
6. `main` is not an actor; an `await` in `main` blocks it until the reply comes. An `await`
   written in a function or in a method of an ordinary class waits in whatever runs it: the
   actor whose handler called it, which stays busy with that message meanwhile (rule 2) and
   receives the exception of the actor called, with its type (rule 5); or `main`. The cycles
   of rule 4 are checked through it too. *(tested by
   `regression/actors__await_in_an_ordinary_class`, `vmlang/349_actor_wait_cycle_await`)*

7. **The reply call.** `async a.m(args) replyto self.k`, a statement, sends the message as
   `async` does and lets the caller go on, keeping no future: the reply comes back to this
   actor as a message to its method `k`, whose one argument is the future of the call, already
   resolved (11.4 rule 6). `async a.m(args) within <ms> replyto self.k` bounds the wait (11.8
   rule 5).
   - It is written in a method of an actor class, not static: not in `main`, a function, a
     constructor or a method of an ordinary class (a static method has no `self` to name,
     `KQC-E270`). The call after `async` is a message, on a reference to an actor (not on
     `self`, rule 1); what it gives the handler crosses as for `async` (11.5). `k` is a method
     of the caller's class or of a parent, not static, returning nothing, with one parameter of
     type `future<T>`, `T` what `a.m` returns. A handler that returns nothing has no reply to
     send: a reply call to it is `KQC-E342`, as `var f = async a.m()` is refused (rule 1); a
     caller that wants its end or its failure has it return a value (its result, or a `bool`).
     Anything else is `KQC-E342`, and so is the form used as a value (`var f = async a.m()
     replyto self.k`), or `replyto` after an `await`. `replyto` is a reserved word (1.3).
   - **The reply message** is an application message of the caller: `onBeforeMessage` and
     `onAfterMessage` wrap it as any other (11.6 rule 1), with the reply method's name.
   - **Order.** The reply enters the caller's mailbox when the callee's handler ends: after
     the messages that handler sent the caller, which come from the same sender (rule 3). No
     order is defined between it and the messages of other senders.
   - **The callee** handles the message as any `async` one: an exception of its handler goes
     into the future (rule 5), with its type and fields; the callee does not fail and goes on
     with its next message.
   - **Nothing waits**, so a reply call closes no cycle of waits (rule 4): two actors may send
     each other reply calls. A caller stopped before the reply comes receives nothing; the
     reply is dropped, and an exception it holds is reported as a future never awaited
     (11.4 rule 3).

   *(tested by `regression/lc12_replyto__a_result`, `…__the_callee_exception`,
   `…__after_the_callee_messages`, `…__two_actors_call_each_other`, `…__the_caller_stopped`,
   `…__through_a_static_library`, `…__through_a_dynamic_library`; the refusals by
   `…__an_expression`, `…__in_main`, `…__in_a_function`, `…__in_an_ordinary_class`,
   `…__in_a_static_method`, `…__in_a_constructor`, `…__on_self`, `…__not_a_message`, `…__after_await`,
   `…__not_a_method_of_self`, `…__an_unknown_method`, `…__a_static_reply_method`,
   `…__a_reply_method_that_returns`, `…__a_parameter_of_another_type`,
   `…__a_handler_that_returns_nothing`, `…__a_value_reply_to_a_handler_that_returns_nothing`,
   `…__a_future_void`, `…__a_reserved_word`; the hooks by `…__the_hooks_wrap_the_reply`)*


## 11.4 Futures

1. `var f = async a.m(args)` gives a `future<T>`, `T` being the handler's result type, without
   waiting. `var x = await f` waits for it and gives the `T`. `var x = await a.m(args)` is the same
   as `var f = async a.m(args)` followed by `var x = await f`. A future is opaque: made by
   `async` only, read by `await` only, never converted to or from another type (`KQC-E230`),
   and it crosses no actor boundary (11.5 rule 6). *(tested by `vmlang/26_actor_future`,
   `core/actor_future`, `regression/lc6_opaque__a_future_converted_to_an_integer`)*
2. A future is awaited at most once; a second `await` on it raises an `ActorException`
   whose message is `invalid or already-consumed future handle`, which a `try` catches. A
   collector (`all_responses`, `first_response`, with a time limit or not) given an array
   holding a future already consumed raises the same exception before it waits for any:
   the other futures of the array are not consumed. An `await ... within` that ends at
   its limit does not consume it (11.8 rule 4). *(tested by `vm/future_awaited_twice`,
   `vm/future_collected_twice`, `vm/future_consumed_then_collected`,
   `vm/future_collectors_consumed`, `vmlang/385_actor_within`)*
3. A future never awaited: its result is dropped. If its handler fails, the actor goes
   on as for a reply-expecting message (11.3 rule 5), and the failure is kept by the
   future: at the end of the program, each future never awaited that keeps one is
   reported on the error output (`a future never awaited failed: <Type>: <message>`), and
   the exit status is **1**. The futures `first_response` drops (rule 4) are not reported.
   *(tested by `vm/future_failure_never_awaited`)*
4. `await all_responses(futures)` waits for every future of the array and gives their results in
   the order of the array. If some fail, it waits for all of them, then raises the
   exception of the first failing one in that order. `await first_response(futures)` gives the
   result of the **first future of the array**; the others keep running and their
   results are dropped. Both are awaited with `await`. *(tested by `vmlang/26_actor_future`)*
5. Sending several messages to one actor does not make them run in parallel (rule 11.3.2);
   parallel work needs several actors.
6. **The future of a reply call** (11.3 rule 7) is handed to the method after `replyto` once
   the reply is there: `await f` there never waits, and gives the `T` or raises the callee's
   exception, or the `ActorTimeoutException` of `within`. It is an ordinary future otherwise:
   awaited at most once (rule 2), never awaited it is reported if it holds a failure (rule 3),
   and it may be kept in an attribute and awaited by a later message of the same actor. There
   is no `future<void>`: Koloq has no `void`, and a handler that returns nothing gives no
   reply call (11.3 rule 7). *(tested by
   `regression/lc12_replyto__a_handler_that_returns_a_bool_for_its_end`,
   `…__a_future_never_awaited`, `…__a_future_kept_in_an_attribute`, `…__a_future_void`)*

## 11.5 What crosses between actors

1. A value of a **value type** — numbers, `bool`, `char`, enums, and structs and tuples
   whose fields are all value types — is copied into a message, a reply or a constructor
   argument of `spawn`.
2. A value of a **reference type** — class instances, arrays, maps, and aggregates that
   contain one — must be given in one of these ways, for arguments and for the results
   of handlers alike:
   - `mov x`, where `x` is a local variable or a parameter: the value is transferred;
   - `clone e`, any expression: a deep copy is sent;
   - a literal written in place (`"text"`, `[1, 2]`, `(1, "a")`, `{ … }`), or a slice
     (`xs[a:b]`): a fresh value nobody else holds.

   A bare reference is a compile-time error, and so is `mov` of a field, a global or a
   temporary. **A string** crosses without `mov` or `clone`, alone or in an aggregate of
   values, as an actor reference does (11.9 rule 2): it cannot be changed in place, so no two
   actors can see each other's changes through it; the receiver gets its own copy.
   *(tested by `core/actor_ownership_errors`,
   `core/actor_return_errors`, `core/actor_move_errors`, `vmlang/27_actor_move`,
   `vmlang/285_actor_tuple_literal`, `native_fixes__strings_cross_actors`,
   `native_fixes__mov_of_a_field`, `native_fixes__slice_crosses_actors`)*

   2 bis. **A frozen value** (10.6) crosses as itself, with neither `mov` nor `clone`: as an
   argument, as the result of a handler, as an argument of `spawn`. Every actor of the
   process reads the same value in place, which none can change.
   *(tested by `vmlang/391_frozen_across_actors`)*
3. **Isolation.** The receiving actor gets an object that no other actor can reach.
   After `mov x`, another reference to the same object (an alias taken before) still
   reaches the original, which the receiver does not see: neither side sees the other's
   changes. An object of an exclusive class is the exception: `mov` empties the
   original (rule 7). *(tested by `vmlang/346_actor_isolation_after_mov`)*
4. `mov` is valid in a message, a reply, a `return`, and when a local variable is given
   to another, declared there or before (`var b = mov a`, `b = mov a`: `a` is emptied,
   without a copy); in an ordinary call it is a compile-time error. `mov` or `clone` of a
   value type is a no-op, reported as a warning. *(tested by `core/actor_move`,
   `native_fixes__mov_into_assigned_local`)*
5. **After `mov x`**, `x` must not be read until it is assigned again: the compiler
   refuses every read that may follow the `mov` — in the next pass of a loop, after a
   `mov` made in one branch. `MovedValueException` is the virtual machine's guard for a
   read no compiled program makes. *(tested by `core/actor_move_errors`,
   `vm/moved_value`)*

6. A raw `pointer<T>`, alone or inside an aggregate, cannot cross: it is a compile-time
   error. *(tested by `core/actor_ownership_pointer`)* **A `future` and an iterator cross
   nowhere** either: given to an actor, returned by its handler, or given to `spawn<T>`,
   alone or inside an array, a map, a tuple, a variant, a struct or an attribute of an object
   -- its own or one its class inherits; not a `transient` one, which does not cross (rule
   8) --, they are `KQC-E334`. A future is waited for by the actor that made it; an iterator
   walks the heap it was made in. What the compiler cannot see -- a future held by a subclass
   reached through its base class, an interface or a reflection box -- the virtual machine
   refuses when it copies the value: the call, the reply, the `spawn` or the `emit` raises
   `ActorException` naming the field (`` a future crosses no actor: `PendingJob.result` holds
   one ``), and the actor called runs nothing. *(tested by
   `regression/futures__one_held_through_a_base_class_crosses_no_actor`)* What crosses: a value, a reference by `mov` or `clone`, a
   function value (copied with what it captures, rule 5 of 10.2: a captured object of an
   exclusive class is **given**, the sender's original emptied), an object of an exclusive
   class by `mov` (rule 7), an object that holds a native address (3.9 rule 9);
   `lang.ffi.NativeAddress` alone is a pointer. *(tested by
   `regression/lc6_boundary__a_future_given_to_an_actor`,
   `regression/lc6_boundary__a_future_returned_by_a_handler`,
   `regression/lc6_boundary__an_array_of_futures_given_to_an_actor`,
   `regression/lc6_boundary__an_iterator_given_to_spawn`; an attribute by
   `regression/futures__an_object_holding_a_future`,
   `regression/futures__an_object_inheriting_a_future`,
   `regression/futures__a_transient_attribute_holding_a_future`)*
7. **An object of an exclusive class** (8.15), alone or inside a value, crosses by `mov`
   only: `clone` refuses it (10.2 rule 5). Captured by a function value that crosses, it is
   given the same way, as every copy to an actor gives what it reaches (10.2 rule 5,
   `vmlang/378_closure_crosses_actor`). The receiver gets the object and the original
   is emptied, its fields zero (10.3 rules 2 to 5); a copy kept elsewhere by the sender
   reads a closed object. It does not cross an actor interface, whose messages may leave
   the process (15.7, `KQC-E324`). *(tested by `lc4__a_local_copy_is_given_by_mov_too`,
   `lc4__an_exclusive_class_does_not_cross_an_actor_interface`,
   `vmlang/376_exclusive_and_transient`)*
8. **A `transient` attribute** (8.14) of a value that crosses is not copied: the receiver's
   copy gives it by its initializer before the message's handler runs, and before the
   sender reads a reply. *(tested by `vmlang/376_exclusive_and_transient`)*
9. **`clone e` copies once.** Every crossing copies what it gives into the receiver's heap.
   When `e` holds only plain data -- numbers, `bool`, `char`, strings, enums, and arrays,
   maps, structs, tuples and variants of these -- and is not frozen, that copy is the one
   `clone` gives, and no other is made: `clone e` given to a message, to `spawn` or to
   `emit`, and `return clone e` in a handler, compile as `e`. The program means the same,
   and `clone` is still written (rule 2): the receiver's copy is its own, the sender's value
   untouched. A frozen value keeps its `clone`, which gives a copy that may change where the
   crossing would share the frozen value (rule 2 bis); so does a value that may hold an
   object of a class or an interface, since an object of an exclusive subclass, which the
   declared type does not show, is refused by `clone` (rule 7). *(tested by
   `regression/actors__clone_of_plain_data_crossing`,
   `…__clone_of_a_frozen_value_crossing`, `…__clone_of_an_object_crossing`)*

## 11.6 Lifecycle

1. `Actor` declares these hooks, `virtual` with empty bodies; an actor redefines them with
   `override` and their exact signature -- their name and parameters; a different signature
   is a compile-time error. A redefinition that changes the actor adds `var`:

   | Hook | Runs |
   |---|---|
   | `onStart()` | after the constructor, before the first message |
   | `onBeforeMessage(method : string)` | before each handler |
   | `onAfterMessage(method : string, ok : bool)` | after each handler; `ok` is false if it raised |
   | `onError(error : pointer<Exception>)` | when a handler fails (11.3 rule 5) |
   | `onFailure(method : string, sender : Actor, awaited : bool)` | after `onError`, for every message that fails, before its supervision decides (11.7) |
   | `onBeforeAwait()` | before each `await` of the actor waits |
   | `onRestart(reason : string)` | after a restart by supervision (11.7) |
   | `onTimer(name : string)` | when a timer fires |
   | `onStop()` | when the actor stops (rule 4), not after a failure |
   | `onActivate()` | when the actor is made again from an image, before the messages that waited (`image.md` section 7) |
   | `onPassivate()` | before the actor sleeps or moves -- not called in this version, which has neither |

   *(tested by `core/actor_inheritance_errors`, `core/actor_supervision_errors`,
   `vm/actor_on_error_reply_expecting`, `vm/actor_on_restart_before_on_start`,
   `vmlang/28_actor_lifecycle`, `regression/actors__the_hooks_activate_and_passivate`,
   `regression/actors__a_hook_keeps_its_signature`, `regression/actors__a_hook_says_override`)*
1 bis. **Two hooks are reserved**: `onUpgrade` and `onSignal` are hooks of a later version,
   whose types this one does not have. An actor class or an actor interface does not name a
   method after them (`KQC-E350`), so that declaring them breaks no program.
   *(tested by `regression/actors__on_upgrade_is_reserved`,
   `regression/actors__on_signal_is_reserved`)*

   `method` is the handler's compiled name, `Class@method`, an actor class of a dynamic
   library's included *(tested by `vm/dynlib_actor_hook_method_name`; the reply message by
   `regression/lc12_replyto__the_hooks_wrap_the_reply`; the others by
   `regression/actors__the_hooks_wrap_a_timer`, `…__a_gone`, `…__a_system_signal`)*. The two
   hooks wrap every message the mailbox delivers: an application message, the reply message
   of a reply call (11.3 rule 7), a timer's `onTimer`, the `gone` of a watched actor (11.12)
   and the method that receives a system signal (`os.signal`). They never wrap `onStart`,
   `onStop`, `onRestart` or `onError`; an actor that
   does not override them costs nothing per message. An `onBeforeMessage` that raises
   fails the message as its handler would have (the handler does not run, `onError`
   and `onAfterMessage(method, false)` do); an `onAfterMessage` that raises is ignored.
   **A hook is part of its message** (11.3 rule 2): `onBeforeMessage`, `onAfterMessage`,
   `onError` and `onFailure` run inside the message they serve, and an `await` in one of
   them waits as the handler's would -- the actor stays busy with that message, the next
   one waits in its mailbox, and the caller of an `await` gets its reply once
   `onAfterMessage` ended. *(tested by
   `regression/actors__a_hook_that_awaits_is_part_of_its_message`,
   `regression/actors__a_hook_that_awaits_fails_or_raises`,
   `regression/actors__a_hook_that_awaits_and_a_stop`)*

   **A hook sees its message's sender**: in `onBeforeMessage`, `onAfterMessage`, `onError`
   and `onFailure`, `self.sender()` is the sender the handler sees (rule 2), `nil` for a
   message no actor sent, the actor of another node that sent it for a message from there.
   *(tested by `modules/net.link/sender_in_hooks`)*

   **`onFailure`** runs for a message that fails -- an exception its handler does not
   catch, or a fault of the VM -- after `onError` and before the supervision decides
   (11.7): `method` names the message as `onBeforeMessage` names it (`Class@method`),
   `sender` is its sender (`nil` for none), `awaited` whether a caller waits for its
   reply. What it raises is ignored. *(tested by `vm/actor_on_failure`)*

   **`onBeforeAwait`** runs on the actor before each of its waits: an `await` on a call,
   with `within` or not, on a future, on `all_responses` or `first_response` -- once for a
   collector. Not before an `async` nor a call without a reply; `main`, which is no actor,
   calls none. An `await` inside the hook is allowed: it waits as any other and does not
   call the hook again. What the hook raises comes out of the `await`, in its place: the
   call is not made, and a `try` around the `await` catches it.
   *(tested by `vm/actor_on_before_await`)*

2. **Built-in operations** are called on `self` only, and run at once (they are not
   messages): `self()` gives the actor's own reference, typed with its class;
   `self.sender()` the sender of the current message, as an `Actor`, and `nil` (4.2) when
   no actor sent it -- a timer, a lifecycle message, a system signal (`os.signal`); in the
   method that receives a signal of the language, the actor that emitted it (11.13 rule 6),
   which may be `nil` for a signal from outside the program; `self.stop()`;
   and the timer operations of rule 5. Calling one on another reference is a
   compile-time error. *(tested by `core/actor_builtins`,
   `vmlang/286_actor_self_reference`, `vmlang/375_nil_actor_reference`)*

   **The sender of a message from another node** is a reference to the actor that sent it
   when that actor is bound to an identity (`net.link.bind`): the reference by that identity
   and the epoch it was bound at, made when the message arrives, which goes by the link the
   message came by. It is the reference `net.link.remote` gives for the same identity and
   epoch (`==` is true), and it behaves as any reference to an actor of another node: typed by
   `cast` (11.9 rule 1), a call through it goes by the link open to that node, a call without
   a reply is dropped and counted when there is none, and an `await` raises
   `ActorUnreachableException`. A message sent from another node's program, or by an actor
   bound to no identity, has a `nil` sender. The identity is the one the other node wrote;
   the link proves only the node (`lang.actor.call_origin().node`): a sender never names an
   actor of this node. *(tested by `modules/net.link/remote_sender`)*
3. **Stopping.** `self.stop()` lets the running handler finish and deliver its reply;
   then the actor's timers are cancelled, the messages waiting in its mailbox are
   dropped (a sender waiting for one gets `ActorStoppedException`, an `ActorException`),
   `onStop()` runs, and every later message is dropped the same way. *(tested by
   `vmlang/345_actor_stop`, `vm/actor_stop`; `onStop` by `vmlang/305_spec_actors`)*
4. **End of the program.** The program ends when `main` has returned and no message is
   waiting or running, no timer is armed and no restart is pending. Every actor still
   alive then runs `onStop()`. A message sent without waiting just before `main`
   returns is therefore handled. *(tested by `vmlang/305_spec_actors`)*
5. **Timers.** `self.scheduleTimer(name, intervalMs)` and
   `self.scheduleTimer(name, intervalMs, initialDelay)` arm a periodic timer,
   `self.scheduleOnce(name, delayMs)` a single one; `cancelTimer(name)`,
   `cancelAllTimers()` and `hasTimer(name)` manage them. The name is a string literal.
   A firing calls `onTimer(name)`, as a message. A timer armed in `onStop()` is ignored.
   `cancelTimer` and `cancelAllTimers` stop the deadlines to come: a firing already due
   when they run is a message sent, which still runs (once, for a periodic timer: see
   below); `hasTimer` is false from the cancel on. An armed periodic timer keeps the program alive. A periodic timer keeps the grid it was
   armed on, and has at most one firing in the mailbox: while one waits there, the periods
   that come due add none, so the periods an actor slower than its period misses fire once,
   and a message waits behind that one firing at most. A timer never fires before its
   deadline; how soon after it is the system's (its wake-ups). *(tested by `core/actor_timers`,
   `core/actor_timers_errors`, `vmlang/264_onstop_timer_ignored`,
   `vmlang/403_timers_periodic_late_once_queued`, `vmlang/406_timers_cancel_leaves_the_queued_firing`)*
5a. **Delays and instants.** A delay is an `int64` of milliseconds: `intervalMs`,
   `initialDelay` and `delayMs` reach some 292 million years, past what a deadline holds,
   where a timer saturates (it never fires); a delay of 0 or less fires as soon as the
   actor can run it. `self.scheduleAt(name, atMs)` arms a single timer at the instant
   `atMs`, milliseconds since 1970-01-01 00:00:00 UTC: the instant becomes a delay when the
   timer is armed, so a later change of the wall clock does not move it, and an instant
   already past fires at once; timers due together fire in the order of their instants,
   whatever order they were armed in and however long the actor takes between the two
   armings: an instant already past is in the mailbox when `scheduleAt` returns, and a
   firing waiting there never runs before one due earlier. An instant already past has
   fired when `scheduleAt` returns: `cancelTimer` does not stop it, and `hasTimer` is false.
   Its name is a string literal too. The instant of a text
   comes from `datetime.instant` (`"tomorrow 09:00 Europe/Paris"`), the next instant of a
   calendar event from `datetime.CalendarEvent.next_after`; a recurring event is armed
   again in `onTimer` (`self.scheduleAt("report", event.next_after(now))`), the VM keeps no
   calendar. *(tested by `vmlang/386_timers_int64_and_at`, `vmlang/401_timers_at_past_in_instant_order`,
   `vmlang/402_timers_at_past_armed_slowly`)*
6. **Stopping from outside.** `lang.actor.stop(a)` stops the actor `a` from any code
   that holds its reference, `main` included, and returns `false` when `a` is already
   stopped or already asked to stop, else `true`. It does not wait for the running
   handler: that message ends at its next call or loop iteration, and a message waiting
   at an `await` or in a long native (`time.sleep`, a blocking read) is woken and ended
   the same way; no `catch` and no `finally` of it runs. Its caller, and the caller of
   every message waiting in the mailbox, receives `ActorStoppedException`. Then the
   steps of rule 3 follow, `onStop()` running on a clean stack. An actor stopped this way
   is never restarted, whatever its `[restart].policy` (11.7). An object the ended message
   held is reclaimed as any unreachable object (10.4); a native resource it held (a file,
   a socket) is closed by its native finalizer at the next collection, at the latest when
   the actor's heap is given back. An actor that calls `stop` on itself finishes its
   current message first, as with `self.stop()`. Who may stop an actor is not restricted
   in this version. *(tested by `vm/actor_stop`: an actor at rest, in a message, in a long
   native, already stopped, with calls waiting, and by itself)*

## 11.7 Supervision

1. Supervision is configured outside the program, by a descriptor (a `.actor` file)
   whose `[actor].class` names the actor's class. `spawn<T>` looks it up in
   `KOLOQ_RUNTIME_DIR` if it is set, then in `runtime/` next to the program's `.kqx`,
   each directory and its subdirectories one level down. Without a descriptor, the
   actor is **unsupervised**. A descriptor that cannot be used makes `spawn` raise
   `ActorException`, naming the file. *(tested by `vm/descriptor_…`)*
2. **A failed unsupervised actor** is stopped: its waiting messages and later ones are
   dropped (`onStop` does not run), a sender waiting for a reply gets
   `ActorStoppedException` (an `ActorException`), what its objects held is closed at once
   (10.4 rule 1), a restart of its group does not bring it back, the rest of the program
   goes on, and the program's exit status is **1** whatever
   `main` returns; the error output names the exception (`<Type>: <message>
   (unsupervised)`). *(tested by `vm/restart_policy_never`,
   `vm/unsupervised_failure_names_the_exception`)*
3. **A failed supervised actor** is restarted with a fresh instance, which runs its
   constructor, then `onRestart(reason)` with `"<Type>: <message>"`, and keeps receiving
   the messages sent to it. `[restart].policy` decides when (decision L3):

   | `policy` | after a failure | after `self.stop()` |
   |---|---|---|
   | `on-failure` (default) | restart | stays stopped |
   | `always` | restart | restart (`reason` is `"actor stopped"`) |
   | `never` | as unsupervised (rule 2) | stays stopped |

   The end of the program never restarts an actor. *(tested by `vm/restart_policy_…`)*
4. Restarts are limited to `[supervision].max_restarts` within `within`; past
   that, a failure ends the program. `[restart].backoff` (`none`, `linear`,
   `exponential`, with `initial_delay` and `max_delay`) delays each restart.
   `[supervision].strategy` says which live actors of the same class restart with the
   failed one: `one-for-one` (it alone), `one-for-all` (every live instance of the class),
   `rest-for-one` (it and the live instances spawned after it). With the last two, the restart budget is shared by the
   class. *(tested by `vm/actor_one_for_one`, `vm/actor_one_for_all`,
   `vm/actor_rest_for_one`, `vm/actor_shared_group_budget_escalates`,
   `vm/actor_max_restarts_escalates_with_backoff`, `vm/actor_delayed_restart`)*

## 11.8 Pools and time limits

1. Actors run on worker pools; the default pool is `actors`. `runtime.toml` names pools
   and their thread counts; it is read once at start from `KOLOQ_RUNTIME_CONFIG` if it
   is set, else from `runtime/<program>/runtime.toml` next to the `.kqx`. A file that
   cannot be used stops the program before it runs, naming the file and the line. The
   choice of a pool never changes what a program computes. *(tested by
   `vm/runtime_toml_…`)*
2. `[runtime].call_wait_timeout`, or `[actor].call_wait_timeout` in a class's
   descriptor (which takes priority for calls to that class), bounds how long an `await`
   waits. Past it, the `await` raises `ActorTimeoutException`, an `ActorException` (`call
   timed out after <n> ms (its own limit); chain: ...`), and a late reply is dropped. A handling
   that runs under a deadline inherited from its chain of callers (a call from another node)
   waits no longer than it: the shorter of the two limits ends every wait, and the exception
   says so (`inherited()`, `origin()`, `chain()`; the guide, 48). Without either, an `await` waits
   without limit, but for an actor of another node (rule 6). `all_responses` and `first_response` given a timeout raise
   `ActorTimeoutException` too when it passes. *(tested by
   `vm/runtime_without_a_limit_a_call_waits`, `vmlang/122_actor_await_timeout`,
   `vmlang/381_actor_typed_exceptions`)*
3. **An actor's heap and stack.** Each actor has its own heap and its own stack (10.4
   rule 3). By default they have the sizes the program has (`kqvm --heap-size`,
   `--stack-size`). `[actor].heap_size` and `[actor].stack_size` in a class's descriptor
   size them for the actors of that class, in the form `kqvm --heap-size` takes: a number
   of bytes, or a number followed by `K`, `M` or `G`; any size `kqvm` accepts is accepted,
   more than 2 GiB included. Another value makes `spawn` raise `ActorException`, naming
   the file, the line and the key. A heap is reserved, not committed: it costs only what
   its actor uses -- but it takes its whole size in addresses. **When the addresses run
   short**, `spawn` gives the actor a smaller heap (a heap asked smaller than the bounds
   below is never changed): where the address space is small (Linux with fewer than 47 bits
   of addresses, as Raspberry Pi OS's 39), the heaps of the actors alive share half of it,
   an actor getting at most a sixteenth of what is left of that half, never under 256 MiB;
   and wherever a reservation fails (a `ulimit -v`, an address space full), it is tried
   again with half the heap, down to 16 MiB. On 47 bits and more nothing changes. When not even that smallest heap
   and the stack can be reserved, `spawn` raises `ActorException`, no actor created, naming
   the class, the sizes and the reason (`spawn: no address space left for an actor of
   Worker: its heap of 2147483648 bytes and its stack of 1048576 could not be reserved, nor a
   heap of 16777216 (too many actors alive, or a ulimit -v)`); it never faults. An actor whose heap runs out, or whose stack is too small for a
   recursion, fails its message (11.3 rule 5): a caller that waits receives the
   exception; otherwise supervision decides (11.7), and a restarted actor gets a heap with
   room again, what the failed instance held being reclaimed first. This replaces, for
   an actor, the end of the program of 10.4 rule 4. *(tested by `vm/actor_heap_stack`,
   `vm/descriptor_wrong_15_actor_heap_size`; the smaller heaps and the refusal by the
   virtual machine's `test_actor`, under a `ulimit -v` and under a budget)*
4. **`within`.** An `await` may end with `within <ms>`: `var r = await a.m() within 500`,
   `await a.m() within limit`, `var v = await f within 200`. It bounds that one wait, of an
   actor call or of a future, by a number of milliseconds: an integer expression, evaluated
   before the call is sent, replacing for this wait the limit of rule 2 -- an `await` of a
   call without `within` keeps the limit its class's `.actor` or `runtime.toml` gives, an
   `await` of a future the one `runtime.toml` gives, and each waits without limit only
   when none is given. Past it, the `await` raises
   `ActorTimeoutException` (`call timed out after 500 ms (its own limit); chain: ...`): a call's late reply is dropped;
   a future stays valid, and a later `await` of it gives its value. The limit is the callee's
   deadline too (`lang.actor.remaining_ms()`), or what is left of the caller's own when that ends
   sooner. A call whose message begins past it still runs, with no time left -- unless the
   called class's descriptor says `[mailbox] expired = "drop"`: it does not run then, and is
   counted (`ActorInfo.expired()`). A call whose deadline its chain of callers gave is dropped
   under either, and a future still waiting for it fails with `ActorTimeoutException`. `0` takes only a reply
   already there. A negative constant is `KQC-E335`; a negative value raises
   `ActorException` (`within: a negative time limit`). `within` after an `async` that is not a reply call (its
   future is bounded where it is awaited; a reply call: rule 5), after `all_responses` or `first_response` (they
   take their own time limit), or with a value that is not an integer is `KQC-E335`.
   `within` is a reserved word (1.3). *(tested by `vmlang/385_actor_within`,
   `vm/runtime_within`, `vm/mailbox_expired`, `lang.actor/message_id`, `regression/lc6_within__after_async`,
   `regression/lc6_within__after_all_responses`,
   `regression/lc6_within__a_limit_that_is_not_an_integer`,
   `regression/lc6_within__a_negative_limit`, `regression/lc6_within__a_reserved_word`)*
5. **`within` on a reply call.** `async a.m(x) within <ms> replyto self.k` bounds the time
   until the reply: past it, `k` receives the future failed with `ActorTimeoutException`
   (`call timed out after <ms> ms`), and the reply that comes later is dropped; the message
   already sent still runs. The limit is checked as in rule 4 (a negative value raises
   `ActorException` when the call is made). *(tested by `regression/lc12_replyto__within_expires`)*
6. **An `await` of an actor of another node is never without a limit.** In a node (`kqvm --host
   --node`), an `await` whose call or future goes to an actor of another node (a reference of
   `net.link`, guide 141), and that neither `within` (rule 4), nor a `call_wait_timeout` (rule
   2), nor the deadline of its chain bounds, ends at the remote default: `kqvm --remote-timeout`,
   else `[runtime].remote_timeout`, else 30 seconds; a duration of at least 1 ms, never 0 nor
   without limit. Past it, the `await` raises `ActorTimeoutException` (`call timed out after
   30000 ms (the remote default); chain: ...`), and the late reply is dropped. A handling that
   runs under a deadline inherited from its chain of callers takes no default: that deadline
   bounds its waits, longer than the default or shorter (rule 2). The default is the delay
   its message carries: the actor called on the other node handles it under that deadline, and
   a wait of its own that the deadline ends raises `ActorTimeoutException` with
   `inherited()` true (`call timed out after <n> ms: a deadline inherited from <caller> (within
   30000 ms); chain: ...`). `all_responses` and `first_response` without a time limit take no
   default: their wait has no limit, futures of another node's actors included. Under the
   debugger no limit applies. When the link to that node is lost, a call waiting for its reply
   through it raises `ActorUnreachableException` at once: whether it was handled is not known,
   and it is not sent again; the reference stays valid, and its next call goes by the link open
   then to the same node. *(tested by `modules/net.link/reconnect`)*
   A reference made by `net.link.remote_raising<I, E>` raises `E`, a class that derives from
   `ActorUnreachableException`, wherever it would raise `ActorUnreachableException`: no link to
   the actor's node, the link lost while the call waits, the node answering that the actor is not
   there. The system makes `E` without its `init`, sets `message`, `target` and `detail`, and
   `handled` when `E` has a field of that name of an enum type: `1` nothing of the call was
   handled, `2` the message left and may have been handled. The first class given for an identity
   and epoch stays; a later one is ignored. *(tested by `modules/net.link/unreachable_class`)*
   A reference a `net.link.Holder` marked (`hold`) holds its call where it would raise so before
   anything of it was handled -- no link to the actor's node, or the node answering that the actor
   is not there and naming no node this one is linked to: the message is kept as written, in the
   order the calls were made, those without a reply too, and the `await` goes on waiting, its time
   limit or its cancellation taking its message back. The holder is told once per identity held
   (`held`), and every later call to its identity, through any reference, is held behind the
   others until
   `net.link.deliver` sends them to the actor's new place, at its epoch there --
   `net.link.deliver_local` to an actor of this node bound to the identity, which a link cannot
   reach --, or `net.link.fail` fails them (`ActorUnreachableException`, whose `detail` says when
   the actor's factory failed or no node accepts it, or `StaleReferenceException`). The bytes held
   for one node are bounded as a link's queue is, or by `net.link.set_held_limit`: past the bound
   the call raises
   `LinkSaturatedException`, whatever its form. A call that left when its link is lost is not
   held. The calls held for a holder that stops raise `ActorUnreachableException`, nothing of
   them handled, and another holder may mark its references.
   *(tested by `modules/net.link/held_calls`, `modules/net.link/held_local`,
   `modules/net.link/held_full`)*

## 11.9 Actor references

1. An actor reference identifies one actor. A variable of type `Actor` holds any actor
   reference. `x is C` is true when the actor was spawned as `C`; `cast<C>(x)` gives the
   same reference typed `C`, and raises `TypeCastException` for an actor of another
   class. `cast<I>(x)`, `I` an actor interface (11.10), gives the same reference typed `I`
   when the actor's class implements `I`, as `lang.actor.find<I>` checks it (rule 6), and
   raises `TypeCastException` otherwise; a value of a class that implements `I` converts to
   `I` without a cast. The exception's message names the actor's class and `C` or `I`.
   A reference to an actor of another node, whose class this node does not know, is cast to
   any actor class or interface unchecked: its node refuses a method the actor does not have
   when it is called, as for a reference `net.link.remote` made.
   *(tested by `vmlang/293_actor_type_tests`, `regression/actor_values__cast_to_an_actor_interface`,
   `modules/net.link/remote_sender`)*
2. An actor reference may itself be sent in a message without `mov` or `clone`: it
   carries no mutable state.
3. Two actor classes may name each other in the types of their handlers. *(tested by
   `vmlang/324_methods_name_each_other`)*
4. **A reference has no order and no density.** Two references compare with `==` and `!=`:
   equal when they designate the same actor, and `nil` equals `nil`; nothing else is defined:
   a reference is not an index, a later actor's reference is not greater than an earlier
   one's, and references are not numbered without gaps. A program that needs an order keeps
   it itself. **A reference is opaque**: it is made by
   `spawn`, `self()`, `sender()` or the functions of `lang.actor`, never from a number,
   and never converted to one -- `cast<uint64>(a)` and `cast<Actor>(42)` are `KQC-E230`;
   a `future` alike (11.4). *(the form of a reference is an implementation matter, `doc/vm/dev`
   of the virtual machine; the conversions refused by
   `regression/lc6_opaque__an_actor_reference_converted_to_an_integer`,
   `regression/lc6_opaque__a_future_converted_to_an_integer`; the comparisons by
   `regression/nil__a_value_of_every_reference`, `regression/nil__an_actor_never_assigned`)*
4 bis. **A reference to an actor of another node.** A reference is held in 64 bits, and its
   bit 63 is reserved for a reference to an actor of another node (a proxy): the references
   of a process's own actors never set it. A process that has made 2^63 - 1 actors makes
   no more: the next `spawn` fails as when the memory is exhausted (a fault of the virtual
   machine, not the `ActorException` of 11.8 rule 3 when the addresses run short). The reservation keeps
   the form of a reference the same when remote actors come: a binary written now reads
   one as it is. *(the virtual machine, `KQVM_ACTOR_REMOTE_BIT`; since the format `f7`)*
5. **Listing the actors.** `lang.actor.list()` gives the actors alive, `main` aside and
   neither stopped nor asked to stop, in the order of their creation, typed `Actor`
   (`cast<C>` gives back the class, rule 1). It is a snapshot: an actor may stop, or
   another start, as soon as it is returned. Who may list the actors is not restricted
   in this version. *(tested by `vm/actor_list`: before any spawn, after spawns, after a
   stop from outside and a stop of its own)*
6. **Finding an actor under its contract.** `lang.actor.find<I>(name)`, `I` an actor
   interface (`<I is actor interface>`, 15.9 rule 6), gives the actor registered under
   `name` (`lang.actor.register`) typed `I`: its messages are those of `I` (15.7 rule 4).
   A name no actor has, or an actor stopped, raises `ActorException`; an actor whose class
   does not implement `I` raises `TypeCastException`, naming its class and `I`.
   `lang.actor.has(name)` is true when an actor alive is registered under `name`.
   *(tested by `vmlang/383_actor_find`,
   `regression/lc6_find__an_actor_interface_of_a_static_library`,
   `regression/lc6_find__an_actor_interface_of_a_dynamic_library`)*

## 11.10 Actor interfaces

1. Actor interfaces -- the contract of an actor class, its portable messages, a call
   through one -- are defined in chapter 15, 15.7.

## 11.11 Bounded mailboxes

1. By default an actor's mailbox has no bound. `[mailbox].limit` in a class's descriptor
   bounds, for each actor of that class, the messages of its handlers waiting in its
   mailbox: an integer from 1 to 2147483647. The lifecycle messages (the constructor,
   `onStart`, `onRestart`, `onStop`) never count and are never refused. Nor does the reply of a
   reply call (11.3 rule 7), which the caller asked for and could not ask for again. A value out of
   range, and a `[mailbox].when_full` other than the three of rule 2, make `spawn` raise
   `ActorException`, naming the file, the line and the key. *(tested by
   `vm/descriptor_wrong_13_mailbox_limit`, `vm/descriptor_wrong_14_mailbox_when_full`;
   the lifecycle messages by `vm/mailbox_reject`, the reply of a reply call by
   `vm/replyto_bounded_mailbox`)*
2. `[mailbox].when_full` says what a message that finds the mailbox full meets:

   | `when_full` | `await` or `async` | a message sent without waiting |
   |---|---|---|
   | `"reject"` (default) | raises `MailboxFullException` where the call is made; the message is not sent | dropped and counted |
   | `"wait"` | waits for room, then is sent; past the time limit of the call (11.8 rule 2), raises `MailboxFullException` and the message is taken back | the same |
   | `"drop-oldest"` | sent: the oldest message of a handler waiting in the mailbox, whatever its handler (never a lifecycle message), is dropped, and its own caller, if it waits for a reply, receives `MailboxFullException` | sent the same way; a dropped one is lost silently |

   The message of a `MailboxFullException` names the class and the bound
   (`` `Ingest`: the mailbox is full (100) ``), or the time waited (`the mailbox is full:
   no room within 200 ms`). *(tested by `vm/mailbox_reject`, `vm/mailbox_wait`,
   `vm/mailbox_drop_oldest`: each with an `await`, an `async` and a message sent without
   waiting)*
3. A timer that fires into a full mailbox is dropped and counted (11.6 rule 5).
   *(tested by `vm/mailbox_timer_dropped`)*
4. Under `"wait"`, an actor never waits for room in its own mailbox: its call is refused
   as under `"reject"`. A wait for room is a wait of 11.3 rule 4: two actors that would
   wait for room in each other's mailbox are a cycle, refused with
   `ActorDeadlockException` (`deadlock: A -> B -> A`). An actor that waits for room
   gives its thread back, as at an `await`. *(tested by `vm/mailbox_wait`)*
5. `lang.actor.info_of(a).mailbox_size()` gives the messages waiting, those waiting for
   room included, and `dropped()` the messages the full mailbox dropped so far: those sent
   without waiting that it refused, those `"drop-oldest"` dropped, and the timers of
   rule 3. *(tested by `vm/mailbox_reject`, `vm/mailbox_drop_oldest`, `vm/mailbox_wait`)*
6. The bound and the policy never change what a program computes when the mailbox is
   never full. *(ten thousand actors with a bounded mailbox, spawned, called and stopped:
   `vm/actor_ten_thousand`)*
7. A call from another node (`net.link`, guide 141) that finds the mailbox full is refused as it
   arrives, whatever `when_full` says: its node never waits for room, and `"drop-oldest"` never
   drops a message of another node: when every message waiting came from another node, the new
   one is dropped and counted in their place, so that the mailbox never goes past its bound. A
   call that waits for its reply raises `MailboxFullException` on the caller's node, whose
   `retry_after_ms` advises how long to wait before calling again: the mean time the actor took to handle a message times the messages waiting, from 100 to 30000 ms,
   1000 ms while it handled none. A message sent without waiting is dropped and counted, and
   nothing comes back. The messages of another node the mailbox holds count under the bound as
   the others do. A `MailboxFullException` raised on the node itself has `retry_after_ms` 0.
   *(tested by `net.link/mailbox_full_remote`, `net.link/mailbox_full_bound`,
   `net.link/mailbox_full_oldest`)*

## 11.12 Watching an actor

1. `lang.actor.watch(w, t)` makes the actor `w`, of a class that implements the actor
   interface `lang.actor.Watcher`, watch the actor `t`, and returns a **mark** (`int64`,
   never reused). When `t` is **gone** -- the cases where a call to it would raise
   `ActorStoppedException` (11.6), and a failure its supervision does not restart (11.7) --
   `w.gone(event)` is called with a `lang.actor.Gone`: `actor` is `t`, `mark` the mark,
   `reason` `STOPPED` or `FAILED` (`lang.actor.GoneReason`), `detail` empty. A restart by the
   supervision is not a going. `GoneReason` has three more values: `LOST` (the place it ran on
   disappeared, with no takeover), which Koloq gives for an actor of another node (rule 6), and
   `DESTROYED` (the actor will never exist again) and `DETACHED` (it left the system that made it
   reachable), which the control plane of Actor Mesh gives, each with its own `detail`. A
   program that reads a reason provides for them, or has a default branch. *(tested by `vmlang/382_actor_watch`,
   `vm/actor_watch_failed`; the values by `vm/remote_actor_exceptions`)*
2. **Once, surely.** `gone` arrives once per watch, after every message `t` sent `w`, and
   whatever the bound of `w`'s mailbox (11.11): it is never refused nor dropped for room. In
   it, `sender()` is `nil`. *(tested by `vmlang/382_actor_watch`)*
3. An actor already gone, or a reference that never designated an actor of the program, is
   told at once, `STOPPED`. `watch(nil, t)` and `watch(w, nil)` raise `ActorException`. A
   watcher already stopped receives a mark and is told nothing; a watcher that stops is told
   nothing more. `main` may make other actors watch; it cannot watch, being of no class that
   implements `Watcher`. *(tested by `vmlang/382_actor_watch`, `vm/actor_watch_failed`)*
4. `lang.actor.unwatch(mark)` ends a watch: no `gone` of the mark runs after it, one already
   waiting in the watcher's mailbox included. It returns `true` when it ended the watch,
   `false` for a mark unknown, already told or already ended. Any actor that holds the mark
   may end the watch: the mark is the capability. *(tested by `vmlang/382_actor_watch`,
   `vm/actor_watch_failed`)*
5. A watcher's class may be in a library, static or dynamic. *(tested by
   `regression/lc6_watch__a_watcher_of_a_static_library`,
   `regression/lc6_watch__a_watcher_of_a_dynamic_library`)*
6. **An actor of another node** (a reference `net.link.remote` made) is watched on this node.
   A link cut alone tells nothing: the reference stays valid (11.8). The watch is told `LOST`
   when the actor's node is **declared lost** -- by `net.link.declare_lost(node, cause)`, or
   when its link was lost and no link to it opened again within `[membership] retired_after`
   (30 s by default, runtime-config.md section 3.2); `detail` is "node '<node>' lost: <cause>".
   A watch made after its node was declared lost is told at once, through any reference to the
   same identity at the same epoch. Koloq alone tells neither `STOPPED` nor `FAILED` for an
   actor of another node: its node knows it is gone and does not say so to the watching node,
   where a call through the reference raises the exception that node gives. *(tested by `net.link/node_lost`; the
   heartbeat and a silent peer by `test_link`)*

## 11.13 Signals

A signal is what an actor announces to whoever listens: the actor **emits** it, and every
actor **subscribed** to it receives it, in a method marked **`handles`**. The emitter does
not know its subscribers, and waits for none of them.

1. **Declaring a signal.** `signal name(params)`, a member of an actor class or of an actor
   interface (15.7), declares a signal: a signature, without a body or a result. Its name is
   one in its type and in the types it extends -- a method, another signal; its parameters
   have no default value and are not `var`; it takes no modifier. A signal in a class that is
   no actor class, and each of these, is `KQC-E336`. Its parameters are of portable types, as
   an actor interface's messages (15.7 rule 3, 10.7): another is `KQC-E324`. *(tested by `regression/signals__with_a_body`,
   `regression/signals__with_a_modifier`, `regression/signals__declared_twice`,
   `regression/signals__named_as_a_method`, `regression/signals__declared_again_by_a_class`,
   `regression/signals__a_parameter_with_a_default_value`,
   `regression/signals__a_parameter_that_is_not_portable`,
   `regression/signals__declared_in_a_class_that_is_no_actor`; a method of a subclass named as
   a signal its parent declares by `regression/signals__a_method_named_as_an_inherited_signal`)*
2. **Receiving a signal.** A method of an actor class receives signals when `handles
   Type.signal, ...` follows its parameters: `Type` an actor class or an actor interface
   that declares the signal. The method returns nothing and takes the signal's parameters;
   one method may receive several signals of the same parameters, and a class has one
   method per signal, those it inherits counted: a subclass redefines its parent's method
   rather than adding another. A method that receives in a class that is no actor class, a static
   one, one with a result or other parameters, two methods for one signal, a type that is no
   actor type or that declares no such signal: `KQC-E337`. A method that receives may also
   be called as any method. *(tested by `regression/signals__declared_and_received`,
   `regression/handles__a_method_with_a_result`, `regression/handles__other_parameters`,
   `regression/handles__two_methods_for_one_signal`, `regression/handles__an_unknown_signal`,
   `regression/handles__a_type_that_is_no_actor`,
   `regression/handles__without_the_type_of_the_signal`,
   `regression/handles__in_a_class_that_is_no_actor`, `regression/handles__two_methods_across_a_subclass`)*
3. **Emitting.** `emit name(args)`, in a method of an actor class, emits a signal that its
   class declares or inherits; `emit Type.name(args)` names it with its type, which the
   class holds -- required when two of its types declare a signal of that name. The
   arguments are those of the signal. Each subscriber receives its own copy: an argument of
   a reference type is written `clone` (or is a literal), and `mov` is refused, a value going
   to one actor only. `emit` outside an actor class or in one of its `static` methods, which
   run in no actor, and each of these, is `KQC-E339`.
   *(tested by `regression/signals__emitted_and_subscribed`,
   `regression/emit__outside_an_actor`, `regression/emit__an_unknown_signal`,
   `regression/emit__a_type_the_actor_does_not_hold`,
   `regression/emit__a_name_two_types_declare`,
   `regression/emit__the_wrong_number_of_arguments`,
   `regression/emit__a_reference_without_clone`, `regression/emit__a_moved_argument`,
   `regression/signals__emitted_from_a_static_method`)*
4. **Subscribing.** In a method of an actor class, `subscribe r.name` subscribes the actor
   that runs it to the signal `name` of the actor `r`; `subscribe Type.name from s` to the
   signal of the actor the program names `s`, `s` a string `"name:<name>"` (`lang.actor`'s
   names, 11.9): the actor that holds the name when the signal is emitted, now or later, one
   that takes it after the subscription included. `unsubscribe` takes the same forms and
   ends the subscription. The subscriber's class, or a class it extends, has a method that
   receives the signal (rule 2). `subscribe` outside an actor class, an operand that is no
   actor reference, a type without `from`, a signal its type does not declare, a subscriber
   with no method that receives it, a `from` that is no string, and a string written
   without the prefix `name:`, are `KQC-E340`; a string computed when the program runs with
   another prefix raises `ActorException` there (`subscribe: 'other:ticker' names no actor`):
   other prefixes are kept for later versions. *(tested by
   `regression/signals__emitted_and_subscribed`,
   `regression/signals__subscribed_by_name_before_the_spawn`,
   `regression/subscribe__outside_an_actor`, `regression/unsubscribe__outside_an_actor`,
   `regression/subscribe__an_operand_that_is_no_actor`,
   `regression/subscribe__a_type_without_from`, `regression/subscribe__an_unknown_signal`,
   `regression/subscribe__without_a_receiving_method`,
   `regression/subscribe__from_a_value_that_is_no_string`,
   `regression/subscribe__from_a_name_without_its_prefix`; at run time by
   `vm/signals_bounded_mailbox`)*
5. **What a program is guaranteed.** When `subscribe` returns, the subscription is in place.
   `emit` posts the signal at once, not at the end of the running message; it neither waits
   nor raises. A signal is a message like any other in the subscriber's mailbox (11.3): each
   subscriber in place receives a signal emitted once, and the signals of one emitter in the
   order they were emitted. An actor subscribed twice, or by a reference and by a name,
   receives it once. **A signal never waits**: a bounded mailbox (11.11) that is full under
   `"reject"` or `"wait"` does not receive it and counts it in `dropped()`; under
   `"drop-oldest"` it receives it and drops the oldest message. *(tested by
   `regression/signals__emitted_and_subscribed`,
   `regression/signals__subscribed_by_name_before_the_spawn`, `vm/signals_bounded_mailbox`)*
6. **The sender.** In the method that receives a signal, `self.sender()` is the actor that
   emitted it; it may be `nil` (11.9) for a signal that comes from outside the program.
   *(tested by `regression/signals__subscribed_by_name_before_the_spawn`)*
7. **How long a subscription lasts.** An actor's own subscriptions end when it stops or is
   restarted by its supervision. A subscription to an actor by its reference ends when that
   actor stops; one by a name stays, for the next actor that takes the name. *(tested by the
   C test `test_signal_subscriptions`, `vm/tests/test_actor.c`)*
8. **Across libraries.** A signal declared in a library is emitted and received there, and
   received by a program, through a `.kqs` as through a `.kqd`. *(tested by
   `regression/signals__emitted_from_a_library`,
   `regression/signals__emitted_from_a_dynamic_library`)*
9. **In the binary.** A signal is a method entry of its type with the modifier `signal`,
   without code or slot of the virtual table, ranked among its type's signals
   (`doc/format/rtti.md` section 5); the methods that receive are listed in the receivers
   table `RCVR` (`doc/format/rtti.md` section 9 bis, and the block `RCVR` of an object,
   `doc/format/kqo.md` 10.4). The instructions are `AEMIT`, `ASUB`, `ASUBFROM` and `AUNSUB`
   (`doc/format/opcodes.md`). Reflection reads them: `lang.rtti`'s `TypeInfo.signals()`,
   `MethodInfo.is_signal()` and `MethodInfo.handled_signals()` (guide 93.3). *(tested by
   `lang.rtti/signals`)*
10. **Debugging.** The debugger stops on an `emit` and in a method that receives; a step
    into an `emit` stops in the first method that receives the signal, on whichever
    subscriber runs it first; the current message and the mailbox name a signal
    (`SIGNAL (no reply)`, `signal TickerApi.ticked to Listener@count from Actor #2`).
    *(tested by the DAP sessions `test_dap_signals__*`, `tests/dap/sessions`)*

11. **A generic actor interface's signals.** A signal of a generic actor interface may use its
    type parameters (`signal changed(value : T)`), and each instance has its own:
    `Feed<int32>.changed` and `Feed<string>.changed` are two signals. `handles` names the
    instance with its arguments (`handles Feed<int32>.changed`), the one `subscribe` and
    `emit` resolve to; rules 1 to 4 apply to the substituted types (`KQC-E324`, `KQC-E337`,
    `KQC-E340`). An instance made by the program and by a library, a `.kqd` included, is one
    type, and its signal one signal. *(tested by `regression/signals__of_a_generic_actor_interface`,
    `regression/signals__of_a_generic_interface_of_a_dynamic_library`,
    `regression/signals__a_generic_signal_of_a_type_that_is_not_portable`,
    `regression/handles__a_generic_signal_with_other_parameters`,
    `regression/subscribe__a_generic_signal_without_a_receiving_method`,
    `regression/handles__an_unknown_signal_of_a_generic_type`)*

## 11.14 Limited actors

1. A **limited** actor has a **mask** of natives, given when it is created and never taken
   away (`kqvm.md` 7). `lang.actor.Mask.refusing(classes, refused, allowed)` makes one: the
   classes of `lang.actor.NativeClass` it refuses (`SERVICE`, `SYSTEM`, `PROCESS`; the natives
   that touch nothing outside the process are of none), the numbers of natives refused besides,
   and those allowed although their class is refused. A mask made by a limited actor refuses at
   least what that actor's own mask refuses. It raises `ActorException` when the VM cannot make
   it. *(tested by `lang.actor/limited`)*
2. `lang.actor.spawn_limited<T>(mask, spawner)` runs `spawner`; the first actor it creates is
   created under `mask` and under the calling actor's own mask. The mask is withdrawn when
   `spawner` returns or raises: no other creation is limited by it. A `Mask` not made by
   `refusing` raises `ActorException`. *(tested by `lang.actor/limited`)*
3. **Inherited.** Every actor a limited actor creates has at least its mask.
   *(tested by `lang.actor/limited`, `vm/limited_actor`)*
4. **What is refused** raises `CapabilityException`, whose message names it: a native of a
   class the mask refuses, or refused by its number; a runtime call of the actors'
   administration; under `PROCESS`, the writing of a module's global that is not a constant,
   and the reaching of a `var` struct or tuple of a module by its address (`kqvm.md` 7.2).
   *(tested by `lang.actor/limited`, `vm/limited_actor`, `vm/limited_program`)*
5. `lang.actor.limits()` gives the classes the calling actor's mask refuses, empty for an
   actor that has none; `is_limited()` whether that list is not empty. A mask that refuses
   natives by number only is not seen by them. *(tested by `lang.actor/limited`)*

## 11.15 Streams

1. **A stream's method.** A method of an actor class may return `stream<T>`; nothing else does:
   a function, a method of an ordinary class or a lambda returning one is refused
   (`KQC-E357`). Its `yield e` gives the value `e`, of type `T`, to the reader; the end of its
   body, or a `return` without a value, ends the stream (`return e` is refused, `KQC-E242`). A
   value given crosses the actor's boundary as a reply does (11.5). Unlike a generator's (7.6),
   a stream's `yield` may sit in a `try`: the method does not leave its frame, it waits in
   place, as an `await` does. `stream` names a type before `<` only; it is no keyword.
   *(tested by `regression/streams__read_with_for_await`, `…__a_stream_kept_and_discarded`,
   `…__a_stream_of_a_plain_function`, `…__returns_a_value`)*
2. **Opening.** Calling the method (`a.items(5)`) gives the stream at once, without waiting.
   Its arguments are evaluated and passed then, under the rules of a message (11.5); the
   method starts at the first read only: a stream never read costs nothing. A stream neither
   read nor kept is refused (`KQC-E263`); `_ = a.items(5)` opens it and cancels it, and the
   method never runs. `await` and `async` of the method are refused (`KQC-E297`), and so is
   a stream's method called on `self`, which would run at once: it is opened through a
   reference (`var me = self()`). *(tested by `regression/streams__never_read`,
   `…__awaited`, `…__opened_on_self`, `…__started_at_the_first_read`)*
3. **Reading.** `for await var v in s` reads the values in the order they were given, until
   the end (6.4 rule 6). An exception of the method reaches the reader at the read that
   follows the values given before it. `within ms` bounds each wait for a value: past it,
   `ActorTimeoutException`, and the stream can still be read. A stream is read once.
   *(tested by `regression/streams__read_with_for_await`, `…__within_a_negative_limit`)*
4. **Leaving early.** Leaving the loop before the end -- `break`, `return`, an exception,
   from a `try` nested in it as well -- cancels the stream: the values waiting are dropped,
   and the method's next `yield` raises `CancelledException`, which ends it unless it catches
   it. Canceling a stream that ended does nothing. *(tested by
   `regression/streams__read_with_for_await`)*
5. **Crossing.** A stream crosses no actor boundary, as a future does (11.5 rule 6): given to
   an actor, held by what crosses, or returned by a handler, it is refused (`KQC-E334`).
   *(tested by `regression/streams__given_to_an_actor`)*
6. **Credits.** At most `credits` values wait for the reader (16 by default); past them the
   method waits at its `yield` (`when_full = "wait"`), or the oldest value is dropped
   (`"drop-oldest"`). Both are keys of `[stream]` in the producing class's descriptor
   (`runtime-config.md`).
7. **While it reads**, an actor handles no other message, as during an `await` (11.3); its
   `onBeforeAwait()` runs before each wait for a value (11.6).
