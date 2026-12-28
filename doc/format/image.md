# An actor's image

The format in which the state of an actor is kept between two of its lives: what
`serialize.__image_capture<T>` writes and `serialize.__image_restore<T>` reads. Both are in the C VM
(`vm/src/native/serialize_natives.c`), beside the `serialize` stream
(`doc/format/serialize.md`), whose shapes and values it reuses.

An image is **a set of records**, each addressed by the hash of its bytes, and **a root**. A
reference from one record to another is the other's hash: a record that does not change,
with everything it reaches that does not change, keeps its hash from one image to the next. A
store that holds an image thus writes, for the next one, only its root and the records it
does not have yet; and each root is a whole image by its references.

All integers are little-endian; `str` is a `u32` byte length followed by the UTF-8 bytes;
`hash` is 16 bytes.

## 1. Hashes

A record's hash is BLAKE3 of its bytes, truncated to 16 bytes.

## 2. Records

```text
record := kind u8, flags u8, rank u32, content
```

Flag `0x01`: **frozen** -- the value was a frozen value (spec 10.6); it is written by its
content, and is frozen again when the image is read.

**The rank** tells apart two distinct objects of the same content -- two empty arrays, two
accounts with the same balance -- which would otherwise have the same hash and become one
when read. An object, an array or a map that is not frozen has the rank of its content among
the records finished before it in the walk: 0 for the first of a content, 1 for the next one,
and so on. The same state is walked in the same order, so it gives the same ranks, and the
same hashes. A type, a chunk, a long string and a frozen value change never and have no
identity: their rank is 0, and two equal ones are one record.

| kind | what | content |
|---|---|---|
| 1 | a type | as an entry of the stream's type table (`serialize.md` section 2), with its package (`str`, empty when unknown) after its name, and a tuple named too; a shape that names a type writes its canonical name (section 4) |
| 2 | an object | the hash of its dynamic class's type record, then its fields in the order of the type, each a value (section 4) |
| 3 | an array | the shape of its elements, its fixed size `u32` (0 for a dynamic array), its element count `u64`, its chunk count `u32`; then the elements when the chunk count is 0, or else the elements per chunk `u32` and one reference per chunk |
| 4 | a chunk of elements | its elements: as many as the array says, fewer in the last one |
| 5 | a map | its entry count `u64`, its chunk count `u32`; then the entries when the chunk count is 0, or else the entries per chunk `u32` and one reference per chunk of entries |
| 6 | a chunk of entries | its entries, in the map's order: the key's shape and the key, the value's shape and the value |
| 7 | a long string | a string of more than 64 bytes: `str` |
| 8 | a group | its member count `u32`, then each member: its kind `u8` (2, 3, 4, 5 or 6), its flags `u8`, the length `u32` of its content and its content |
| 9 | a stack | its frame count `u32`, then each frame, oldest first, then the wait (section 6) |

A long array or map is cut in chunks, so that changing one element rewrites only its chunk
and the array's record: 4096 bytes of elements of a primitive type (512 `int64`, 4096
`uint8`); 64 elements of a reference type (an object, an array, a map, a string); 256
elements of any other type (a struct, a tuple, a variant); 256 entries of a map. A
reference is written as the 16-byte hash of what it designates, so an object that changes
rewrites the chunk that holds its reference: small chunks keep that rewrite small. An array or a
map that fits in one chunk holds its elements itself. An element of a primitive type is
written as its bytes, at its width (`serialize.md` section 4). The count per chunk is written
in the array's record: a reader does not compute it, and a later writer may choose another.

**A group** is a strongly connected component of the graph -- a cycle and what holds to it,
found by Tarjan's algorithm as the walk goes. Its members cannot have a hash each (it would
depend on itself): they are written together, numbered 0, 1, 2... in the order the walk
entered them, and designate each other by that number. A record that is in no cycle is a
record of its own.

## 3. The bundle

`__image_capture<T>` gives the image as one byte array:

```text
count        u32     the number of records
records              each: hash, length u32, its bytes; the root is the last one
root         hash    the root's hash
```

`__image_new_bytes(old, latest)` gives what a store that holds `old` writes to hold `latest`
too: the size, in the bundle, of the records of `latest` that `old` has not.

## 4. Values

A value is written by its shape, as in the stream (`serialize.md` sections 3 and 4; a `#flags`
value as there), except
the shape of a type, which writes the type's canonical name (`str`) instead of an index, and
a reference:

| value | written as |
|---|---|
| `nil` | `u8` 0 |
| a string of up to 64 bytes | `u8` 1, then `str` |
| a longer string | `u8` 2, then the hash of its record (kind 7) |
| an object, an array, a map | `u8` 3, then the hash of its record |
| a member of the same group | `u8` 4, then its number `u32` in the group |
| a member of another group | `u8` 6, then the group's hash and the member's number `u32` |
| a reference to another actor | `u8` 5, then its identity (`str`) and its epoch (`u64`) |
| a function value | `u8` 7, then its function's compiled name (`str`) |

A struct or a tuple is written in place: its fields, its elements. A reference to another
actor has the shape 24, then its class's canonical name (`str`); a function value the shape 25,
then its signature (`str`): the name of the FUNCTION type the binary's `fsig` block gives the
member that holds it (`fnobj(int32)->int32`, `rtti.md` section 9 bis) -- a field, an array's
element, a tuple's --, empty for a value no member holds or a binary without the block. A reader
refuses a member whose signature here is another one (reason 6, its type changed); an empty one,
the image's or the member's, is not compared. `nil` is `u8` 0 for both.

An actor bound to its identity (`net.link.bind`) is written by it, an absolute URL, and its
epoch; a proxy, by the identity and the epoch of the actor it reaches. Read back, the identity
is the actor bound to it there, or else a proxy. An actor that has no
identity is named in its process, `local:<process>:<id>`, epoch 0: read in the same process,
the reference designates the same actor; read in another, it designates nothing there, and the
image is refused. The values of a link's frame are written the same way, but a reference to an
actor without identity has no writing there (`NoIdentityException`). A function value is written by the compiled name of its function, and read back as the
function of that name in the program that reads it; a name it has not refuses the image. A
function that captured values (a closure) has no writing: the capture refuses it, naming the type
and the field.

A pointer and a `future` have no writing: the capture refuses a state that holds one, naming
the type and the field, as `serialize` does. An object of an
exclusive class is refused too. The one exception is the actor whose image it is: in an
actor's heap, an object of an actor class is that actor itself -- another actor is reached by
its identity, never by an address --, and it is written as any object.

## 5. The root

```text
magic        u32     0x4B51494D ("MIQK" in memory)
version      u32     1
actor        str     the actor's identity, `local:<identity>:<id>` (section 4); empty for an object
epoch        u64     the epoch of the actor's instance: 1 at its birth, the next at each restart
                     in place (0 for an object)
package      str     the package of its class: the one the binary that defines it names
version      str     that package's version, the one that writes the image
digest       32 B    the SHA-256 of the binary that defines the class, always written
kind         u8      1 at rest, 2 in progress
class        hash    its class's type record
state        value   the object itself: `u8` 3 and its hash, or `u8` 6 and its group's
types        u32     then the hash of every type record of the image, in the order of the
                     hashes: a shape names a type, and a store keeps what a root reaches
sections     u32     then each section: name str, length u32, its content
```

The package and its version are those of the binary that defines the class -- the program, or
the library whose own type it is (its `COMPAT` section, `compat.md`) --, empty when it names
none. `digest` is the SHA-256 of that binary's file, computed at the first image that needs it
from the file read again; zeros when it cannot be known: a binary loaded from memory, a file
changed since it was loaded, a VM built without OpenSSL.

A reader skips a section it does not know, by its length. The capture of an object writes no
section; the capture of an actor (section 7) writes two, and that of an actor in progress a
third, `stack` (section 6):

```text
mailbox    count u32, then each message, oldest first:
             length u32       the bytes of the message after this field
             method str       its function's compiled name (`Class@method_s<key>`)
             kind u8          1 a call, 2 a call waited for (`await`), 3 `async`
             sender           `u8` 0 for none, or `u8` 5, its identity (str) and its epoch (u64)
             correlation u64  0 for a call
             caller           kind u8 (1 actor, 2 program, 3 client, 4 operator, 5 runtime),
                              then package, signer, level, namespace, node, actor, principal,
                              user (str each)
             deadline u64     absolute, milliseconds since the epoch; 0 for none
             call str         the call's id; empty for none
             context          cancelled u8 (0 or 1), values u8 (8 at most), then each: key
                              str, value str (256 bytes at most each)
             trace            traceparent str, tracestate str
             arguments u32    then each: shape, value (section 4)
             first arrival u64  absolute, milliseconds since the epoch; 0 when not noted
timers     count u32, then each timer:
             name str         the name given to `scheduleTimer` and the others
             periodic u8      0 or 1
             interval u64     milliseconds
             deadline u64     absolute, milliseconds since the epoch
```

A timer's firing waiting in the mailbox is written as a call of `onTimer` with the timer's name
as its argument, its caller the runtime. The runtime's own messages are not written: a stop, a collection, an
activation (`onActivate`, which the actor made again receives anew). Another lifecycle message
waiting -- its construction, `onStart`, `onRestart` -- means the actor is not at rest: the
capture is refused, to be tried again.

A reader reads a message within its length: a message shorter than its fields is truncated, and
the fields after those it knows are skipped, so that a later version may add fields at the end
of a message. A caller's kind out of 1 to 5, a context with more than 8 values, another value of
`cancelled`, or a key or value longer than 256 bytes is refused (reason 2). A message whose
deadline has passed when it is read is dropped, as one already expired when it arrived.

The image holds no caller, deadline, call id or trace of a message yet: it writes the caller by
the message's sender -- the program, another actor, or the runtime for a message without one --
with every text empty, and those other fields empty or 0. A caller a call from another node came
with (frames.md) is not written: the message read again has its sender's. It writes the message's call context
(kqvm.md section 11): its values, and `cancelled` when its call was cancelled; read again, a
message keeps them, and a call a future waits for in this process can still be cancelled. It notes the first
arrival of every message: a timer's firing, its deadline; any other, when it was made, on the
program's clock (the deterministic mode's, under it). A message read
from an image keeps the fields it was read with, its first arrival among them, and a later
capture writes them back unchanged.

## 6. The stack

An image in progress (`kind` 2) holds the frames of an actor parked on an `await` of one reply.
Its root's section `stack` holds the value `u8` 3 and the hash of the stack record (kind 9):

```text
frames       u32     then each frame, oldest first (a message's own root frame is not written):
  package    str     empty: the image is read on the binary that wrote it (`digest`)
  function   str     its function's compiled name
  word       u32     the word it is at: where it goes on when the call it made returns; for the
                     last frame, the first word of its call wait
  base       u32     where the frame starts, in slots from the bottom of the actor's stack (an
                     offset, not an address)
  return     u32     the slot of this frame the call it made returns into (0 for the last frame)
  size       u32     its slot count, then each slot:
                       u8 0  empty, or a reference no longer live
                       u8 1  a number: its tag u32, its 8 bytes
                       u8 2  a live value: the slot's tag u32, then its shape and its value
                             (section 4)
                       u8 3  a slot of the composite a slot before it begins
wait opcode  u8      the call wait it is parked in (`acallw`, `acallww`)
reply slot   u32     the slot the reply goes to
correlation  u64     the reply it waits for
owes         u8      1 when its message owes its caller a reply, then:
  caller     str     the caller's number in its process (section 4)
  correlation u64    the reply's
```

An actor reference a frame holds untyped is written by the shape of its actor's class (`24`),
then the reference. The capture refuses, naming it, what an image in progress does not hold: a
wait on several replies (`awaitAll`, `awaitAny`), a wait on a future, a wait inside a `finally`,
a wait inside a lifecycle hook (`onBeforeMessage`, `onAfterMessage`, `onError`), and a frame that
holds an address inside an object or a `future`.

`__image_stack_report()` writes the stack record of its caller -- each frame of the actor, or of
the program, with every value the frame holds at that point, as the collector reads them: each
value's slot carries its type, so no map of the frame is needed. A slot that holds a reference
without a precise type (the actor itself, a map) is written by the type of the object it
designates. A string of the program's pool is written by its bytes. The report says how many
frames and values were written, the size of the record and of the records it reaches, and each
value it could not write, with why: an actor reference held without its class and a `future`
have no writing in this report (a function value is written as in a field, section 4).

## 7. A whole actor

`__image_capture_actor<T>(actor)` writes the image of an actor at rest: its state -- in its heap,
an object of an actor class is the actor itself --, its mailbox and its timers. The VM holds the
actor between two messages while it reads it: no worker runs it, and the mail that comes
meanwhile waits in its mailbox. An actor that runs, waits in a message (an `await`), restarts or
stops is not at rest: the capture is refused, and the caller tries again. A worker runs an
actor's messages one after the other while it has mail: an actor is at rest with mail when it
waits for a worker.

`__image_capture_waiting<T>(actor)` writes the image in progress of an actor parked on an
`await` of one reply, its reply not come yet: its state, its mailbox, its timers and its frames
(section 6). The VM holds it as it holds one at rest; a reply that comes meanwhile is kept and
resumes it when the capture ends. An actor at rest, running, or whose reply has come is not in
progress: the capture is refused, and the caller tries again.

A message's sender is written as a reference to another actor is: its identity and its epoch,
or `local:<identity>:<id>` -- the process's identity, a number drawn once per process, and the
sender's id there -- and epoch 0 when it has no identity.

`__image_spawn<T>(bundle, probe)` makes an actor of class `T` from such an image: its state is
filled before anything runs it -- no `init`, no `onStart`; a field the image does not give takes
its initializer, as a nested object's does (section 8) --, then its messages are posted again,
oldest first, and its timers armed again, each due when it was due: one whose deadline went by
fires once, at once, and a periodic one keeps its grid, its deadline plus whole periods.
*(tested by `vm/timer_grid`)* Its first message is
`onActivate` (`Actor`'s, which does nothing, or its class's own), posted before the messages
that waited: the `transient` fields of its state are given again by their initializers when
that message has its frame, then it runs. *(tested by `serialize/image_activate`)* A message read again in the process that captured it keeps its kind, its
sender and the reply its caller waits for, which the new actor now owes; read in another
process, it keeps its kind, but its sender names nothing there: the reply it owes is abandoned
-- computed, and given to no one.
*(tested by `serialize/image_actor` and `serialize/image_sender`)*

An image in progress is made again by `__image_spawn` too, **on the binary that wrote it only**:
its `digest` must be the SHA-256 of the binary loaded, or the image is refused. Its state is made as
an image at rest's, then its frames, in the same reading -- an object the state and a frame both
reach is one object again --, in the new actor's heap, where this process puts it: an image holds
no address, so its heap is relocated whatever the sizes of this process's regions
(`--dynlib-size`, `--frozen-size`). Each frame's function is found by its compiled name, and a
frame of a function the binary does not have, or of another size, refuses the image. The frames
are laid where they were in the stack, under the message's root, and the actor's first message
resumes them: no hook runs -- no `onActivate`, `onBeforeMessage`, `onAfterMessage`, nor
`onBeforeAwait` for the wait --, the `transient` fields are given again by their initializers,
and the call wait runs again: the call is sent anew, to the actor its frame names (in another
process, an actor bound there to the same identity), and the handler goes on when its reply
comes. Read again in the process that captured it, the message owes its caller the reply the
image says, if the caller still waits for it; in another process, the reply is given to no one,
as a message's is. Then the messages that waited, and the timers. *(tested by
`serialize/image_in_progress_resume`, `serialize/image_in_progress_node`)*

The capture stress (`kqvm_capstress`) makes every actor again from its image at each step it can:
after each message, from its image at rest, and each time it parks on a call wait, from its
image in progress -- its state and its frames dropped, then made again in place, the actor
still waiting for its own reply, which resumes it past its wait. A wait the image does not hold
(on a future, on several replies) is counted as refused.

`image_checkpoint(actor, bundle) -> bool` (native `0x160B`, class `process`) gives the VM the image
the runtime keeps of an actor -- such an image, or one of its state alone; the VM keeps a copy,
and an empty one forgets it. A restart in place (the actor's supervision) then makes its state
again from it over its fresh instance, as `__image_spawn` does, in its own heap: its mailbox, its
id and its timers are its own, not the image's (a restart cancels its timers, and gives it an
epoch of its own). Then `onRestart(reason)`, then `onActivate`: neither `init` nor `onStart`,
which only a birth runs; its `transient` fields are given again by the
first of them. An image that cannot be read is written on standard error, and the actor starts
again from its constructor, as without one. `false` for no actor, or out of memory; the image is
read at the restart, not here. *(tested by `vm/actor_restart_from_image`)*

## 7 bis. Partial images

A record is named by the hash of its content: a record that did not change since the image a
store holds keeps its hash, and the store has it already. The VM tracks no change -- a capture is
whole --; what a store needs of it is said by two functions on its bundle:

- `__image_hashes(bundle) -> array<uint8>` (native `0x160D`): the hashes of its records, 16 bytes
  each, in its order, its root aside -- what a store keeps of the actor;
- `__image_without(bundle, known) -> array<uint8>` (native `0x160E`): the **partial image**, a
  bundle of the records whose hashes `known` does not hold, in the bundle's order, and its root,
  always. It is what a store that holds `known` writes to keep the image too: a change of an
  integer field writes the state's record and the root, a change of an element of a large
  array its chunk, the array's record, what holds it and the root.

Each root is still a whole image by its references: a reader is given the root and every record
it reaches, the store's and the partial image's, never a chain of differences. Bytes that are no
bundle, or a `known` whose length is no multiple of 16, are refused (`SerializeException`).
*(tested by `serialize/image_partial`)*

What a root reaches is walked by its references, as a reading reads them but making nothing: the
type of its class and the types it lists, its state, the values of its sections (the messages of
`mailbox`, the frames of `stack`), and from each record what its values name -- an object's type
and fields, an array's elements and a map's entries with their chunks, a long string.

- `__image_reached(bundle) -> array<uint8>` (native `0x1610`): the hashes of the records its root
  reaches, its root aside -- what a store keeps for this image. A record that no root a store
  keeps reaches any more can be removed.
- `__image_merge(stored, partial) -> array<uint8>` (native `0x160F`): the whole image a reader is
  given -- the root of `partial`, and of both bundles the records it reaches, `stored`'s first (a
  record names only records sealed before it), then the root. A root that reaches a record
  neither bundle holds is refused, naming its hash: an image missing a record is never read.

*(tested by `serialize/image_merge`)*

## 8. Reading

`__image_restore<T>(bundle, probe)` makes the state again. The type records are read as the
stream's type table, and matched with this program's types **by name**, as a stream's are
(`serialize.md` section 6): a field the image has and the class here has not is dropped, a
field the class here has and the image has not takes the value its declaration gives it, a
field whose type changed refuses the image. Each object, array and map is made once per record
-- and per member, in a group --: its shell first, then its content, so that a cycle closes and
two references to one value stay one; two records of the same content (twins) stay two values.
A record marked frozen is frozen again once made; a frozen group is frozen whole, from the
member a reference enters it by. The `transient` fields' initializers run once everything is
made. `__image_restore` reads an image at rest only; an image in progress is an actor's, made
again by `__image_spawn` (section 7).

A type is named by its name alone. Two versions of one module, loaded together, keep each their
own types under one name: an image that would hold both versions' types is refused at the
capture, and a reader in a process where a name is such a type of two loads refuses the image
rather than choose between them.

The root is read before the state. An image of another package than the class it is read as is
refused, and one written by a later version of that package (SemVer precedence) -- both when
the binary and the image name them; an earlier version, a pre-release of this one, or an image
that names no package is read. The actor's identity is for who resumes it to check; the epoch
is not checked, and `digest` is checked for an image in progress only.

## 9. Limits

Neither walk recurses from one object to the next. The capture discovers the graph with a
queue, finds its components with Tarjan's algorithm without recursion, then writes each
component once all it reaches is sealed; the reading makes each object, array and map as a
shell and fills it from a queue. A list of any length, a cycle of any size, are written and
read in a bounded C stack. What recurses is a value written in place -- a struct in a struct
--, as deep as its types nest (1024 levels at most), and a frozen record, made whole before it
is frozen again. Nothing is allocated on the VM's heap while the capture walks the graph, and
the collections wait while the reading makes it: no collection moves it under either.
