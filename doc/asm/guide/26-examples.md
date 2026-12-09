# 26. Complete Examples

Each program assembles, links and runs with the commands of
[1.2](01-introduction.md#12-a-first-program).

## 26.1 Sorting an array

An insertion sort of an `int64` array, then the sorted elements printed.

```kqa
; sort.kqa: insertion sort
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.type
    Ints : array<int64, 0>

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

    .fn sort(a : Ints)
    .local
        n : int64
        i : int64
        j : int64
        key : int64
        prev : int64
    .text
        len   n, a
        mov   i, 1
    outer:
        jge   i, n, done
        geti  key, a, i
        sub   j, i, 1
    inner:
        jlt   j, 0, place
        geti  prev, a, j
        jle   prev, key, place
        add   r8, j, 1
        seti  a, r8, prev                 ; a[j + 1] = a[j]
        sub   j, j, 1
        jmp   inner
    place:
        add   r8, j, 1
        seti  a, r8, key                  ; a[j + 1] = key
        add   i, i, 1
        jmp   outer
    done:
        ret
    .end

    .fn main()
    .local
        a : Ints
        i : int64
        n : int64
    .text
        mov   (int64) r5, 0
        newarr a, Ints, r5
        mov   (int64) r6, 31
        push  a, r6
        mov   r6, 4
        push  a, r6
        mov   r6, 15
        push  a, r6
        mov   r6, 9
        push  a, r6
        mov   r6, 26
        push  a, r6
        mov   r8, a
        callk r7, sort, 1
        len   n, a
        mov   i, 0
    print:
        jge   i, n, end
        geti  r11, a, i
        callk r10, show, 1
        add   i, i, 1
        jmp   print
    end:
        mov   (int64) r12, 0
        halt  r12
    .end
```

```text
4
9
15
26
31
```

## 26.2 Shapes: virtual dispatch over an array of objects

```kqa
; shapes.kqa: one array, three classes, one virtual call
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.type
    Shape  : class { protected size : int64, public virtual @area : fn(ptr) -> int64 }
    Square : class extends Shape { public virtual @area : fn(ptr) -> int64 }
    Tri    : class extends Shape { public virtual @area : fn(ptr) -> int64 }
    Rect   : class extends Shape { private width : int64, public virtual @area : fn(ptr) -> int64 }
    Shapes : array<Shape, 0>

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

    .fn Shape@area(self : Shape) -> int64
    .text
        mov   (int64) r1, 0
        ret   r1
    .end

    .fn Square@area(self : Square) -> int64
    .text
        mov   r1, [self.size]
        mul   r1, r1, r1
        ret   r1
    .end

    .fn Tri@area(self : Tri) -> int64
    .text
        mov   r1, [self.size]
        mul   r1, r1, r1
        div   r1, r1, 2
        ret   r1
    .end

    .fn Rect@area(self : Rect) -> int64
    .text
        mov   r1, [self.size]
        mov   r2, [self.width]
        mul   r1, r1, r2
        ret   r1
    .end

    .fn main()
    .local
        all : Shapes
        sq : Square
        tr : Tri
        re : Rect
        i : int64
        n : int64
        total : int64
    .text
        mov   (int64) r10, 0
        newarr all, Shapes, r10
        newobj sq, Square
        mov   (int64) r11, 3
        mov   [sq.size], r11
        push  all, sq
        newobj tr, Tri
        mov   r11, 4
        mov   [tr.size], r11
        push  all, tr
        newobj re, Rect
        mov   r11, 2
        mov   [re.size], r11
        mov   r11, 5
        mov   [re.width], r11
        push  all, re
        mov   total, 0
        len   n, all
        mov   i, 0
    loop:
        jge   i, n, done
        geti  r13, all, i                   ; a Shape
        callm r12, Shape.area, 1            ; each object's own area
        mov   r21, (int64) r12
        add   total, total, r21
        callk r20, show, 1
        add   i, i, 1
        jmp   loop
    done:
        mov   r21, total
        callk r20, show, 1
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
9
8
10
27
```

## 26.3 A linked list

```kqa
; list.kqa: a stack as a linked list of objects
.export main
.extern native io_println fn

.type
    forward Node : class
    Node : class { public value : string, public next : Node }

.text
    .fn push_front(head : Node, value : string) -> Node
    .local
        n : Node
    .text
        newobj n, Node
        mov   [n.value], value
        mov   [n.next], head
        ret   n
    .end

    .fn main()
    .local
        head : Node
        cur : Node
    .text
        mov   head, null
        mov   r3, head
        mov   r4, "first"
        callk r2, push_front, 2
        mov   head, r2
        mov   r3, head
        mov   r4, "second"
        callk r2, push_front, 2
        mov   head, r2
        mov   r3, head
        mov   r4, "third"
        callk r2, push_front, 2
        mov   head, r2
        mov   cur, head
    walk:
        jnil  cur, done
        mov   r6, [cur.value]
        calln r5, io_println, 1
        mov   cur, [cur.next]
        jmp   walk
    done:
        mov   (int64) r7, 0
        halt  r7
    .end
```

```text
third
second
first
```

## 26.4 An actor with a timer

The actor arms a one-shot timer when it starts; `onTimer` counts the firings. `main` polls
the actor until the timer has fired.

```kqa
; ticker.kqa: a timer delivered as a message
.export main
.extern native io_println fn
.extern native convert_to_radix fn
.extern koloq_actor type

.type
    Ticker : actor class extends koloq_actor {
        private count : int32,
        public virtual @onStart : fn(ptr),
        public virtual @onTimer : fn(ptr, string),
        public virtual @fired : fn(ptr) -> int32
    }

.text
    .fn say(s : string)
    .text
        mov   r2, s
        calln r1, io_println, 1
        ret
    .end

    .fn Ticker@onStart(self : Ticker)
    .text
        mov   r1, 0
        mov   [self.count], r1
        mov   r2, "tick"
        mov   r3, 0
        actor_schedule_once r2, r3        ; fires once, at once
        ret
    .end

    .fn Ticker@onTimer(self : Ticker, name : string)
    .text
        mov   r2, [self.count]
        add   r2, r2, 1
        mov   [self.count], r2
        mov   r4, " fired"
        str_cat r4, name, r4
        callk r3, say, 1
        ret
    .end

    .fn Ticker@fired(self : Ticker) -> int32
    .text
        mov   r1, [self.count]
        ret   r1
    .end

    .fn main()
    .local
        t : Ticker
        tries : int32
    .text
        actor_spawn t, Ticker, 0
        mov   tries, 0
    poll:
        jge   tries, 10000, give_up
        mov   (Ticker) r3, t
        actor_call_wait r3, Ticker.fired, 0
        add   tries, tries, 1
        jz    (int32) r3, poll
        mov   r5, "done"
        callk r4, say, 1
        mov   (int64) r6, 0
        halt  r6
    give_up:
        mov   (int64) r6, 1
        halt  r6
    .end
```

```text
tick fired
done
```
