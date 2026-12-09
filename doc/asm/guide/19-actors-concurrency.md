# 19. Actors and Concurrency

An actor is an object with a mailbox. Other code does not call its methods: it sends it
messages, which the actor handles one at a time, on the runtime's worker threads. An actor's
state is reached only through its own methods.

## 19.1 Declaring an actor class

```kqa
.extern koloq_actor type

.type
    Counter : actor class extends koloq_actor {
        private value : int32,
        public virtual @init : fn(ptr, int32),
        public virtual @onStart : fn(ptr),
        public virtual @increment : fn(ptr, int32),
        public virtual @get : fn(ptr) -> int32
    }
```

An actor class extends `koloq_actor` (or another actor class). The methods called by
message are `virtual`, implemented by `Class@method` functions like any method. The runtime
calls these methods when the class has them (all but `init` are virtual methods of
`koloq_actor`, which an actor class overrides):

| Hook | Runs |
|---|---|
| `@init` | when the actor is spawned, with the spawn's arguments (declare it `virtual`) |
| `@onStart : fn(ptr)` | when the actor starts |
| `@onStop : fn(ptr)` | as its last message, when the program ends or the actor is stopped |
| `@onTimer : fn(ptr, string)` | when one of its timers fires, with the timer's name |
| `@onError : fn(ptr, ptr)` | when a message fails |
| `@onRestart : fn(ptr, string)` | when its supervisor restarts it |
| `@onBeforeMessage : fn(ptr, string)`, `@onAfterMessage : fn(ptr, string, bool)` | around each message |

## 19.2 The instructions

| Instruction | Effect | Operation |
|---|---|---|
| `actor_spawn d, T, n` | starts an actor of class `T`; `d+1 … d+n` are the arguments of its `init`; `d` receives the reference | `ASPAWN` |
| `actor_spawn_pool d, T, n` | the same, on the worker pool whose name (a string) is in `d+1+n` | `ASPAWNP` |
| `actor_call a, T.m, n` | sends the message `m` with `a+1 … a+n` as arguments, to the actor in `a`; does not wait | `ACALL` |
| `actor_call_wait a, T.m, n` | sends it and waits: the reply lands in `a` | `ACALLW` |
| `actor_call_async a, T.m, n` | sends it: a future of the reply lands in `a` | `ACALLA` |
| `future_wait d, f` | waits for the future in `f`; its value lands in `d` | `FWAIT` |
| `actor_self d` | the running actor's own reference | `ASELF` |
| `actor_sender d` | the reference of the sender of the message being handled | `ASENDER` |
| `actor_schedule_timer name, every, first` | arms a periodic timer named by the string in `name`, firing every `every` ms until it is cancelled, the first time after `first` ms (the language's `scheduleTimer(name, interval)` passes the interval, `scheduleTimer(name, interval, initialDelay)` its delay) | `ATIMER` |
| `actor_schedule_once name, delay` | arms a timer that fires once, after `delay` ms | `AONCE` |
| `actor_cancel_timer name` | cancels a timer | `ACANCEL` |
| `actor_cancel_all_timers` | cancels all the actor's timers | `ACANCELALL` |
| `actor_has_timer d, name` | `true` when the timer is armed | `AHASTIMER` |

All operands but the type, the method and the count are slots. The method operand names a
method of a class (`Counter.increment`); the linker writes its slot in the class's table of
virtual methods into the function's constant table, and the VM dispatches the message on
the actor's class. A method that is not virtual is named by its function instead,
`Counter@reset`: the constant holds that function, and the VM calls it without dispatch (the
compiler binds a non-virtual method so). The reply of `actor_call_wait` and the value of `future_wait` are
untyped: read them with a modifier.

A reference to an actor of any class has the type `actor` (type 17, `root.Actor` in
Koloq): `fn notify(sig : int32, target : actor)`. A slot of an actor class's type holds a
reference to an actor of that class.

The actor reference slot `a` of an actor call is overwritten by the reply or the future:
copy the reference into `a` before each call, and keep it in a local.

The signals have their own instructions and their own clause of `.fn`: [19.6](#196-signals).

## 19.3 The main function and the end of the program

The entry function runs outside the worker pools. While it waits (`actor_call_wait`,
`future_wait`), the runtime handles messages. When the program halts, the runtime first runs
the messages still queued, then sends `onStop` to every live actor.

## 19.4 Supervision and configuration

An actor class may have a descriptor, a file named after the class in lowercase with the
extension `.actor` (`crasher.actor` for `Crasher`), in a directory `runtime/` next to the
executable:

```toml
[actor]
class = "Crasher"
name = "crasher"            # optional: registers the actor under this name

[supervision]
strategy = "one-for-one"
max_restarts = 3
within = "1min"

[restart]
policy = "always"
backoff = "none"
```

With a restart policy, a message that fails restarts the actor with a fresh instance
instead of ending the program. The registered names are those the administration system
calls query ([20.6](20-native-functions-and-system-calls.md#206-actor-administration)).

## 19.5 An example

```kqa
; actors.kqa: spawn with an argument, waited and asynchronous calls
.export main
.extern native io_println fn
.extern native convert_to_radix fn
.extern koloq_actor type

.type
    Acc : actor class extends koloq_actor {
        private total : int32,
        public virtual @init : fn(ptr, int32),
        public virtual @add : fn(ptr, int32) -> int32,
        public virtual @square : fn(ptr, int32) -> int32
    }

.text
    .fn show(n : int64)
    .text
        mov   r2, n
        mov   r3, 10
        calln r1, convert_to_radix, 2
        mov   r5, (string) r1
        calln r4, io_println, 1
        ret
    .end

    .fn Acc@init(self : Acc, start : int32)
    .text
        mov   [self.total], start
        ret
    .end

    .fn Acc@add(self : Acc, n : int32) -> int32
    .text
        mov   r2, [self.total]
        add   r2, r2, n
        mov   [self.total], r2
        ret   r2
    .end

    .fn Acc@square(self : Acc, n : int32) -> int32
    .text
        mul   r2, n, n
        ret   r2
    .end

    .fn main()
    .local
        a : Acc
        f : ptr
        g : ptr
    .text
        mov   r6, 5                         ; the argument of init
        actor_spawn r5, Acc, 1
        mov   a, r5
        mov   (Acc) r5, a
        mov   r6, 3
        actor_call r5, Acc.add, 1           ; 5 + 3, not waited for
        mov   (Acc) r5, a
        mov   r6, 4
        actor_call_wait r5, Acc.add, 1      ; 8 + 4
        mov   (int64) r11, (int32) r5
        callk r10, show, 1
        mov   (Acc) r5, a
        mov   r6, 6
        actor_call_async r5, Acc.square, 1
        mov   f, (ptr) r5
        mov   (Acc) r5, a
        mov   r6, 7
        actor_call_async r5, Acc.square, 1
        mov   g, (ptr) r5
        future_wait r12, g
        mov   (int64) r11, (int32) r12
        callk r10, show, 1                  ; 49
        future_wait r12, f
        mov   (int64) r11, (int32) r12
        callk r10, show, 1                  ; 36
        mov   (int64) r13, 0
        halt  r13
    .end
```

```text
12
49
36
```

Messages from one sender to one actor are handled in the order they were sent: the
`add` of 3 is handled before the waited `add` of 4.

## 19.6 Signals

A signal is a member of an actor class or an actor interface, declared in `.type` with the
modifier `signal` and the type of its parameters (`signal @trackChanged : fn(string)`): it
has no code and no slot of the virtual method table. Four instructions name a signal by the
type that declares it and its name, `Type.signal`, as an actor call names `Type.method`:

| Instruction | Effect | Operation |
|---|---|---|
| `actor_emit a, I.s, n` | the running actor emits the signal `s` with `a+1 … a+n` as arguments; `a` is not read | `AEMIT` |
| `actor_subscribe a, I.s` | the running actor listens to the signal `s` of the actor in `a` | `ASUB` |
| `actor_subscribe_from a, I.s` | the same, of the actor named by the string in `a`, there now or later | `ASUBFROM` |
| `actor_unsubscribe a, I.s` | the subscription ends (`a`: an actor reference or a name) | `AUNSUB` |

The type is one of this file or an `.extern … type`. A signal's rank among its type's
signals is the linker's: the object names the signal, and the linker writes the rank, or
refuses a signal the type does not declare (`KQL-E003`, [`kql`](../../tools/spec/kql.md)).

A method receives signals by the clause `handles` of its `.fn` line, after its result: the
signals, each by its type and its name. It is a method of a class of this file
(`.fn Class@method`), returns nothing and takes each signal's parameters; `handles` is a
name everywhere else.

```kqa
    .fn Display@show(self : Display, track : string) handles PlayerApi.trackChanged
    .text
        ret
    .end
```

The object lists these methods in its block `RCVR` ([`kqo.md`](../../format/kqo.md) §10.4),
which the linker gives to the VM: an emitted signal reaches, in each subscribed actor, the
method of its class that handles it.
