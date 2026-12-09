# Lesson 15: Methods, Direct Calls and Virtual Calls

In lesson 14 the class `Player` was only data. Now you give a class behaviour: methods. In
KQA a method is an ordinary function with a special name, `Class@method`, whose first
parameter is the object, `self`. You will call methods in two ways: **directly**, with
`callk`, and **virtually**, with `callm`, which looks the method up in the object's class
at run time.

## What you will learn

- Declaring methods in a class: `public @m : fn(ptr, ...) -> T`, and `virtual` ones.
- Writing a method body: `.fn Class@m(self : Class, ...)`.
- Calling a method directly: `callk d, Class@m, n`.
- Calling a virtual method: `callm d, Class.m, n`.
- Typing the result of a virtual call.

## The idea

A method is declared twice:

1. In the class, in `.type`: its name prefixed with `@`, and its signature. The first
   parameter of the signature is the object itself, written `ptr`:

   ```kqa
   public @balance : fn(ptr) -> int64,
   public virtual @deposit : fn(ptr, int64),
   ```

2. In `.text`, as a function named `Class@method`. Its first parameter is the object,
   named `self` and typed by the class, so `[self.balance]` reaches the fields:

   ```kqa
   .fn Account@deposit(self : Account, amount : int64)
   ```

A method is called like any function (lesson 08): the arguments go in the slots right
after the destination, and **`self` is the first of them**.

```
   callk r1, Account@init, 2          callm r1, Account.deposit, 2
   ┌────┬──────┬────────┐             ┌────┬──────┬────────┐
   │ r1 │  r2  │   r3   │             │ r1 │  r2  │   r3   │
   │res │ self │ owner  │             │res │ self │ amount │
   └────┴──────┴────────┘             └────┴──────┴────────┘
   the function Account@init,         the slot of `deposit` in the class of
   fixed when you link                the object in r2, chosen at run time
```

- **`callk d, Class@method, n`** calls exactly that function. It is the fastest call and
  works for any method.
- **`callm d, Class.method, n`** (note the dot) calls a **virtual** method. Each class has a
  table of its virtual methods (its *vtable*); the linker turns `Class.method` into a
  position in that table, and at run time the VM takes the function at that position in
  the table of the object's own class. Lesson 16 shows why that matters: a subclass can put
  another function at the same position.

Only methods declared `virtual` have a place in the vtable, so `callm` accepts only those.

## Instructions of the day

| Form | Meaning |
|---|---|
| `public @m : fn(ptr, T1, ...) -> R` | in a class: a method `m` (`ptr` is `self`) |
| `public virtual @m : fn(ptr, ...)` | a virtual method: it gets a slot in the vtable |
| `.fn Class@m(self : Class, ...)` | the body of the method |
| `callk d, Class@m, n` | direct call; `self` in `d+1`, the other arguments after it |
| `callm d, Class.m, n` | virtual call of `m`, dispatched on the class of the object in `d+1` |

## The program

`account.kqa` is a bank account with an initialiser, a getter, and two virtual methods. A
helper function `show` prints the balance.

```kqa
; account.kqa -- a class with methods: direct calls and virtual calls
.export main
.extern native io_println fn

.type
    Account : class {
        private owner : string,
        private balance : int64,
        public @init : fn(ptr, string),
        public @balance : fn(ptr) -> int64,
        public virtual @deposit : fn(ptr, int64),
        public virtual @withdraw : fn(ptr, int64) -> bool
    }

.text
    ; init(self, owner): a plain method
    .fn Account@init(self : Account, owner : string)
    .text
        mov [self.owner], owner
        mov [self.balance], 0
        ret
    .end

    ; a getter
    .fn Account@balance(self : Account) -> int64
    .text
        mov r1, [self.balance]
        ret r1
    .end

    .fn Account@deposit(self : Account, amount : int64)
    .text
        mov r2, [self.balance]
        add r2, r2, amount
        mov [self.balance], r2
        ret
    .end

    ; withdraw refuses to go below zero
    .fn Account@withdraw(self : Account, amount : int64) -> bool
    .text
        mov r2, [self.balance]
        jlt r2, amount, refuse
        sub r2, r2, amount
        mov [self.balance], r2
        mov r3, true
        ret r3
    refuse:
        mov r3, false
        ret r3
    .end

    ; show(a): prints the balance
    .fn show(a : Account)
    .text
        mov r2, a
        callk r1, Account@balance, 1
        cast r1, string
        mov r4, r1
        calln r3, io_println, 1
        ret
    .end

    .fn main()
    .local
        acc : Account
    .text
        newobj acc, Account
        mov r2, acc                         ; self
        mov r3, "Ada"
        callk r1, Account@init, 2           ; a direct call

        mov r2, acc
        mov (int64) r3, 100
        callm r1, Account.deposit, 2        ; a virtual call
        mov r2, acc
        callk r1, show, 1                   ; 100

        mov r2, acc
        mov (int64) r3, 30
        callm r1, Account.withdraw, 2
        mov (bool) r5, (bool) r1            ; a virtual call's result: say its type
        cast r5, string
        calln r4, io_println, 1             ; true
        mov r2, acc
        callk r1, show, 1                   ; 70

        mov r2, acc
        mov (int64) r3, 500
        callm r1, Account.withdraw, 2
        mov (bool) r5, (bool) r1            ; a virtual call's result: say its type
        cast r5, string
        calln r4, io_println, 1             ; false
        mov r2, acc
        callk r1, show, 1                   ; 70
        mov (int32) r6, 0
        halt r6
    .end
```

Points to notice:

- Inside a method, `self` is parameter 0 and the other parameters follow: in
  `Account@withdraw`, `self` is slot 0, `amount` slot 1, and the temporaries start at
  `r2`.
- `Account@init` and `Account@balance` are not virtual: they are always called with
  `callk`.
- The count `n` of a call counts `self`: `callm r1, Account.deposit, 2` passes `self` and
  `amount`.
- **The result of `callm` is untyped.** The assembler cannot know which function the VM
  will pick, so the slot that receives the result has no type yet; the first read says it
  with a modifier: `mov (bool) r5, (bool) r1`. A `callk` of a method defined in the file is
  typed by its declared result: `show` reads the result of `Account@balance` directly.

## Build and run

```bash
kqa -s -o account.kqo account.kqa && kql account.kqo -o account.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm account.kqx
```

```text
100
true
70
false
70
```

## Look inside with `kqdis`

In the object file, a virtual call still names its method:

```bash
kqdis account.kqo -o account.kqa
```

```kqa
        mov r2, acc                                  ; 29: MOVE
        mov (int64) r3, 100                          ; 30: LOADK
        callm r1, Account.deposit, 0                 ; 31: CALLM
```

In the executable, the linker has replaced the name by the method's position in the
vtable:

```bash
kqdis account.kqx -o account_exe.kqa
```

```kqa
        mov r2, acc                                  ; 29: MOVE
        mov (int64) r3, 100                          ; 30: LOADK
        callm r1, slot0, 0                           ; 31: CALLM
        mov r2, acc                                  ; 32: MOVE
        callk r1, show, 1                            ; 33: CALLK
        mov r2, acc                                  ; 34: MOVE
        mov r3, 30                                   ; 35: LOADK
        callm r1, slot1, 0                           ; 36: CALLM
```

`deposit` is the class's first virtual method (`slot0`), `withdraw` the second (`slot1`).
The count of a `callm` is not stored in the instruction (the called function knows its own
parameters), so `kqdis` prints `0`; when you write the call, give the real count.

## Exercises

1. Add a method `transfer(self, to : Account, amount : int64) -> bool` that withdraws from
   `self` and deposits into `to`, calling the two virtual methods. Give Ada 50, transfer
   20 to Bob, and print both balances.
2. Add a getter `owner` that returns the owner's name, and print it.

<details>
<summary>Solutions</summary>

1. Declare `public @transfer : fn(ptr, ptr, int64) -> bool` in the class, then:

```kqa
    ; transfer(self, to, amount): withdraw here, deposit there
    .fn Account@transfer(self : Account, to : Account, amount : int64) -> bool
    .text
        mov r4, self
        mov r5, amount
        callm r3, Account.withdraw, 2
        jz (bool) r3, refused
        mov r4, to
        mov r5, amount
        callm r3, Account.deposit, 2
        mov r6, true
        ret r6
    refused:
        mov r6, false
        ret r6
    .end
```

and in `main`:

```kqa
    .fn main()
    .local
        ada : Account
        bob : Account
    .text
        newobj ada, Account
        mov r3, ada
        mov r4, "Ada"
        callk r2, Account@init, 2
        newobj bob, Account
        mov r3, bob
        mov r4, "Bob"
        callk r2, Account@init, 2
        mov r3, ada
        mov (int64) r4, 50
        callm r2, Account.deposit, 2
        mov r3, ada
        mov (Account) r4, bob
        mov (int64) r5, 20
        callk r2, Account@transfer, 3
        mov r3, ada
        callk r2, show, 1                   ; 30
        mov r3, bob
        callk r2, show, 1                   ; 20
        mov (int32) r6, 0
        halt r6
    .end
```

```text
30
20
```

`r4` held a string, then an `int64`; writing a reference into it needs the modifier
`(Account)`.

2. Declare `public @owner : fn(ptr) -> string`, and:

```kqa
    .fn Account@owner(self : Account) -> string
    .text
        mov r1, [self.owner]
        ret r1
    .end
```

```kqa
        mov r2, acc
        callk r1, Account@owner, 1
        mov r5, r1
        calln r4, io_println, 1             ; Ada
```

```text
Ada
```

</details>

## Pitfalls

- **`callm` on a method that is not virtual** assembles, but the link fails:

  ```text
  Linking status: Failure (1 errors)
    Error: nv: `Account.balance` is not a virtual method of a class of the link
  ```

  Declare the method `virtual`, or call it directly with `callk d, Account@balance, n`.
- **Mixing the two spellings**: `Class@method` is a function name (for `callk`);
  `Class.method` is a method of a class (for `callm`).
- **Reading a `callm` result without a type**: the assembler stops with
  ``error[KQA-E221]: `r1` is read before any write typed it``. Read it as `(T) r1`.
- **Forgetting `self`**: the first argument of every method call is the object, and the
  count includes it.
- **Keeping a value above the call's destination**: the slots from `d+1` on belong to the
  called method. Keep the values you need after the call in locals or in slots below `d`.

## Summary

- A method is a function `Class@method` whose parameter 0 is `self`.
- `callk d, Class@method, n` calls that function; `callm d, Class.method, n` calls the
  virtual method through the vtable of the object's class.
- The linker turns `Class.method` into a vtable slot; only `virtual` methods have one.
- A `callm` result is untyped until a modifier says its type.

Next, [lesson 16](16-inheritance-vtables.md) derives classes from others and lets `callm`
pick the right method.
