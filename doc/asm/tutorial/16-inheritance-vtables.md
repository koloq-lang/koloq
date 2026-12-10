# Lesson 16: Inheritance, Overriding and Polymorphism

A class can **extend** another: it inherits the parent's fields and methods, adds its own,
and may **override** a virtual method with its own implementation. In this lesson you build
a small family of shapes, keep them all in one array of `Shape`, and let `callm` run the
right `area` and `describe` for each. You will also call a parent's implementation with
`callb`, test an object's class with `isfrom` and `istype`, and convert a reference with
`cast`.

## What you will learn

- `class Child extends Parent`: inherited fields and methods.
- Overriding a virtual method, and how the vtable makes `callm` pick the override.
- `callb d, Parent.method, n`: call the parent's implementation, without dispatch.
- `isfrom d, Class` and `istype d, Class`: type tests, in place.
- `cast d, Class`: a checked conversion of a reference.

## The idea

```
 Shape   { name }                     vtable of Shape    slot0 area     → Shape@area
   │                                                     slot1 describe → Shape@describe
   ▼
 Rect    { name, w, h }               vtable of Rect     slot0 area     → Rect@area
   │       overrides area                                slot1 describe → Shape@describe
   ▼
 Square  { name, w, h }               vtable of Square   slot0 area     → Rect@area
           overrides describe                            slot1 describe → Square@describe
```

- A child class starts with its parent's fields, at the same offsets, and adds its own
  after them. So a `Square` *is* a `Rect` and *is* a `Shape`: code that reads `[s.name]`
  works on all three.
- Each class has a vtable. The child's vtable starts as a copy of the parent's: the virtual
  methods keep their slot numbers. A method the child declares again
  (`public virtual @area : ...` in `Rect`) and implements (`Rect@area`) replaces the
  function in that slot.
- `callm r8, Shape.area, 1` becomes "call slot 0 of the object's own vtable". With a
  `Square` in `r9`, slot 0 is `Rect@area`. The slot may be declared as a `Shape`: the VM
  looks at the object, not at the slot.
- A slot of a class type accepts any object of that class or of a class derived from it,
  so an array of `Shape` holds rectangles and squares.

## Instructions of the day

| Form | Meaning |
|---|---|
| `Child : class extends Parent { ... }` | in `.type`: a derived class |
| `public virtual @m : fn(ptr, ...) -> T` in the child | override `m` (implement `Child@m`) |
| `callm d, Parent.m, n` | virtual call: the object's class picks the function |
| `callb d, Parent.m, n` | call `Parent@m` itself, whatever the object's class |
| `isfrom d, Class` | `d` = (the object in `d` is a `Class` or derives from it), in place |
| `istype d, Class` | `d` = (the object in `d` is exactly a `Class`), in place |
| `cast d, Class` | check that the object in `d` is a `Class` (or derived); `d` becomes a `Class` |

`isfrom`, `istype` and `cast` work **in place**: they read the reference in `d` and replace
it (by a bool, or by the same reference with a new type). Copy the reference into a
temporary first when you still need it.

## The program

```kqa
; shapes.kqa -- inheritance, overriding, dispatch on the object's class
.export main
.extern native io_println fn

.type
    Shape : class {
        protected name : string,
        public virtual @area : fn(ptr) -> int64,
        public virtual @describe : fn(ptr) -> string
    }
    Rect : class extends Shape {
        private w : int64,
        private h : int64,
        public virtual @area : fn(ptr) -> int64
    }
    Square : class extends Rect {
        public virtual @describe : fn(ptr) -> string
    }
    Shapes : array<Shape, 0>

.text
    .fn Shape@area(self : Shape) -> int64
    .text
        mov (int64) r1, 0
        ret r1
    .end

    .fn Shape@describe(self : Shape) -> string
    .text
        mov r1, [self.name]
        ret r1
    .end

    .fn Rect@area(self : Rect) -> int64
    .text
        mov r1, [self.w]
        mov r2, [self.h]
        mul r1, r1, r2
        ret r1
    .end

    ; Square keeps Rect's area, and describes itself differently
    .fn Square@describe(self : Square) -> string
    .text
        mov r2, self
        callb r1, Shape.describe, 1          ; the base implementation
        mov r3, " (a square)"
        str_cat r1, r1, r3
        ret r1
    .end

    .fn main()
    .local
        all : Shapes
        s : Shape
        r : Rect
        q : Square
        i : int64
        n : int64
    .text
        newobj s, Shape
        mov [s.name], "point"
        newobj r, Rect
        mov [r.name], "rectangle"
        mov [r.w], 3
        mov [r.h], 4
        newobj q, Square
        mov [q.name], "square"
        mov [q.w], 5
        mov [q.h], 5

        mov (int64) r6, 0
        newarr all, Shapes, r6
        push all, s
        push all, r
        push all, q                          ; a Square is a Shape

        len n, all
        mov i, 0
    each:
        jge i, n, done
        geti r7, all, i                      ; r7 : Shape
        mov r9, r7
        callm r8, Shape.describe, 1
        mov (string) r11, (string) r8
        calln r10, io_println, 1
        mov r9, r7
        callm r8, Shape.area, 1
        mov (int64) r11, (int64) r8
        cast r11, string
        calln r10, io_println, 1
        add i, i, 1
        jmp each
    done:
        ; type tests on the Square, in place
        mov (Shape) r11, q
        isfrom r11, Rect                     ; a Rect, or derived from Rect?
        cast r11, string
        calln r10, io_println, 1             ; true
        mov (Shape) r11, q
        istype r11, Rect                     ; exactly a Rect?
        cast r11, string
        calln r10, io_println, 1             ; false
        ; down-cast: element 2 is a Square in a Shape slot; read it as a Rect
        mov i, 2
        geti r7, all, i
        cast r7, Rect
        mov (int64) r11, [r7.w]
        cast r11, string
        calln r10, io_println, 1             ; 5
        mov (int32) r12, 0
        halt r12
    .end
```

Points to notice:

- `Square` declares only `describe`; it inherits `Rect`'s `area` and the fields of both
  parents (`[q.w]`, `[q.name]`).
- The loop does not know which shape it holds: `geti r7, all, i` types `r7` as a `Shape`
  (the element type of `Shapes`), and the two `callm` find the right functions.
- `Square@describe` reuses the parent's text with `callb r1, Shape.describe, 1`: a call of
  `Shape@describe` itself. A `callm` there would find `Square@describe` again and never
  stop. The result of `callb` is typed by the method's declared result.
- `mov (Shape) r11, q` puts the square into a slot typed as a `Shape` (any reference type
  is accepted: the VM tags the slot with the object's own class). `isfrom` answers `true`,
  since a `Square` derives from `Rect`; `istype` answers `false`, since it is not exactly a
  `Rect`.
- `cast r7, Rect` checks the object and retypes `r7`, so that `[r7.w]` (a field of `Rect`)
  can be named.

## Build and run

```bash
kqa -q -o shapes.kqo shapes.kqa && kql shapes.kqo -o shapes.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm shapes.kqx
```

```text
point
0
rectangle
12
square (a square)
25
true
false
5
```

## Look inside with `kqdis`

Disassemble the executable to see what the linker did with the method names:

```bash
kqdis shapes.kqx -o shapes_exe.kqa
```

```kqa
    .fn Square@describe(self : Square) -> string
    .frame 4
    .text
        mov r2, self                                 ; 8: MOVE
        callb r1, Shape@describe, 1                  ; 9: CALLB
        mov r3, " (a square)"                        ; 10: LOADK
        str_cat r1, r1, r3                           ; 11: SCAT
        ret r1                                       ; 12: RET
    .end
```

and in `main`'s loop:

```kqa
        callm r8, slot1, 0                           ; 40: CALLM
        ...
        callm r8, slot0, 0                           ; 45: CALLM
```

`callb` names a function (`kqdis` prints it `Shape@describe`); `callm` names a vtable slot:
`area` is slot 0 and `describe` slot 1 in every class of the family.

## Exercises

1. Add a class `Triangle` derived from `Shape`, with `base` and `height`, whose area is
   `base * height / 2`. Put a triangle with base 6 and height 5 into the array.
2. After the loop, count how many shapes of the array are rectangles or derived from
   `Rect`, and print the count.

<details>
<summary>Solutions</summary>

1. In `.type`:

```kqa
    Triangle : class extends Shape {
        private base : int64,
        private height : int64,
        public virtual @area : fn(ptr) -> int64
    }
```

its method:

```kqa
    .fn Triangle@area(self : Triangle) -> int64
    .text
        mov r1, [self.base]
        mov r2, [self.height]
        mul r1, r1, r2
        div r1, r1, 2
        ret r1
    .end
```

and in `main`, after `push all, q`. A temporary typed by its first write can name fields,
so the triangle does not need a local:

```kqa
        newobj r15, Triangle                 ; a temporary typed Triangle
        mov [r15.name], "triangle"
        mov [r15.base], 6
        mov [r15.height], 5
        push all, r15
```

The loop now prints two more lines, `triangle` and `15`.

2. Replace everything from `done:` on with:

```kqa
    done:
        ; how many shapes are rectangles (or derived from Rect)?
        mov (int64) r13, 0
        mov i, 0
    count:
        jge i, n, counted
        geti r14, all, i
        isfrom r14, Rect
        jz r14, next
        add r13, r13, 1
    next:
        add i, i, 1
        jmp count
    counted:
        mov (int64) r11, r13
        cast r11, string
        calln r10, io_println, 1             ; 2
        mov (int32) r12, 0
        halt r12
    .end
```

After the six lines of the first loop, the program prints `2`: the rectangle and the
square.

</details>

## Pitfalls

- **A failed cast throws.** Casting the plain `Shape` (element 0) to `Rect` stops the
  program when nothing catches it:

  ```text
  kqvm: badcast.kqx: uncaught TypeCastException: class cast failed
  kqvm: fault at opcode 0xAC in main at word 51 (badcast.kqx)
  ```

  Test with `isfrom` first, or catch the exception (lessons 17 and 18).
- **Forgetting that the type tests work in place**: after `isfrom r11, Rect`, `r11` holds a
  bool, not the object.
- **Overriding without declaring**: the child must list the method again,
  `public virtual @area : ...`, and define `Child@area`, with the parent's signature
  (callers pass the arguments the parent's declaration describes).
- **`callm` from an override to its own method**: inside `Square@describe`, `callm` on
  `Shape.describe` dispatches to `Square@describe` again. Use `callb` for the parent's
  version.

## Summary

- `extends` gives the child the parent's fields (same offsets) and vtable (same slots).
- An override replaces the function in the vtable slot; `callm` dispatches on the
  object's class, whatever the type of the slot that holds it.
- `callb d, Parent.m, n` calls the parent's implementation directly.
- `isfrom`, `istype` and `cast` test and convert references in place; a failed `cast`
  throws a `TypeCastException`.

Next, [lesson 17](17-exceptions-try-throw.md) throws and catches exceptions.
