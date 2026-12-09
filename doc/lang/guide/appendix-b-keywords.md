# Appendix B — Keywords

This appendix lists the keywords of Koloq, grouped by purpose. A reserved keyword
cannot be an identifier; a contextual one (marked "a keyword there only") is an ordinary
name everywhere else.

## B.1 Program & Module Structure

| Keyword | Purpose |
|---------|---------|
| `program` | Declare an executable program |
| `module` | Declare a reusable module |
| `import` | Import a module |
| `as` | After the path of an import: its alias, `import encoding.json as json` ([45.3](45-modules-imports.md#453-importing-a-module)); a keyword there only |
| `export` | Expose a symbol from a module |
| `required` | Combined with `export`: guarantee the symbol survives linker DCE/DTE |
| `global` | Reference a global symbol explicitly |

## B.2 Declarations & Bindings

| Keyword | Purpose |
|---------|---------|
| `var` | Mutable binding / mutable argument / mutating method suffix |
| `val` | Immutable binding |
| `const` | Compile-time constant |
| `static` | Class-level (static) member |

## B.3 Types & Type Definitions

| Keyword | Purpose |
|---------|---------|
| `struct` | Struct type |
| `enum` | Enum type |
| `class` | Class type |
| `typedef` | Distinct named type |
| `typealias` | Transparent type alias |
| `extension` | Add methods to a type |
| `operator` | Declare an operator overload |
| `fn` | Function / method / function type |

## B.4 Built-in Types

| Keyword | Purpose |
|---------|---------|
| `int8`, `int16`, `int32`, `int64` | Signed integers |
| `uint8`, `uint16`, `uint32`, `uint64` | Unsigned integers |
| `float32`, `float64` | Floating-point |
| `bool` | Boolean |
| `char` | Character |
| `string` | String (optionally `string<N>`) |
| `array` | Array type `array<T, N>` |
| `tuple` | Tuple type `tuple<...>` |
| `map` | Map type `map<K, V>` |
| `variant` | Tagged union `variant<...>` |
| `pointer` | Pointer type `pointer<T>` |
| `iterator` | Iterator type `iterator<T>` |

## B.5 Type Families

| Keyword | Purpose |
|---------|---------|
| `int` | Any integer type |
| `signed` | Signed integer types |
| `unsigned` | Unsigned integer types |
| `float` | Floating-point types |
| `numeric` | All numeric types |

## B.6 Control Flow

| Keyword | Purpose |
|---------|---------|
| `if`, `else` | Conditionals |
| `while` | While loop |
| `for`, `in` | For-in loop / membership operator |
| `match` | Pattern matching |
| `break` | Exit a loop |
| `continue` | Next loop iteration |
| `return` | Return from a function |
| `yield` | Produce a value from a generator |

## B.7 Object-Oriented

| Keyword | Purpose |
|---------|---------|
| `init` | Names a constructor |
| `self` | The current instance |
| `super` | Base-class access (`super<Base>` for a specific base) |
| `extends` | Inheritance |
| `virtual` | Virtual method |
| `override` | Overriding method |
| `private` | Private member |
| `protected` | Protected member |
| `new` | Allocate/construct a value of a type |
| `partial` | Before `class` (or `actor class`) at the top level: one piece of a class written in several files ([31.9](31-classes.md#319-a-class-in-several-files-partial-class)). A keyword there only, an ordinary name anywhere else |
| `exclusive` | Before `class` (or `partial class`) at the top level: a class whose objects are never copied, given by `mov` only ([31.11](31-classes.md#3111-objects-never-copied-exclusive-class)). A keyword there only, an ordinary name anywhere else |
| `abstract` | Before `class` (or `actor class`, `partial class`, `exclusive class`) at the top level: a class never created; before `fn` in a class's body: a method without a body that a subclass redefines ([33.9](33-inheritance.md#339-abstract-classes)). A keyword there only, an ordinary name anywhere else |
| `interface` | Before a name at the top level (or after `actor`): a contract of methods, without fields or bodies ([138.1](138-interfaces.md#1381-declaring-an-interface), [138.8](138-interfaces.md#1388-actor-interfaces)). A keyword there only, an ordinary name anywhere else |
| `implements` | After the name of a class (and its `extends` list), or of an extension (`extension<…> implements I`, for a struct, an enum or a base type): the interfaces it implements ([138.2](138-interfaces.md#1382-implementing-an-interface), [138.11](138-interfaces.md#13811-a-struct-an-enum-or-a-base-type-holds-an-interface)). A keyword there only, an ordinary name anywhere else |
| `transient` | Before `var` or `val` in a class body: an attribute left out of a copy and given again by its initializer ([31.10](31-classes.md#3110-attributes-left-out-of-a-copy-transient)). A keyword there only, an ordinary name anywhere else |

## B.8 Exceptions

| Keyword | Purpose |
|---------|---------|
| `try` | Guarded block, or a value with its `catch` clauses ([37.11 bis](37-exceptions.md#3711-bis-try-used-as-a-value)) |
| `catch` | Exception handler |
| `else` | No-exception block (in `try`) |
| `finally` | Always-run cleanup block |
| `throw` | Raise an exception |
| `from` | Record a cause when raising: `throw X from cause` (exception chaining) |
| `rethrow` | Re-raise the exception currently being handled (inside a `catch`) |
| `using` | At the start of a statement, before `(`: holds `Closeable` resources and closes them when the block is left ([37.12](37-exceptions.md#3712-closing-a-resource-with-using)); a keyword there only, an ordinary name anywhere else |

## B.9 Operators & Type Tests (keyword forms)

| Keyword | Purpose |
|---------|---------|
| `and`, `or`, `not` | Logical operators |
| `is` | Exact / runtime type test |
| `isfrom` | Derivation / hierarchy type test |
| `cast` | Explicit conversion `cast<T>(expr)` |

## B.10 Literals & Special Values

| Keyword | Purpose |
|---------|---------|
| `true`, `false` | Boolean literals |
| `nil` | The null reference: of a pointer, a function value, an object of a class or an interface, an actor ([31](31-classes.md), [40.8](40-messaging-sequencing.md#408-signals-emit-subscribe-and-handles)) |
| `_` | Discard placeholder (assignment and destructuring) |

## B.11 Concurrency (Actors)

| Keyword | Purpose |
|---------|---------|
| `actor` | Modifier before `class` (or `interface`) to declare an actor type or an actor interface; a keyword there only, an ordinary name anywhere else |
| `spawn` | Create an actor instance: `spawn<T>(...)` |
| `await` | Wait for the reply of a message, the end of a handler, or a future: `var x = await a.m()`, `await a.m()`, `var y = await f`, `await all_responses(fs)` |
| `async` | Send a message and keep the future of its reply: `var f = async a.m()` |
| `within` | Bound one `await` by a number of milliseconds: `var x = await a.m() within 500`, `var y = await f within 200`; past it, `ActorTimeoutException`. After `for await ... in s`, it bounds each wait for a value |
| `replyto` | Send a message and have its reply come back as a message to a method of this actor: `async a.m(x) replyto self.k`, `async a.m(x) within 500 replyto self.k`; `k` takes the `future<T>`, already resolved |
| `future` | The eventual result of an `async` call: `future<T>` |
| `stream` | The values an actor method gives one by one: `fn items() -> stream<int32>`, read with `for await var v in a.items()`. A type before `<` only, an ordinary name anywhere else ([41.7](41-futures.md#417-streams)) |
| `mov` | Transfer ownership of an argument (zero-copy) **into an actor message**, or a `return` value; the source becomes moved-from. Not valid in an ordinary call. |
| `clone` | Pass a fresh deep copy of an argument (any call); the source is preserved |
| `freeze` | Copy a value once into the frozen region of the process: `val t : frozen map<string, Route> = freeze build()`; every actor reads it in place ([139](139-frozen-values.md)) |
| `frozen` | The type of a frozen value, read-only: `frozen T`; it crosses between actors as itself ([139](139-frozen-values.md)) |
| `signal` | In an actor class or an actor interface, before a name: declare a signal, `signal changed(n : int32)` ([40.8](40-messaging-sequencing.md#408-signals-emit-subscribe-and-handles)) |
| `handles` | After the parameters of a method of an actor class: the signals it receives, `fn show(n : int32) handles CounterApi.changed var { ... }` |
| `emit` | At the start of a statement in an actor class: emit a signal to its subscribers, `emit changed(n)` |
| `subscribe`, `unsubscribe` | At the start of a statement in an actor class: listen to a signal of an actor, or stop, `subscribe c.changed`, `subscribe CounterApi.changed from "name:counter"` |

The five words of signals are keywords only where they begin their construct; elsewhere
they are ordinary names.

`await` and `async` start a statement, a `return` value, or the value of a declaration or
an assignment, never part of a larger expression. See [Messaging & Sequencing](40-messaging-sequencing.md).

> The `new` keyword constructs values of any type (primitives, composite types, structs,
> enums, functions, classes), e.g. `new int64(1)`, `new array<int64, 5>([...])`,
> `new MyClass(...)`. See [Appendix E](appendix-e-examples.md) for usage examples.
