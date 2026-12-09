# 14. Calls

## 14.1 The convention

Every call instruction names a destination slot `d` and an argument count `n`:

1. the caller writes the arguments into `d+1`, `d+2`, … beforehand (a composite argument
   takes its tag and payload slots, and the next argument follows them);
2. the call starts the callee with its frame at slot `d+1` of the caller's: its parameters
   are the arguments, in place;
3. the callee's other slots are cleared;
4. the callee's `ret s` writes its result into `d` (a composite: `d` and the slots after it).

The slots of the caller above `d` are the callee's during the call: a value the caller needs
afterwards must be in a slot below `d` ([3.5](03-frames-and-slots.md#35-calls-and-windows)).
A common layout keeps the live values in parameters and locals, and makes calls at
temporaries above them.

| Instruction | Calls | Operation |
|---|---|---|
| `callk d, f, n` | the function `f` of this unit or an `.extern … fn` | `CALLK` |
| `calln d, native, n` | a native function of the VM | `CALLN` + an extension word |
| `callr d, s, n` | the function whose reference is in slot `s` | `CALLR` |
| `callm d, Class.method, n` | a virtual method, dispatched on the class of the object in `d+1` | `CALLM` |
| `callb d, Class.method, n` | the method `Class@method` itself, without dispatch | `CALLB` |

`n` is a count from 0 to 255. Only `calln` keeps it in its code (the extension word); the
others take it from the callee, and `n` serves the assembler (the frame, and the check of a
call to a function of this unit). A listing of `kqdis` writes the callee's parameter count
where it knows the callee: a function of the unit, a function or a method of a library
beside the listed one; for `callr`, whose callee is only known when the program runs, it
writes 0.

## 14.2 `callk`

```kqa
        mov   r2, x
        mov   r3, 10
        callk r1, power, 2          ; r1 = power(x, 10)
```

For a function of the same unit the assembler checks the argument count (`KQA-E223`:
"`twice` takes 1 argument, the call says 2"), and `d` takes the function's result type. It
does not check the arguments' types. For an external function nothing is checked and the
result is untyped ([7.4](07-slot-types.md#74-results-the-assembler-cannot-type)).

A method can be called directly by its function name: `callk d, Animal@who, 1`, with the
object in `d+1`.

## 14.3 `calln`

```kqa
.extern native io_println fn
...
        mov   r1, "text"
        calln r0, io_println, 1
```

The native must be declared `.extern native … fn` (`KQA-E208`). The instruction takes two
words: `CALLN` with the native's number, then an extension word with the argument count,
since the VM reads exactly the `n` arguments the caller placed. The result is untyped.
[Chapter 20](20-native-functions-and-system-calls.md) lists the natives.

## 14.4 `callr`: a function value

`mov d, f` loads a reference to the function `f` (`LOADFN`); `callr d, s, n` calls the
function whose reference is in `s`:

```kqa
        mov   r4, fib               ; a reference to fib
        mov   (int64) r6, 10
        callr r5, r4, 1             ; r5 = fib(10), untyped
        mov   r3, (int64) r5
```

A null reference throws `koloq_null_pointer_exception`. A reference may come from another
module (a dynamic library): it is called in its own module.

## 14.5 `callm`: a virtual call

```kqa
        mov   r3, d                 ; the object: self, in d+1
        callm r2, Animal.speak, 1
```

`Class.method` names a virtual method of `Class` (a type of `.type` or an `.extern …
type`; `KQA-E216` otherwise). The linker writes the method's slot in the class's table of
virtual methods into the instruction; the link fails when the method is not virtual. At run
time the VM takes the table of the object's own class, so a `Dog` in an `Animal` slot runs
`Dog@speak`. A null `self` throws `koloq_null_pointer_exception`. The result is untyped.

## 14.6 `callb`: a base method

```kqa
        mov   (Animal) r18, a
        callb r17, Animal.speak, 1  ; Animal@speak, whatever the object's class
```

`callb d, Class.method, n` calls `Class@method` directly: the call a derived class makes to
the implementation of its parent.

## 14.7 An example

```kqa
; calls.kqa: callk, callr, callm and callb
.export main
.extern native io_println fn

.type
    Animal : class { public virtual @speak : fn(ptr) -> string }
    Dog    : class extends Animal { public virtual @speak : fn(ptr) -> string }

.text
    .fn Animal@speak(self : Animal) -> string
    .text
        mov   r1, "..."
        ret   r1
    .end

    .fn Dog@speak(self : Dog) -> string
    .text
        mov   r1, "woof"
        ret   r1
    .end

    .fn say(s : string)
    .text
        mov   r2, s
        calln r1, io_println, 1
        ret
    .end

    .fn twice(f : ptr, s : string)        ; calls the function f two times
    .text
        mov   r3, s
        callr r2, f, 1
        mov   r3, s
        callr r2, f, 1
        ret
    .end

    .fn main()
    .local
        a : Animal
    .text
        newobj a, Dog                     ; a Dog in an Animal slot
        mov   r2, a
        callm r1, Animal.speak, 1         ; dispatched: Dog@speak
        mov   r4, (string) r1
        callk r3, say, 1
        mov   r2, a
        callb r1, Animal.speak, 1         ; not dispatched: Animal@speak
        mov   r4, r1
        callk r3, say, 1
        mov   r6, say                     ; a function reference
        mov   r7, "twice"
        callk r5, twice, 2
        mov   (int64) r8, 0
        halt  r8
    .end
```

```text
woof
...
twice
twice
```
