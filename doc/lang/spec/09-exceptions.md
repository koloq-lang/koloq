# 9. Exceptions

**Status: audited (2026-10-30).** Rules marked *untested* have no test program yet.

This chapter defines how an error is signalled and handled: exception classes, `throw`,
`try` with its `catch`, `else` and `finally` blocks, `rethrow`, the cause of an
exception, and what happens to one nobody catches. Exceptions in actors are defined in
chapter 11.

Error tests named `core/…` are in `tests/lang/core/programs/`; run-time tests named
`vmlang/…` are in `tests/vm/lang/programs/`.

## 9.1 Exception classes

1. An exception is an instance of `Exception` or of a class that extends it. `Exception`
   is declared in the implicit module `root` and has the fields `type : uint32` (a runtime
   type tag), `message : string`,
   `cause : pointer<Exception>`, `error_code : uint32` and a stack trace, and the methods
   `what()`, `code()`, `root_cause()` and `to_string()` (`"Type: message"`, the type as
   the program names it; the type alone when the message is empty).
2. The language raises these standard exceptions itself:

   | Exception | Raised when |
   |---|---|
   | `OutOfBoundException` | an index or a slice outside an array or a string; a negative shift count (5.3) |
   | `DivisionByZeroException` | a division or a remainder by zero, integer or float (5.3, 5.4) |
   | `NullPointerException` | a use of a null reference, through `nil` or a function value holding none (3.9, 8.8) |
   | `KeyNotFoundException` | `m[k]` with a key the map does not hold (3.7) |
   | `TypeCastException` | a `cast` that cannot be made (3.14) |
   | `CloneException` | a `clone` that reaches an object of an exclusive class (8.15, 10.2 rule 5) |
   | `FrozenException` | a freeze of a value that holds an actor, an actor reference, a function value or an object of an exclusive class; or that the frozen region has no room for (`kqvm --frozen-size`); a call to another node whose frozen value finds no room there, in the region or in its share for other nodes (`kqvm --frozen-remote-share`) |
   | `CapabilityException` | a limited actor (its mask, `lang.actor`; a program run with `kqvm --limit`) calls a native its mask refuses, or writes, or reaches by its address, a global of a module that is not a constant (`kqvm.md` §7) |
   | `MovedValueException` | a read of a value moved by `mov` (11.5) |
   | `ActorException` | a message that cannot be delivered or answered (chapter 11) |
   | `MailboxFullException` | a message a bounded mailbox refuses or drops (11.11); it extends `ActorException` |
   | `ActorStoppedException` | a message whose actor is stopped, or stops before it answers (11.6 rules 3 and 6); it extends `ActorException` |
   | `CancelledException` | the `await` of a call its future cancelled (`lang.actor.cancel`), or the next `await` of the call that was cancelled (`kqvm.md` §11); it extends `ActorException` |
   | `ArrivalRefusedException` | a call the node's arrival policy refuses (`lang.actor.refuse_arrivals`, `kqvm.md` §12); it extends `ActorException` |
   | `ActorTimeoutException` | a wait on actors past its time limit (11.8 rule 2, `all_responses` and `first_response` with a timeout); it extends `ActorException` |
   | `ActorDeadlockException` | a wait that would close a cycle of waits (11.3 rule 4); it extends `ActorException` |

   Each carries a `message` saying what happened. *(tested by
   `vmlang/269_standard_exception_messages`, `native_fixes__standard_exception_messages_2`;
   `FrozenException` by `vmlang/389_frozen_values` and `vm/frozen_region_full`;
   `CapabilityException` by `vm/limited_actor` and `vm/limited_program`;
   the subclasses of `ActorException` by `vm/mailbox_reject`, `vm/mailbox_wait`,
   `vm/mailbox_drop_oldest`, `vm/actor_stop` and `vmlang/381_actor_typed_exceptions`)*
   A `catch (e : ActorException)` takes each of its subclasses. A program linked with a
   standard library older than the virtual machine, which lacks a subclass, receives an
   `ActorException` with the same message.
3. **The system's cause.** An exception of the standard library raised because a call to
   the operating system failed -- a file, a directory, a socket, a TLS session, a process --
   ends its `message` with the cause: `: <text> (<NAME>)`, where `<NAME>` is the error's
   POSIX name (`ENOENT`, `ECONNREFUSED`, …) and `<text>` the virtual machine's own text for
   it, the same on every system; an error without a name is written `system error <n>`. A
   failure that is not the system's (a closed socket, a refused TLS certificate) has no
   cause. *(tested by `vm/os_error_causes`, `io/closed_file`, `fs/private`)*
4. **The errors of a remote path.** A call on an actor reached through a remote path (a
   system that manages actors outside the process: another node, a bus) that fails on that
   path raises a `RemoteActorException`, an `ActorException` with `target` (the actor called,
   as the system names it; empty when unknown) and `detail` (what the system adds; empty for
   nothing). Its classes say what failed:

   | class | what failed |
   |---|---|
   | `ActorUnreachableException` | nothing reached the actor: its node or the link is gone; whether the call was handled is not known |
   | `StaleReferenceException` | the actor the reference named no longer exists |
   | `DetachedReferenceException` | the reference no longer reaches the actor, which left the system that made it reachable |
   | `MessageTooLargeException` | the message, `size` bytes, was over the bound of its path, `limit` bytes: not sent |
   | `LinkSaturatedException` | the link's queue of messages to send is full, or the calls held for the actor's node are at their bound (`net.link.Holder`): not sent |
   | `NoIdentityException` | an argument holds a reference to an actor without an identity, which does not leave its node: not sent |
   | `UnknownMessageException` | the actor does not know the method called, `method`: nothing handled |
   | `RemoteFailureException` | the handler raised an exception of a class not known here: `class_name`, `remote_message` |

   They are classes of `root`, so that every program can receive them. A program that runs
   in one process never sees them; the virtual machine and such a system raise them, and the
   system may extend them. *(tested by `vm/remote_actor_exceptions`)*

## 9.2 `throw`

1. `throw e` raises the exception `e`, whose class extends `Exception`; any other value is
   a compile-time error (`Exception must inherit from the exception root class`).
   *(tested by `core/basic_exceptions_errors`, `vmlang/18_exceptions`,
   `native_fixes__throw_of_a_non_exception`)*
2. The statements after it do not run: the innermost handler that accepts the exception
   runs next (9.3), in this function or in one of its callers, whose frames are left.
3. `throw e from c` records the exception `c` as the cause of `e`. A `throw` inside a
   `catch` without `from` records the exception being handled as the cause.
   *(tested by `vmlang/20_exception_cause`)*

## 9.3 `try`

1. A `try` block may be followed by `catch` blocks, then an `else` block, then a
   `finally` block; at least one of them is required (`KQC-E108`).
2. **`catch (e : C)`** accepts an exception whose class is `C` or extends it; `e` is
   bound to it in the block, by reference. `catch` without a type accepts any
   exception. The clauses are tried in their order, and the first that accepts runs; a
   clause whose type an earlier clause already accepts is a compile-time error
   (`Exception already caught`) — a clause after one without a type, or one of a class
   whose base an earlier clause catches — and so is a second `catch` without a type.
   **`catch (e : A | B …)`** accepts an exception of any of the classes, or of a class that
   derives from one; `e` has the type of their nearest common base (`Exception` at worst),
   `is` telling the class apart. A class named twice in it, or with its base, is the same
   error (`Exception already caught`). *(tested by `small_syntax__catch_of_several_classes`,
   `small_syntax__a_class_caught_twice_in_one_clause`)*
   *(tested by `core/basic_exceptions`, `core/basic_exceptions_errors`,
   `vmlang/188_multi_catch_stale_entry`, `native_fixes__catch_shadowed_by_its_base`,
   `native_fixes__catch_after_an_untyped_one`)*
3. **`else`** runs when the `try` block ends without an exception. An exception raised in
   the `else` block is not caught by the clauses of the same `try`.
   *(tested by `vmlang/310_spec_exceptions`)*
4. **`finally`** runs whenever control leaves the `try` statement: at the end of the
   `try`, `catch` or `else` block; by `return`, `break` or `continue` from any of them;
   and when an exception leaves any of them. In that last case the exception goes on
   after the `finally`. *(tested by `vmlang/133_finally_after_catch`,
   `vmlang/142_finally_without_catch`, `vmlang/219_exception_nested_try_finally`,
   `vmlang/220_exception_jump_out_of_try`, `vmlang/310_spec_exceptions`,
   `vmlang/317_finally_after_catch`)*

5. An exception raised in a `finally` block replaces the one in flight, which is
   dropped. *(tested by `vmlang/310_spec_exceptions`)*
6. A `return` in the `try` block keeps its value while the `finally` runs. For an
   array, the value is the array itself, not a copy of it: a change the `finally` makes
   to it is seen by the caller. *(tested by
   `vmlang/310_spec_exceptions`, `native_fixes__array_returned_through_finally`)*
7. A `return`, `break` or `continue` that would leave a `finally` block is a
   compile-time error: it would drop the exception in flight, or the value a `return`
   of the `try` gives. A loop written inside the `finally` is left by its own `break`
   and `continue` as usual. *(tested by
   `native_fixes__return_in_finally`, `native_fixes__break_in_finally`,
   `native_fixes__continue_in_finally`, `native_fixes__loop_inside_finally`)*

8. **As a value.** `try e catch (x : C) d …` gives a value on the right of a declaration,
   of a `return` and of an assignment, and nowhere else (as a `match` does, 6.5 rule 8).
   After `try` comes an expression, `e`, which extends as far as it can; each clause is
   written as in the statement -- one class, several (`A | B`), or none -- and is followed
   by one expression or a `throw`, never a block; a clause may begin a new line.
   - `e` is evaluated; without an exception, its value is the `try`'s. An exception it
     raises is given to the clauses in their order (rule 2), and the first that accepts it
     gives the value, its expression evaluated with `x` bound to the exception. An
     exception no clause accepts goes on, and one raised by the expression of a clause is
     not taken by the clauses of the same `try`.
   - There is one clause at least, and neither `else` nor `finally`, which give no value
     (`KQC-E108`).
   - `e` and the expressions of the clauses have one type, the `try`'s, as the branches
     of a `match` used as a value (6.5 rule 8): a literal goes into the type of the others,
     literals of several widths give the widest, and two other types are refused
     (`KQC-E374`); a `throw` has none. The value then goes into its place as an assignment
     converts it.
   *(tested by `regression/try_value__a_configuration_read`, `regression/try_value__what_runs`,
   `regression/try_value__no_catch`, `regression/try_value__no_finally`,
   `regression/try_value__branches_of_two_types`)*

## 9.4 `rethrow`

1. `rethrow`, in a `catch` block, raises the exception being handled again, to the
   handlers outside this `try`. Anywhere else it is a compile-time error.
   *(tested by `core/basic_exceptions_errors`)*

## 9.5 An exception nobody catches

1. An exception that leaves `main` ends the program with exit status **1**. The virtual
   machine writes, on its error output, `Koloq VM: Uncaught exception`, the type and
   message of the exception, and its stack trace — with the function, the file and the
   line of each frame when the program has debug information, and the source line when
   that file can be read from the working directory (the debug information keeps its
   relative path, not its text) — followed by the trace of each cause under
   `Caused by:`. *(tested by
   `vmlang/123_uncaught_native_exception`, `vmlang/199_exception_stack_trace_access`)*
2. In an actor, an exception that leaves a handler follows 11.3 rule 5.
