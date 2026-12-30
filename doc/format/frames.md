# The frames of a link between two nodes

The bytes two nodes exchange on a link: what `vm/src/core/frame.c` writes and reads
(`include/kqvm/frame.h`). Integers are little-endian; a `str` is a `u32` length, then
its UTF-8 bytes; a `hash` is 16 bytes.

## A link: two lanes

A link has two connections, two **lanes**: the **control** lane (1) carries the handshake, `ACK`,
`NOT-HERE`, `CANCEL`, `REFUSAL`, `CLOSE` and `HEARTBEAT`; the **data** lane (2) carries `MESSAGE`, `REPLY` and
`CHUNK`. Each connection opens with a **handshake**, in each direction:

| field | type | |
|---|---|---|
| magic | 4 bytes | `KQT1` |
| major, minor | `u16`, `u16` | the protocol's version, 1.0 |
| lane | `u8` | 1 control, 2 data |
| node | `str` | the identity of the node that writes it |
| max frame | `u32` | the longest frame it accepts |
| link | 16 bytes | the link's identifier: drawn by the node that accepts the control lane, presented again on the data lane |

## A frame

`length u32` (its kind and content, not these 4 bytes), `kind u8`, then its content. The
length is checked against the reader's maximum before anything else is read; a kind the reader
does not know is skipped by its length.

| kind | name | lane | content |
|---|---|---|---|
| 1 | `MESSAGE` | data | see below |
| 2 | `REPLY` | data | frame `u64`, correlation `u64`, call id `str` (the `MESSAGE`'s), outcome `u8` (0 a value, 1 an exception: its class `str` and text `str`), then the value's length `u32` and its bytes (a value of length 0: the method has no result) |
| 3 | `ACK` | control | the highest data frame delivered in order, `u64`; cumulative |
| 4 | `NOT-HERE` | control | frame `u64`, the node that has the actor `str` (empty when unknown) |
| 5 | `CANCEL` | control | the call id `str` |
| 6 | `REFUSAL` | control | frame `u64`, reason `u8` (1 the right, 2 expired, 3 mailbox full, 4 unknown method, 5 too large, 6 unreadable, 7 stale, 8 a frozen value without room), text `str`, retry_after_ms `u64` (reason 3; 0 for the others) |
| 7 | `CHUNK` | data | the whole frame's number `u64`, rank `u32`, last `u8`, on rank 0 the whole frame's kind `u8`, then at most 64 KiB of its content |
| 8 | `CLOSE` | control | nothing |
| 9 | `HEARTBEAT` | control | nothing: the writer is alive (see below) |

**`MESSAGE`**, in this order: frame `u64`; target URL `str`, its epoch `u64`; sender URL `str`
(empty without an identity), its epoch `u64`, its sequence `u64`; the method by three names --
the declaring type's canonical name `str`, the method's name `str`, its signature's hash (16
bytes); the call's kind `u8` (1 without a reply, 2 `await`, 3 `async`); correlation `u64` (0
exactly when there is no reply); the delay left in milliseconds `u64`, a duration; the wait
chain, `u16` then as many URLs; the caller (its kind `u8`, 1 to 5, then ten `str`: package,
application, signer, level, namespace, node, actor, principal, user, user namespace); the call id `str`, 32 lowercase
hexadecimal digits, never empty; the call context (cancelled `u8`, its values `u8`, 8 at most, each
a key and a value of 256 bytes at most); `traceparent`, `tracestate`; the call's age in
milliseconds `u64`; the arguments' count `u32` (32 at most), their bytes' length `u32` and their
bytes -- the records they reach (a count, then each record), then each argument's shape and value,
as an image writes them (image.md; `kqvm_frame_values_write` and `kqvm_frame_values_read`, in
`serialize_natives.c`, the image's own code).
A field a later minor version adds comes after them, and an older reader skips it.

**The delay, the call id and `CANCEL`.** An `await` writes as its delay its own limit (`within`,
else `call_wait_timeout`), and never more than what is left of the deadline its handling runs
under; an `async` writes what is left of that deadline; 0 is no delay. Every call writes its call
id: 128 bits drawn from the system's secure generator when its `MESSAGE` is written, as 32
lowercase hexadecimal digits -- a call without a reply too; a `MESSAGE` sent again after a
`NOT-HERE` keeps it, its `REPLY` writes it again. A `MESSAGE` whose call id is anything else is
refused with reason 6. Nodes of earlier builds wrote `<node>#<n>` (an empty id without a reply):
a node of this build refuses all their calls, though the link opens (the protocol stays 1.0), so
every node of a mesh is updated together. The node that receives the call counts its deadline from its arrival, on its own clock. When the
caller gives up (its delay ends, its future is cancelled), it sends a `CANCEL` of that call id:
the message is not run if it still waits, and its handling sees the cancellation at its next
`await` if it runs. A `CANCEL` that comes before its `MESSAGE` is kept 60 s, 1024 at most, and
that message does not run. A message whose deadline has passed before it runs is dropped and
counted (`kqvm_remote_expired_dropped`).

**The trace.** `traceparent` and `tracestate` are W3C Trace Context's, written empty for a call
outside any trace. A call sent while a trace is current -- the one its handling's message came
with, or the one the program took (`lang.actor.trace_begin`) -- writes that trace's id and flags
under a parent id drawn anew, and its `tracestate` as it is. A `traceparent` other than version 00
with a trace id and a parent id not all zeros is read as no trace, never refused; a `tracestate`
over 512 bytes or with a byte outside the printable ASCII is dropped.

**The call context.** A `MESSAGE` writes the values of the call context its sender's handling runs
under (`lang.actor.context_set`, guide 88.6), in their order, and whether that handling was
cancelled -- 0 always for a call without a reply, which nobody waits for. The handling on the
other node inherits the values, and the calls it makes carry them on; a key that is empty or a
value the context refuses makes the `MESSAGE` refused with reason 6, a node short of memory to
hold the values with reason 3 (`out of memory`). A call that comes cancelled is cancelled there as
by a `CANCEL`: it does not run while it waits, and a handling that already runs sees it at its next
`await`; a node that cannot keep its cancellation refuses it with reason 3, never runs it.

**The wait chain.** An `await` writes its wait chain, and an `async` writes none. The chain
holds, for each actor that waits on the sender, directly or through others, the chain its
message came with from another node, then that actor's key: its identity's URL, or its name in its
process, `local:<process>:<id>`, when it has none. An `await` whose target is in its chain is not
sent, and raises `ActorDeadlockException` naming the cycle. In that name, an actor without
identity shows by its class, or as an actor of another node; its process name never shows. A
local `await` whose target is in a chain come from another node is refused the same way.

**The sender.** A sender with an identity writes its URL and its epoch, and its messages to an
actor's identity keep a sequence of their own, whatever reference and epoch they go by. The
senders without identity write none, and share their node's sequence to that identity.

**The chain's names and the deadline's origin.** After its arguments, a `MESSAGE` writes the name
each key of its chain shows by -- its URL, or its class for an actor without identity -- and the
origin of its deadline: the actor whose own delay set it, and that delay. The sender is the origin
when its own delay set the delay it writes; otherwise it passes on the origin it inherited. An
`ActorTimeoutException` raised at an inherited deadline names that origin, and its chain of waits by
those names. A `MESSAGE` that ends right after its arguments, as an earlier minor version writes it,
has neither.

**The epoch of an incarnation, and NOT-HERE.** A `MESSAGE` whose target epoch is before the epoch
its identity's incarnation began at (`net.link.bind`'s `since`) is refused as stale (`REFUSAL`
reason 7); one past the epoch it is bound at is answered `NOT-HERE`. A call that waits for its reply
keeps its `MESSAGE`: when a `NOT-HERE` names a node and a link to it is open, its proxy goes by that
link and the `MESSAGE` is sent again, at most four times for one call; without such a link the call
raises `ActorUnreachableException`. A node names the node it was told the actor moved to
(`net.link.moved`), and sends the node empty when it was told nothing (guide chapter 141.3).

**A call held.** A reference a runtime marked (`net.link.Holder`, guide chapter 141.4) keeps its
`MESSAGE` where the call would raise `ActorUnreachableException` with nothing of it handled: no
link is open to the node, or a `NOT-HERE` names no node this one is linked to -- a call without a
reply too, whose `MESSAGE` the caller's node keeps while any reference is marked, until the peer
acknowledged its frame, the `NOT-HERE` that answers it being read before that `ACK`: one sent
through a reference nobody marked joins the calls held for its identity when there are some. No frame says it: the `MESSAGE` stays on
the caller's node. `net.link.deliver` writes it again as it was -- its call id, its sequence, its
caller, its chain -- but for its target epoch, the one given, and its delay, less by the time it
was held (1 ms at least for a call that had one), then sends it as a new frame of the link given.

**A frozen value without room.** The node that reads a `MESSAGE` freezes its frozen values again
(image.md), within its frozen region and the share of it that the values come from other nodes may
hold while they live (`kqvm --frozen-remote-share`). When one finds no room, the `MESSAGE` is refused
with reason 8, and nothing of it runs; the text says what lacked room -- the region or the share --,
on which node, for which actor, and the caller raises `FrozenException` with it. Reason 8 is a minor
version's addition: a reader of an earlier one refuses the `REFUSAL` as malformed, and its call
waits for its delay. A `REPLY` whose frozen value finds no room on the caller's node raises the same
there.

**A full mailbox.** A `MESSAGE` that finds its actor's mailbox at its bound (`[mailbox] limit`) is
refused as it arrives, whatever `when_full` says: the node never holds a link's reader to wait for
room, and never drops a message of the link to make room. A call that waits for its reply gets a
`REFUSAL` of reason 3 whose `retry_after_ms` advises how long to wait before calling again: the mean
time the actor took to handle a message times the messages waiting, from 100 ms to 30 s, and 1 s
while it handled none; its caller raises `MailboxFullException` with that delay. A call without a
reply is dropped and counted in the actor's `dropped()`, and nothing comes back. A `MESSAGE` the
mailbox holds counts under the bound as a local message does; under `"drop-oldest"`, a local
message that finds only messages of the link waiting is dropped and counted in their place. A
`MESSAGE` refused for want of memory on the actor's node gets reason 3 too, text `out of memory`,
with the delay advised without a measure, 1 s. `retry_after_ms` is a minor version's
addition: a reader of an earlier one does not read it, and a `REFUSAL` that ends after its text
gives 0.

**The caller.** A `MESSAGE` writes who sends it: the program (2) or the actor (1) by its URL when
it is bound, the package and the namespace the program gave (`net.link.identity`), this node; the
other strings empty -- `application` is empty while no application is deployed. The node that reads
it refuses a caller whose node is not the link's peer (reason 1), and one whose strings hold a
U+001F or a NUL (reason 6). It keeps the rest for `lang.actor.call_origin` as the sender declared
it -- its kind, package, application, namespace and actor, which it cannot check --, but its
`principal` is the user the link proved, never what the sender wrote: on a link over local sockets
the user of the system the peer runs as (its number on POSIX, its SID on Windows), empty under TLS,
where the certificate proves the node and no user.

**An exception.** A `REPLY` of outcome 1 holds the exception as a value when it has a writing:
its class and every field but its `cause` and its `stack_trace`, which are not written
(serialize.md section 2) and come back as none; the caller raises that object, its fields as the
actor's node gave them, and its stack trace the caller's own, from where it is raised.

**A failure without a writing.** An exception whose object has no writing (a field it holds
cannot be written) comes back by its class and its text. This program then raises that class when it has it and the class descends from
`Exception`, and `RemoteFailureException` otherwise.

A frame longer than 64 KiB on the data lane goes as `CHUNK`s, interleaved with the other
frames, so that a large message does not hold the small ones behind it.

**`HEARTBEAT` and a silent peer.** A node writes a `HEARTBEAT` on the control lane when it wrote
nothing there for `[membership] heartbeat` (1 s by default, runtime-config.md section 3.2), and the
link is lost when the peer wrote nothing on the control lane for `[membership] retired_after` (30 s
by default): its reason is "the peer is silent for 30 s". The data lane is not watched: a large
frame behind a slow reader is not a silence. `HEARTBEAT` is a minor version's addition: a reader of
an earlier one skips it as a kind it does not know, and never loses a link to silence.

*(the `HEARTBEAT` written on a quiet control lane, a peer that beats kept, a silent one lost: `test_link`)*

*(the delay, the call id and `CANCEL` tested by `test_vm_remote` and `net.link/remote_actor`; the wait chain and a cycle across two nodes by `net.link/remote_actor`)*

*(tested by `test_frames` (the C tests): every frame written and read back the same; values --
an integer, two strings, an array, two objects that name each other -- written in one heap and made
again in another, a record changed or the bytes cut short refused; a `MESSAGE` cut short at every length refused under ASan, a field added at its end skipped, the
values out of their range refused, a frame of 200 KiB cut in four `CHUNK`s and put back
together)*
