# Changelog

Each published build has a number `b<N>` and a GitHub release of the same name, which
carries its files and its full notes. The version follows SemVer: release candidates
`1.0.0-rc.N`, then `1.0.0`. **A new version is a new ABI**: files built for an earlier
version are refused and must be rebuilt; builds of the same version share their ABI.

## Unreleased

What the next published build brings, gathered here until it is cut.

- **A write the system refuses is said**: on a full disk, past a quota or past the file size
  limit, `io.file`'s `write`, `flush`, `sync` and `close` raise `IOException` naming the
  cause (`close` and `write_file` returned as if the bytes were there). The VM ignores
  `SIGXFSZ`, so a write past `ulimit -f` fails with `EFBIG` instead of killing the program.
  A program whose standard output, or a file it never closed, could not be written ends with a message and the status 1.
  `log.FileSink` says once on standard error that lines are lost, and the program goes on.

- **`net.link` delivers the calls held to an actor of the caller's own node, says why a call
  failed, and has one bound.** `net.link.deliver_local(url, actor, epoch)` sends the calls held
  for `url` to an actor of this node bound to it, in the order they were made, where `deliver`
  could not: a link to oneself is refused, so the calls of an actor made again on the node of its
  callers failed as unreachable, unhandled. Its references then go to the actor, and a full
  mailbox keeps the rest held, in order. `HeldFailure` has two more reasons, `FACTORY_FAILED` and
  `NO_NODE`, which raise as `UNREACHABLE` and say why in the exception's `detail`. The bytes held
  for a node are bounded by `net.link.set_held_limit(bytes)` (`held_limit()` reads it), the
  bound of a link's queue, 8 MiB, until a program sets it. The VM has three natives more
  (`0x1D16`-`0x1D18`): a program that uses them does not load on an earlier VM. Guide 141.4.

- **`koloq test` shows what a test had written when it runs past its timeout**: the ends of its
  standard error and standard output, as for any red test, then `kqvm run exceeded <s>s`, and
  the test's event carries them in `output`; before, the delay alone was reported.
  `process.Command.output_timeout` now throws `ProcessOutputTimeoutException`, a
  `ProcessTimeoutException` with the last 64 KiB of each stream the child wrote until
  it was killed (`stdout`, `stderr`), so a `catch` of either takes it.

- **A path of a package taken by git is found in its repository**: a git package with `subdir`
  whose `koloq.toml` declares `metrics = { path = "../compat/metrics" }` now builds, where koloq
  looked for `metrics` beside the package's copy in the store and failed with "path dependency not
  found". The path is taken in the package's repository, at its commit, and the lock records it as
  `git+<url>?rev=<commit>&subdir=compat/metrics&by=path`, with the version of its own manifest and
  its own checksum; a path inside the package's own `subdir` is recorded so too, where the lock
  named a directory of the store. A path that is absolute, leaves the repository, goes through
  a symbolic link or holds `&` or `?` is refused, status 1; so is one whose package came from its
  source mirror, when the store does not have it. Spec koloq 5.3 rule 5.

- **`sys` reads the machine's load and network traffic**: `sys.load_average()` gives the load
  over 1, 5 and 15 minutes (Linux, macOS; it throws `SysException` on Windows, which has
  none); `sys.cpu_times()` and `sys.cpu_usage(before, after)` give the CPU busy share between
  two readings on every system; `sys.net_counters_all()`, `net_interfaces()`,
  `net_counters(name)` and `net_total()` give each interface's bytes and packets received
  and sent, in one reading of the system's table, and their sum without the loopbacks. Three
  natives, `0x041C`–`0x041E`, which raise `SysException` with the system's reason. Guide
  chapter 100.

- **`net.link` holds the calls to an actor that cannot be reached, for a runtime that moves
  actors.** A reference a `net.link.Holder` marks (`holder.hold(reference)`) no longer throws
  `ActorUnreachableException` when nothing of its call was handled -- no link to the actor's
  node, or the node answering that the actor is not there and naming no node this one is linked
  to: the message is kept as written, in the order the calls were made, those without a reply
  too, and an `await` goes on waiting, to its time limit at most. The holder emits
  `held(url, epoch, node)` once per identity held; `net.link.deliver(url, link, epoch)` then
  sends the calls to the actor's new place and makes the reference go there, and
  `net.link.fail(url, reason)` fails them as unreachable or as a stale reference. The bytes held
  for one node are bounded as a link's queue is (8 MiB): past it the call throws
  `LinkSaturatedException`. The calls held for a holder that stops throw
  `ActorUnreachableException`. A call that left when its link is lost still throws at once, and
  the frames do not change. Guide 141.4.

  The messages of a sender to an actor of another node are now numbered by the actor's identity,
  no longer by the reference they go by: two references to one actor, at two epochs or after a
  `deliver`, share one sequence. The frames do not change, but a node of an earlier build numbers
  them otherwise, and may see the calls of two such references come late.

  The VM has five natives more (`link_hold` to `link_fail`, `0x1D11`-`0x1D15`): a program that
  uses them does not load on an earlier VM.

- **A program on a pseudo-terminal** (`process`): `Command.start_pty(cols, rows)` starts a
  program whose standard input, output and error are a terminal this program holds the other
  side of, which a full-screen program needs (it reads the terminal's size, switches it to raw
  mode, draws with escape sequences); pipes gave it none of that. The `Pty` it returns writes
  what is typed (`write`, `write_text`; byte 3 is Ctrl-C), changes the size (`resize`, which the
  program is told), and stops the program with its process group (`terminate`, `kill`,
  `close` to hang up). `Pty.output()` gives the reading side as an object of its own, a
  `PtyReader`: `read` gives the terminal's bytes as an `array<uint8>` and waits without holding
  a thread of the VM, so an actor given the reader by `mov` reads while the one that keeps the
  `Pty` writes. The end of the output is an empty read, once the program has ended and what it
  wrote has been read: the same under Linux, macOS and Windows. `process.pty_available()` tells
  whether the system has one (under Windows, from Windows 10 1809: the pseudo-console).
  `TERM` is left to the caller. `wait`, `wait_timeout` and `terminate` read the output while
  they wait and keep it for the reader, which gives it first: a program whose output nobody
  reads still ends (unread, it would wait for room, and under macOS 27 its exit waits until
  its terminal is emptied). Guide 74.5, the `process` demo.

  The VM has seven natives more (`proc_pty_start` to `proc_pty_available`, `0x1011`-`0x1017`):
  a program that uses them does not load on an earlier VM.

- **Windows: `Child.kill()` leaves running what a Koloq child started**, as under macOS and
  Linux: a server that a child program had started with `process` died with that child. A
  process a Koloq program starts now has a job of its own, outside its parent's, as it has a
  process group of its own under POSIX; the commands of a killed shell still end with it.
  **An application already installed with `kqapp` must be installed again**: until then it
  keeps its launcher, and the old behaviour for what it starts.

## 1.0.0-rc.3+b38

The third release candidate, the one the Koloq Actor Mesh (KAM) builds on at its tier 0: a
program knows the names its package declares on the bus (`lang.vm.bus_names()`, the
`bus_data` record), `koloq add bus-actor` publishes an actor class without an editor, `koloq
build` refuses a `factory` the package does not export, a node lost is told to whoever watches
its actors (`net.link.declare_lost`, the `[membership]` keys of `runtime.toml`), and VS Code
has its step in the tutorial and its appendix in the guide. Same format revision as b37 (f9),
the ABI `1+f9;1.0.0-rc.3`: what b37 built runs on b38, what b38 builds does not run on b37.
**The links are not compatible**: nodes of b38 and of b35 to b37 no longer understand each
other; update every node of a mesh together.

- **Koloq in VS Code, in the tutorial and in the guide**: the tutorial's step 14, *Working in
  VS Code*, walks a small project, `tally`, from its creation to its profile without leaving
  the editor; Appendix O of the guide, *Koloq in VS Code*, is the reference of the extension
  `koloq.koloq-vscode`: each part, the command it runs, the setting that changes it, and how
  to point it at the toolchain (`koloq.cliPath`). *Where to go next* becomes step 15.
- **A map that crosses a link can be used**: a `map<K,V>` returned by a call to an actor of
  another node, or held as a value of such a map, ended the program at its first use with
  `KQVM-E304`. The VM now tags the map it reads from the link as it tags
  a program's own.
- **An array of maps crosses a link as the value of a map**: a call to an actor of another
  node that answered a `map<string, array<map<string, int32>>>` failed with
  `RemoteFailureException: the reply cannot be read`, as did any map holding arrays of maps
  read from a link. The VM looked for an array of the untyped map, which no program declares; it now
  takes the program's array of maps, each map reading its entries' types from the link. The
  frame is unchanged. No rebuild needed.
- **A copy still out of heap after a compaction says `out of heap`**: a value copied whole
  (`var kept = f()` of an `array<array<uint8>>` that fills half the heap) that found no room
  after its compactions stopped with `KQVM-E304 fault at opcode 0xC6`. It now stops with
  `KQVM-E302 out of heap ... retry with a larger --heap-size`, as on its first attempt. No
  rebuild needed.
- **A receive no longer stops the program out of heap on a fragmented heap**: `recv`, `peek`
  and `recv_from` of a socket, and the receives of TLS, stopped with `KQVM-E302` when no free
  block held the bytes received, however much of the heap was free (102 KiB of 1 MiB live, the
  largest free block 15 KiB for 16 KiB asked). The heap is compacted for them, as for a file
  read. No rebuild needed.
- **A link closed here says `closed by this node`, every time**: now and then, `close()`
  ended in `lost` with `the control lane failed` (status lost, not closed). The ACK of a frame
  read just before the CLOSE could still be written once the peer had closed in answer, and
  its failure was told as a loss. Once `close` has begun, a lane failing on either side of
  the link (read or write) is the close this node asked for. No rebuild needed.
- **A program that ends while a stopped actor's blocking call is still under way no longer
  crashes**: `lang.actor.stop` of an actor in `time.sleep`, or in a blocking read or accept,
  abandons the call, which goes on by itself. When it ended while the program did, it delivered
  into the runtime already freed: a segmentation fault at the exit. While such a call is left,
  the VM now ends the process without freeing what the call still uses, as for `os.exit`.
- **The enums of a `.kqd` keep what they are once it is loaded**: the VM imported a type the
  program does not name itself without its `#flags` mark nor its members. Such a `#flags`
  enum was reported as `ENUM` by `lang.rtti`, not `FLAGS_ENUM`, and `serialize` refused every
  value of an enum of the library (`an enum value that is none of its members`). Both are
  imported now. No rebuild needed.
- **`serialize` writes a `#flags` value that combines members**: `Access.READ | Access.EXEC`
  was refused with `an enum value that is none of its members`. It is written as the names of
  its members and read back, in streams and in images.
- **The `serialize` stream's format is version 1** (`serialize.FORMAT_VERSION`), before 1.0.0.
  A stream an earlier build wrote (version 2) is refused with `format version 2, not 1`: write
  it again. Programs that exchange streams, nodes included, are updated together.
- **The listing of a program that reads a stream assembles again**: kqc holds every stream
  in a `future` alone (type 18), and `koloq-dis` lists it so, but `kqa` refused `stream_next`
  on such a handle (`KQA-E222`). `stream_next` and `stream_next_within` now read a `future`
  alone too, the value untyped, read with a modifier as the result of `future_wait`; a
  `future<T>` is still refused.
- **An exported generic `typealias` is part of a library's API**: it had no entry in the API
  index, so changing it went unseen by the frozen references. The index now lists it (`generic
  typealias 1`) with the fingerprint of its text, and a unit that uses it records it with the
  APIs it was compiled against. Rebuild a library that exports one for its index to list it.
- **An array of a fixed size crosses to an actor of another node**, as a parameter or a result,
  alone or inside another array, as between two actors of one program: the call ended in
  `ArrivalRefusedException` (`the call was refused on the actor's node`), and a method
  returning one in `RemoteFailureException` (`the reply cannot be read`). The node that reads a
  call or its reply reads each value whose bytes name no type as the type the method's signature
  declares. As the value of a `map` parameter, an array of a fixed size is still refused.
- **Declaring something after a generic no longer changes its API fingerprint**: the text a
  library keeps of a generic declaration ran up to the next declaration, blank lines and the
  place of its comments included, and the fingerprint in the API index hashes that text, so a
  declaration added after a generic reported it as changed. The text now ends with the
  declaration itself. The fingerprint of nearly every generic differs once from the one an
  earlier build wrote, with no change of its API.
- **A stream's method starts at the first read of its stream, as the spec says (11.15)**: kqc
  wrote no result type in the record of a method returning `stream<T>`, so the VM never knew
  that the call opened a stream and sent it at once. The method ran as soon as the stream was
  opened, before any read, and `_ = a.items(5)` ran it too. kqc now writes the stream's type,
  as KQA does, and the call is held until the first read. A class of a `.kqd` had the same
  fault in the VM: its stream types were imported as plain futures; they stay streams.
  Rebuild the programs and libraries that open streams.
- **An actor whose `all_responses` or `first_response` reached its time limit waits rightly
  afterwards**: on a worker, such an actor could resume its next wait -- an awaited call, a
  future -- before its reply, at the next reply any other actor received or as its own time
  limit was delivered late, and go on with a wrong value. And after an ordinary awaited
  call in the same actor, the limit raised `call timed out after 0 ms` in place of
  `all_responses: timed out waiting for futures`, and left the next such await of the actor
  in the state of the first. Each wake now ends the wait it was meant for, and no other.
- **`shell.LineReader` draws an input of several lines, or wider than the terminal, where it
  is**: the cursor and the text were misplaced once the input had a second line or went past
  the right edge, and `Left` and `Right` counted a double-width character as one column.
- **`shell.LineReader` has `Ctrl-A`, `Ctrl-E`, `Ctrl-K`, `Ctrl-U` and `Ctrl-W`**, as in
  readline, on the line the cursor is on. `Home` and `End` now go to the beginning and the
  end of that line, not of the whole input. Any other `Ctrl` or `Alt` key, and an escape
  sequence the editor has no use for, add nothing: they were inserted as control characters.
- **What is typed ahead at a terminal is no longer lost**: entering and leaving raw mode
  discarded the input not read yet, so lines pasted together, or typed while a command ran,
  vanished at the next `LineReader.read_line`. It now stays for the next read, of
  `term.read_key`, `term.read_password` or the standard input. This is the VM's doing: it
  takes a VM of this build.
- **Under Linux, a line typed ahead in raw mode ends for the standard input**: when lines
  were pasted at a `shell.LineReader` prompt, a following `io.read_line` got the next line
  without its end and waited for another Enter. Raw mode now keeps the terminal's
  translation of Enter's carriage return into a newline, so `term.read_key` gives `"\n"` as
  the `text` of `Enter`, where it gave `"\r"` (its `key` and `ch` are unchanged).
- **A tuple crosses from one node to another**: a call to an actor of another node that returned
  a tuple -- alone, or in an array -- ended in `RemoteFailureException` (`the reply cannot be
  read`), and a call that gave one as an argument was refused on the actor's node. The node that
  reads the message now finds its own type by what the tuple is made of (`tuple<string,bool>`),
  as it is numbered differently in each program.
- **A capture of an actor parked on an `await` no longer races with what ends the wait**: a
  reply or a time limit landing while the VM looked at the actor, or held it to write its image,
  wrote the fields and the register the capture was reading.
- **`lang.actor.stop` ends every wait of the actor it stops**: a stop that landed while the
  actor's message was about to wait, or on an actor in an `await ... within` of
  `all_responses` or `first_response`, left it waiting for its reply or its time limit; one
  that landed as a `time.sleep` or a read was starting could instead end the program with the
  fault of that native. The stop read the actor's wait while the actor wrote it.
- **A call that leaves out an argument whose default is a map takes the default when the function
  comes from a library**: `texts : map<string, string> = {}` (or `{"a": "b"}`) on a function or a
  method of a library, called by an importer without that argument, failed with `KQC-E260`
  (`No matching function for call`): the library's metadata did not carry the map, so the
  importer saw a parameter without a default. It now writes it as a list of `(key, value)`
  tuples (the metadata format gets no new code), and the call builds a new map of the
  parameter's type from it. Within one module the default already worked. **A library has to be
  built again** for its map defaults to be used by its importers; built again, the API
  fingerprint of each such function holds its default, so a binary built against the library
  built by an earlier build is refused by it and is compiled again (no standard library
  function has such a parameter).
- **`net.link.remote_raising<I, E>`: the library that makes a reference chooses the class of an
  unreachable actor.** A call through a reference it makes raises `E`, a class that derives from
  `ActorUnreachableException`, where it raised `ActorUnreachableException`: no link to the node,
  the link lost while the call waits, the actor not on the node. A `catch` of
  `ActorUnreachableException` still takes it. The system sets its `message`, `target`, `detail`,
  and a field `handled` of an enum type when it has one (`1` nothing handled, `2` it may have
  been); the first class given for an identity stays. A send pays nothing for it.
- **`os.exit` while a thread waits in a read of a pipe no longer reads the table of open files
  unguarded**: when an actor waited in such a read, the flush of the program's files went on
  without the lock, and a file opened or closed at that moment could make it flush a stream
  already closed. The flush now takes a lock of its own, never held across a read.
- **`lang.actor.stop` no longer risks skipping `onStop`**: when the actor's worker took the
  stop request while the caller was still recording it, the interruption meant for the
  stopped message could fall on `onStop` itself, which then did not run to its end.
- **`net.websocket`: a `receive(timeout_ms)` that runs out in the middle of a message no longer
  loses it**: the start of the message was dropped and the connection closed, which cut a client
  waiting in short slices over a slow link. What had arrived is now kept, the connection stays
  open (`is_open()` is `true`) and the next `receive` returns the message whole. A program that
  counted on the closing to drop a peer stopped in the middle of a message calls `close()`
  itself. `WebSocket` has new private fields, added after the others: its frozen layout grows.
- **A call to an actor of another node finds its method when the two programs do not number
  their types alike**: the fingerprint by which a call names its method's signature hashed the
  names the registry gives the types of its parameters and of its result, and a type without a
  name of its own -- an array, a pointer, a tuple, a variant -- is named there by its rank in
  its binary (`array#2`). Two programs compiled apart that met their arrays in another order
  did not agree, and a call that takes or returns an `array<string>` ended in
  `UnknownMessageException` (`the actor's node knows no such method`); between two runs of one
  program, or by chance, the ranks were the same. The fingerprint now names such a type by what
  it is made of (`array<string>`, `tuple<string,bool>`, the specification 14.2 rule 4), the
  same in every program. **The fingerprint of a method whose signature has such a type, or an
  alias of a primitive, is no longer the one earlier builds computed**: a node of this build
  and a node of an earlier one do not find each other's such methods (they did only when
  their ranks agreed); the fingerprints of the other methods and the frames' layout are
  unchanged.
- **`os.exit` ends the process even while a thread waits for input**: called from an actor while
  `main` waited in `io.read_line` (or from `main` while an actor did, or read a pipe), the
  process stayed until the input came, and took the line typed next as an answer. The exit now
  flushes only what was written: standard output, error output and the files written to. A
  program's test case can hold its standard input open (`stdin_open = true` in `cases.toml`).
- **`shell.LineReader` takes Ctrl-D and Ctrl-R at a terminal**: both were inserted in the line
  as characters, so a prompt could not be left with Ctrl-D. Ctrl-D on an empty input now ends it
  as the end of a redirected input does (`read_line` raises `ExitRequestedException`, and
  `Shell.run` returns the last command's status); on a line that is not empty it deletes the
  character under the cursor. Ctrl-R searches the history backwards, as in readline: Enter runs
  the command found, Ctrl-G or Escape gives the line back.
- **`sys.user_name()` gives the account the process runs as, what `id -un` prints**: under
  Linux and macOS it gave the session's login name first (`getlogin()`), so in a session opened
  from a root context, or after a `su`, it gave `root` where `id -un` gives the user, and a
  program that took it for its principal was refused. It now reads the user database's entry
  for the effective uid, and throws `SysException` when there is none, without falling back on
  `USER`, `LOGNAME` or `getlogin()`. Under Windows it was already the process token's account;
  it no longer falls back on `USERNAME` either.
- **`lang.rtti.type_info<T>()`** gives the `TypeInfo` of a type argument, without a value: in a
  generic, the name of the type its parameter stands for, an actor interface included, where
  `type_of` on a nil reference says `Actor`.
- **A call with a reply sent to an actor that is running no longer reads that actor's VM**: to
  know whether an `async` call opens a stream, the sender looked the method up in the receiver's
  own tables of virtual methods, on its own thread, while the receiver's worker was adding to
  them (the first object of a class, the first call through an interface). ThreadSanitizer saw
  the data race (`kqvm_vm_vtable_index`, `kqvm_vm_method_through`); under load the sender could
  read a table just freed, or build one twice. The sender now finds the method from the
  receiver's class in its own VM. The hooks the runtime calls into the VM are also set once, by
  the program's VM, not written again at each spawn.
- **`fs.mkdir_all(path)` throws when a file stands where the directory goes**, as `mkdir -p`
  does: under Linux and macOS it accepted any existing entry as the directory, so
  `fs.mkdir_all("taken")` over a file named `taken` returned without an error and created
  nothing. It now throws `FsException` (`… file exists (EEXIST)`, as `mkdir -p` says); a
  directory that exists already, or a symbolic link to one, is still accepted. A file in the
  place of a parent (`taken/sub`, `… not a directory (ENOTDIR)`), and the form with a `mode`,
  already threw.
- **`koloq-sweep --min-timeout <s>`**: the shortest time a case's own `timeout` gives its run, for
  a `--vm` that does more than run the program, such as a memory checker. The gate's leaks step
  passes it: a case limited to 5 s was killed while `leaks` was still reading it on a slow Mac,
  and failed for want of a report.
- **A `try` or a `match` every path of which returns no longer makes kqvm refuse the program**:
  a `return` in a `try`/`finally` placed in a `try`/`catch`, a `return` in each branch of a
  `match` placed in a `try`, or a `finally` that throws there, compiled to a jump past the
  function's last word, which kqvm's load-time verifier refused (`KQVM-E105 … V-J1`, then
  `KQVM-E100`). kqc now knows that such a `try` or `match` ends its paths and adds no jump
  after it.
- **A red test names its cases and its values**: `koloq test` shows, before the end of a red
  test program's outputs, the `[FAIL]` and `[ERROR]` lines of its whole standard output (the first
  20, then `… and <n> more`) and the summary of the `test` module's runner, where a long output hid
  them (spec `koloq` 6.13 rule 11). A failed `test.assert_eq` or `assert_ne` shows both values and
  their type when the type has a text, a string quoted with its invisible characters escaped and
  cut past 200 characters: `assert_eq failed: got 5, expected 4 (int32)`; for another type, its
  name (`values of struct Pair`).
- **A function that assigns a field of a `var` struct parameter and never reads it is refused**
  (`KQC-E378`): the parameter is the function's own copy, so `fn add_status(var total : struct
  Status, …) { total.ok += 1 }` changed nothing for its caller, without a word. The message says
  what to write: return the struct and let the caller assign it, or make the type a class (spec
  7.2 rule 7). A tuple parameter is checked the same way.
- **`koloq build` refuses a factory the package does not export**: the `factory` of an anchored
  "on-demand" or "actor-pool" name (and a `prepare`) must be a function the package exports, of
  the signature the schema gives; one its sources declare without `export` was told "not a
  function of the package", and is now refused as such, with `KAM-E102`. Each message of a
  factory names the package and says the signature expected: `factory: make is not a function
  of the package app, expected fn (string) -> app.Holder`, `… make is a function the package app
  does not export, expected export fn (string) -> app.Holder`, `… make of the package app is
  fn () -> app.Holder, not fn (string) -> app.Holder` (spec `koloq` 2.19 rule 8).
  `koloq add bus-actor` refuses it the same way, and no longer writes a second function of
  its name.
- **`koloq add bus-actor <Class> --name <name> --kind <kind>` publishes an actor class on the
  bus without an editor**: it writes the `[[bus.actor]]` element in `koloq.toml` and, for an
  anchored "on-demand" or "actor-pool", a factory of the right signature in the file of the
  class; it first checks the result as `koloq build` does, against the package's code read from
  its sources, and refuses what the build would refuse, with its KAM-E codes (spec `koloq`
  6.3.1).
- **An operation on a certificate no longer makes a TLS session's read fail**: OpenSSL keeps its
  errors on a queue of the thread, and `SSL_get_error` read one that `Certificate.from_pem` had
  left there (its DER attempt) as the read's own, so a read that should have waited for its time
  limit failed at once, "the TLS session is closed, or the connection was lost" -- for any actor
  on that thread. The queue is now emptied before each handshake, read, write and shutdown of a
  session, and after every native of `crypto` and `crypto.x509`.
- **A node that ends while one of its links is being lost ends with its own code**: the links are
  closed and their threads ended before the actors, their registry and their schedulers are given
  back, where they were closed last. A loss or a frame read in between was told to an actor of a
  registry already given back, and the process died by a segmentation fault after `main` had
  returned. Once the links are shut down none opens any more: `net.link.adopt` is refused, "the
  process is ending".
- **The sender of a message from another node is a reference to it** when the actor that sent it
  is bound to an identity: `self.sender()` gives the reference `net.link.remote` would give for its
  identity and epoch, where it was `nil`, so that the receiver can answer it; its hooks and
  `onFailure` see the same. A sender bound to no identity is still `nil`. A reference to an actor of
  another node is now cast to an actor class or interface unchecked: its node refuses a method the
  actor does not have.
- **An actor's hooks see the sender of their message**: in `onBeforeMessage`, `onAfterMessage`,
  `onError` and `onFailure`, `self.sender()` is the sender the handler sees, where it was `nil`.
- **`kqvm-confine` on Windows creates `kqvm` in its job**: a `kqvm-confine` killed between
  `kqvm`'s creation and its entry in the job left `kqvm` suspended, in no job, for good. Born in
  the job, `kqvm` ends with it. Spec kqvm-confine §4.
- **`koloq doc` names no directory of the machine that built it**: each symbol's source is written
  relative to its package (`Source: src/lib.kq:7`), in the HTML and Markdown pages, where it was
  the absolute path; the same sources documented from two directories give the same bytes.
  `koloq-doc build --source-root <dir>` makes the paths relative to `<dir>`.
- **`scheduleAt` instants already past fire in their own order**: two timers whose instants are
  past when armed fire the oldest first, where they fired in the order they were armed. An
  instant a few milliseconds ahead when computed, past by the time the actor arms it, no longer
  comes before an older one. The order holds however slowly the actor arms them: one armed, then
  200 ms of work in the same message, then an older one, ran the first one first on a slow or
  loaded machine (under TSan); an instant already past is now in the mailbox when `scheduleAt`
  returns, and a firing waiting there never runs before one due earlier.
- **A periodic timer slower than its actor no longer delays its messages without bound**: an
  `onTimer` that takes longer than the period piled one firing per period into the mailbox, and
  the actor's other messages waited behind all of them (with a period of 10 ms and an `onTimer`
  of 15 ms, 2 s of wait after 4 s; with 1 ms and 2 ms, 4 s). A periodic timer now has at most one
  firing waiting in the mailbox, which stands for the periods missed: a message waits behind one
  firing at most (29 ms and 4 ms in the same runs).
- **`kqvm-confine` on Windows keeps the grant of a directory it reads**, and
  `kqvm-confine --revoke <dir>` takes it back. A `--read` directory and `kqvm`'s are read through a
  capability of the directory's own, granted once by an ACE and kept, rather than an ACE for each
  launch's container set and removed every time: Windows rewrote the security of every file of the
  tree each time (4.7 s for a tree of 20,000 files; now 2.3 s once, then 0.08 s). A launch holds the
  capabilities of its own directories only. A directory is named by its final path (junctions,
  8.3 names and case resolved: one directory, one grant); a drive's root is refused under any of its
  names. Each kept grant has a record: a grant or a `--revoke` stopped halfway is finished by the
  next one, and a directory renamed since its grant is found again (`--check` lists the kept
  grants). The grants change the user's ACLs until `--revoke`. `--temp` is unchanged. Spec
  kqvm-confine §1 to §4.
- **`fs.is_private(path)`: a file or a directory for its user alone**. Under POSIX the effective
  user owns it and `mode & 0o077` is 0 (macOS extended ACLs, `chmod +a`, are not read); under
  Windows the user, SYSTEM or the Administrators group owns it, and its access list allows only
  them, CREATOR OWNER and OWNER RIGHTS. A path whose permissions cannot be read throws
  `FsException`: under Windows, another user's private file. And under Windows, `fs.mkdir` and
  `fs.mkdir_all` with a mode that gives nothing to the group and the others (0o700) now create each
  directory with a protected access list for the user and SYSTEM alone, as POSIX does; before, the
  mode was ignored and the directory took what its parent passed on. Guide chapters 69.2 and 69.3.
- **koloq: a dependency built in the store is keyed on its own dependencies**. Its build entry
  is `<profile>-<toolchain>-std<s>-d<d>/`, `<d>` the SHA-256 of what it depends on, directly or
  not (name, version, checksum): the key follows the source checksums of the dependency
  closure, not their API. When a path dependency's sources change, the packages that depend on
  it are compiled again instead of being reused and refused by the linker
  (`KQL-E004: ... was compiled against another API`). What earlier builds put in the build
  cache is compiled again once. `koloq gc` removes the flavours built against dependencies no
  lock has any more, once every project's ref was written by this build. It also removes the
  flavours of a toolchain or standard library no known project builds with any more (each
  build names its toolchain in its project's ref, which keeps every toolchain that built the
  project in the last 30 days, and the one on `PATH` counts too); every profile already built
  stays.
- **The call context crosses nodes**: a call to an actor of another node carries the values of
  `lang.actor.context_set` its sender's handling runs under, which the handling there reads with
  `context_get` and carries on in its own calls, and whether that handling was cancelled; a
  cancelled call does not run. They were written empty, so `context_get` found nothing on the
  other node.

- **An exception from another node keeps its fields**: a class of the program thrown by an actor
  of another node is raised with every field its node gave it (a `retry_after_ms`, a `reason`),
  where they came back at 0 or empty. Its `cause` and its stack trace stay on its node and come
  back as none: raised again, it carries the frames of the node that raises it.
  `serialize` and an image now write an exception the same way, where they refused it.
- **A full mailbox refuses another node's call at once, with a delay: `MailboxFullException.retry_after_ms`**.
  A call from another node that finds a bounded mailbox full is refused as it arrives, whatever
  `when_full` says, where under `"wait"` it held the link's reader and under `"drop-oldest"` it
  could drop another node's message. The caller's `MailboxFullException` carries
  `retry_after_ms`, the delay its node advises: the mean handling time times the messages
  waiting, from 100 ms to 30 s, 1 s without a measure; 0 when the exception was raised on the
  caller's own node. The `REFUSAL` frame gains a trailing `retry_after_ms` (a minor version's
  addition, read as 0 when absent). A call without a reply is dropped and counted. Under
  `"drop-oldest"`, a local message that finds only messages of another node waiting is dropped and
  counted, never past the bound.
- **Under `[mailbox] when_full = "wait"`, an `await` that finds the mailbox full raises
  `MailboxFullException`** past its time limit (its `within`, else `call_wait_timeout`), and its
  message is taken back, as for an `async` and a call without a reply; it raised
  `ActorTimeoutException` and left its message to run later. Guide chapter 44.1.
- **A message's call id and its trace: `lang.actor.message_id()`, `trace_id()` and
  `trace_begin(traceparent, tracestate)`**. Every call has an id of 128 bits, 32 lowercase
  hexadecimal digits, a call without a reply too, kept when it is sent again; a handling keys an
  effect outside the program on it and its caller. The program takes a W3C trace with
  `trace_begin`, and every call it sends carries it on, under a span of its own, in the program and
  over links. An `await ... within` now gives its callee that deadline (`remaining_ms()`), when it
  ends before the caller's own; the message still runs when it begins past it, with no time
  left. Guide chapter 88.9.
- **`[mailbox] expired = "drop"` in an actor class's descriptor**: a call whose caller's
  deadline passed before it began does not run, and is counted (`ActorInfo.expired()`); the
  default, `"run"`, runs it with no time left. A future still waiting for a call dropped past
  its deadline fails with `ActorTimeoutException`. Guide chapter 44.1.
- **Links: a `MESSAGE` frame's call id is 32 hexadecimal digits, never empty**, and its `REPLY`
  writes it again. A `MESSAGE` with any other call id is refused (reason 6): a node of this build
  refuses **every call** from a node of an earlier build, which wrote `<node>#<n>` for an `await`
  and an `async` and an empty id for a call without a reply. The link itself still opens (the
  protocol stays 1.0), and only the calls toward the new node are refused. Update every node of a
  mesh together.
- **A message keeps its caller, and an actor reads it: `lang.actor.call_origin()`**. It says who
  the current message comes from -- the program, an actor (by its URL when it is bound), or the
  runtime for a timer, the news of a watch, `init` and `onStart` --, from which node, and the
  package and namespace the program gave once with the new `net.link.identity(package,
  namespace)`. A call from another node keeps the caller its node wrote, except `principal`: the
  user its link proved (the user of the system the peer runs as, over local sockets; nobody
  under TLS). Guide chapters 88.8 and 141.5.
- **Links: nodes of this build and of the release candidates b35 and b37 no longer understand
  each other.** The caller a `MESSAGE` frame carries gains its `application`, right after its
  package; the protocol stays 1.0, since nothing before Koloq 1.0 keeps an older reader. Update
  every node of a mesh together.
- **`net.link.participate(name)`**: an ordinary program, run without `--host`, holds links under
  the identity `name` as a node does (guide chapter 141.5).
- **A node that goes down and comes back is reached again**: a reference to an actor of
  another node stays valid when its link is lost, and goes by the next link the runtime adopts
  to that node, without anything to do in the program. A call waiting for its reply when the
  link is lost still throws `ActorUnreachableException` at once and is not sent again (at most
  once). Before, the reference stayed on the dead link for good (guide chapter 141.2).
- **An `await` of another node's actor always has a limit**: one that neither `within`, nor a
  `call_wait_timeout`, nor the deadline of its chain of callers bounds ends after 30 seconds,
  `ActorTimeoutException` (`call timed out after 30000 ms (the remote default)`), where it waited
  for ever for a reply that never came. The actor called handles the message under that deadline,
  as its inherited deadline. `kqvm --remote-timeout <duration>`, or `remote_timeout` in the
  `[runtime]` table of `runtime.toml`, changes it; 0 is refused (language 11.8.6).
  `all_responses` and `first_response` without a time limit still wait without one.
- **A node lost is told to whoever watches its actors**: `lang.actor.watch` on a reference to
  an actor of another node holds until that node is declared lost, and then tells `gone`, its
  reason `LOST`, its `detail` naming the node and the cause. A node is declared lost when its
  link was lost and no link to it opened again within `retired_after`, or at once by the new
  `net.link.declare_lost(node, cause)`; a link cut alone tells nothing. Before, watching such a
  reference told `STOPPED` at once. A frozen or unplugged peer is now seen: each node writes a
  `HEARTBEAT` on a quiet link, and loses a link whose peer is silent for `retired_after`. Both
  delays are the new `[membership]` keys of `runtime.toml`, `heartbeat` (1 s) and
  `retired_after` (30 s) (guide chapter 141.4, language 11.12).
- **`koloq-lsp` gives the classes and functions of a package**: the request
  `koloq/actorClasses` answers, for a file or a directory of a package, its classes with what
  they extend and the actor interfaces they implement, and its functions with their signature
  -- what the checks of its manifests read, from its sources as they are now, without a
  build (spec `koloq-lsp` 1.4). An editor completes an Actor Mesh manifest's `class`,
  `factory` and `expose` from it.
- **The checks of a manifest name the classes of a nested module in full**: a class of
  `module shop.store` is `shop.store.Store` for `class`, `factory` and `expose`, as the code
  names it; it was read as `store.Store`.
- **A node's identity over TLS is the one its certificate proves**: `net.link.adopt` refuses
  a peer whose certificate does not name the node it announces, as Actor Mesh writes a node's
  identity -- a subject alternative name URI `spiffe://<domain>/node/<node>`, in the domain of
  this node's own certificate. Before, any certificate trusted on both lanes let a peer call
  itself any node. A node whose own certificate names no node links to no other over TLS: the
  certificates of a mesh carry that name (guide chapter 141.1). Links between two nodes of one
  machine, over local sockets, are unchanged.
- **A program knows its package and the names it declares on the bus**: `lang.vm`'s
  `package_name()`, `package_version()` and `bus_names()` read what `koloq build` writes into
  the program -- its package, and each `[[bus.actor]]` of its manifest with its kind and the
  actor interfaces its class implements, in a new `bus_data` record of the `.kqx` metadata
  (`kqc --bus-actor`). A program built without them reads `""` and no names. A `--bus-actor` kqc
  cannot write is refused with `KQC-E379`; the VM refuses a `bus_data` whose name, kind or
  contract holds a tab, a line feed, a comma or a NUL (KQVM-E008).
- **`lang.actor.remaining_ms()`**: the milliseconds left before the deadline of the call the
  current message belongs to, next to `cancelled()`: `0` once it has passed, `-1` without a
  deadline. A call from another node brings its deadline (the time limit of its `await`), and
  the calls its message makes inherit it; a call of one node has none.

- **Windows: following a child's output no longer wakes every 5 ms**: `Command.output()`
  and `Child.stdout_ready`/`stderr_ready` wait for the child's pipes with overlapped I/O,
  as `poll` does under POSIX, instead of looking at them every 5 ms. A launcher that
  follows a quiet tool for 30 s used about 150 ms of CPU, now one clock tick (16 ms) or
  less.

- **Windows: process and fs behave as under POSIX** where they differed:
  - `fs.rename` replaces an existing file, as rename(2) does (a directory is still not
    replaced);
  - the temporary files and directories of `fs.temp` are private to their user, whatever the
    directory passes on;
  - a child stopped by `kill()` reads as `signal()` 9, by `signal(SIGTERM)` or `terminate`
    as 15, instead of the exit code 1;
  - SIGTERM reaches a child that is a Koloq VM, its handler included, and `terminate(grace)`
    gives it the grace; any other program still ends at once;
  - `Command.create` finds a bare name with the extensions of PATHEXT (`npm` is `npm.cmd`),
    and runs a batch file with each argument escaped for cmd, so that `&`, `|` or `%NAME%`
    in an argument are passed on as they are (CVE-2024-24576); an argument holding a line
    break cannot be passed to a batch file.

  The VM has one native more (`proc_signal_of`): files built for an earlier version are
  refused, as for any new version.

- **An actor that fails and is not restarted closes what it held**: a connection, a TLS
  session, a file or a child process its objects held without closing it is closed as soon
  as the actor fails with nobody to take the failure (no caller waiting, no supervision, or
  past its restart budget), as for an actor that stops; it used to stay open until the
  program ended, one descriptor lost for every failed actor of a long-running server. Two
  changes follow, the actor being now stopped: a message sent to it afterwards fails with
  `ActorStoppedException` instead of `ActorException` (it extends `ActorException`: a
  `catch (e : ActorException)` still takes it), and a group restart of its siblings
  (`one-for-all`, `rest-for-one`) no longer brings it back. The program still ends with
  exit status 1 and `fatal actor error`. An object a running actor merely forgets is
  closed at the next collection of its heap, as before: close it with `close()` or `using`.
- **An actor that moved to another node is followed**: `net.link.moved(url, node)` tells a node
  that the actor of `url` is on `node` now. A message for it is answered `NOT-HERE` naming that
  node, and the caller's reference goes there by its link and sends the message again: the call
  answers, after a delay. Before, the answer never named a node and the call failed with
  `ActorUnreachableException` (guide chapter 141.3).
- **A program reads its own VM metrics**: the new module `lang.vm` gives, in one call
  (`lang.vm.metrics()`), the size and the use of every heap held, the collections since the
  start with their total time and the longest pause, the actors alive and the messages
  waiting in their mailboxes -- what only `koloq-prof` showed; `lang.vm.own()` the calling
  actor's share. A young collection that goes on into the older generations counts as one
  pause, and the collections of an actor stopped stay counted. New natives `vm_metrics`
  (`0x1F01`) and `vm_own` (`0x1F02`); guide chapter 144, demo `vm_metrics`.

- **Metrics and health probes**: the new module `metrics` gives a program its counters,
  gauges and histograms, with or without labels, and writes them in the Prometheus text
  exposition format 0.0.4 (`metrics.text()`). Their values live in the VM, so a metric held in
  a module `val` is updated by every actor without a message and without losing an update.
  `metrics.health` says whether the program is alive and ready (`set_live`, `set_ready`), and
  `mount(server, prefix)` serves `/livez`, `/readyz` and `/metrics` on a `net.http.Server`.
  `metrics.register_vm()` adds the VM's metrics of `lang.vm`, read again at each `text()`.
  New natives `0x2001`-`0x200A`, class `service`; guide chapter 145, demo `metrics`.

- **A heap the machine cannot reserve is named, with the way out**: `KQVM-E010` now says
  `this machine cannot reserve a heap of 2G: give a smaller one`, with the option and the
  variables that set it, instead of a bare `out of memory`. The appendix J of the guide
  gathers the heap's settings (`kqvm --heap-size`, `KOLOQ_VM_HEAP_SIZE`, `kqapp install
  --heap-size`, a kit command's `KOLOQ_<COMMAND>_HEAP_SIZE`) and what a small machine needs.
  The specs said that a heap given at run time could not be smaller than the declared one;
  it can, as the VM always did, and they now say so.
- **`Child.terminate(grace)` stops a child and what it started, in two steps**: `SIGTERM` to
  its process group, then `SIGKILL` to the group if a process of it still runs after the
  grace, and the child's status. `signal(SIGTERM)` reached the child alone: a shell stopped,
  its `sleep` lived on. **`Command.new_group()`** gives the child a process group of its own
  even when its standard input is a terminal (where by default it keeps the terminal's, as a
  child in another group is stopped by `SIGTTIN` when it reads it). Two natives,
  `proc_start_group` (`0x100E`) and `proc_terminate` (`0x100F`); `proc_start` stays for the
  binaries built before. Under Windows, `terminate` ends the child's job at once.
- **Loading a dynamic library while other actors run is no longer a data race**: the list of
  the libraries loaded and the names of the types they bring are published whole, and the
  running actors read only what was published, so a load or an unload never changes what
  an actor is reading. ThreadSanitizer is quiet on `dynlib_type_ranges_freed`, and the known
  issue of b36 and b37 is gone. Running programs keep their speed.
- **A program's `.kqp` can name the Runtime it runs on**: `koloq pack --runtime <SHA256SUMS>`
  records, in `runtime-ref.toml`, the Koloq Runtime of the toolchain that built it, where its
  archives are published, and the SHA-256 of the archive of each target, read from the
  release's `SHA256SUMS`. The file is listed in `kqp.toml` and covered by the signature; the
  format of the `.kqp` does not change, and earlier readers accept it.
- **`kqapp` installs the Runtime an application brings, and rolls back**: `kqapp install` of
  such a `.kqp` downloads the Runtime archive of this machine's target (`--target` names
  another), checks its SHA-256 against the signed archive, and unpacks it into
  `<root>/runtimes/<build>/`, shared by every application built for it; the launchers run
  its `kqvm`, whatever the `PATH` holds. An update sets the replaced version aside with
  its Runtime (`KOLOQ_KEEP_PREVIOUS`, 1 by default); `kqapp rollback <app>` goes back to it,
  and `kqapp gc` removes the Runtimes no application uses.
- **One command installs an application on a machine without Koloq**: `install.sh --app
  <source>` (`install.ps1 -App`) installs Koloq Runtime, then its `kqapp` installs the
  application -- a `.kqp`, a URL, a delivery folder, a GitHub release or a package of the
  index -- with `--signer` or `--checksum` given to it. The application's command goes into
  `~/.koloq/bin`, beside the `kqapp` that updates it and rolls it back.
- **`kqapp export` writes an application with its Runtime for a machine without a
  network**: `kqapp export <app> --target <t> --root <dir>` installs the application and its
  Koloq Runtime as `kqapp install` would on that machine, then writes the result into one
  archive (`.tar.gz`, `.zip` for Windows) with `export.toml`, the SHA-256 of each file,
  signed with `--sign`. Unpacked at `<dir>`, it is an installation `kqapp` manages; it is
  also a container image's layer. It works for another system (Windows from macOS): the
  Runtime's `VERSION` now gives its ABI identity. `kqapp verify` checks such an archive.
- **`kqapp image` makes a container image of an application, with no daemon nor
  Dockerfile**: the installation `kqapp export` writes becomes the last layer of an image on
  a base (`debian:trixie-slim`, `alpine:3.25` for a musl target, pinned by digest; `--base`
  takes another from a registry or an OCI layout), its program the entry point, `--env` its
  environment (which `docker run -e` replaces), each variable it declares a label. The
  archive, an OCI image layout with Docker's manifest, is loaded by `docker load` and
  `podman load`; the same input gives the same bytes.
- **`kqapp install --service` runs a program as a service of the system**: launchd on macOS,
  systemd on Linux, the Windows service manager (through the launcher, in service mode),
  started now and at each login, or at boot with `--system` (`--account` picks the account),
  and started again 2 seconds after a failure (`--restart always`: after any end). Its output
  goes to `~/.koloq/logs/<program>.log` (systemd: the journal); `kqapp list` shows its state,
  `update` restarts it on the new version, `rollback` on the version back, `uninstall`
  removes it. `KQVM_STDOUT_LINES=1`
  makes the VM write its standard output line by line into a file too.
- **`kqapp` says how to install a missing C library, and installs it when asked**: `[native]`
  names, for each library, its system package by manager (`system = { apt = "libsqlite3-0",
  dnf = "sqlite-libs", brew = "sqlite", winget = "…" }`), carried in the signed `kqp.toml`.
  When the library is missing, `kqapp install`, `update`, `run` and `info` give the exact
  command of this machine's manager (`sudo apt-get install -y libsqlite3-0`);
  `--system-libraries` runs it, then looks for the library again. kqapp never runs `sudo`
  itself.

## 1.0.0-rc.2+b37

The first user's feedback on Windows and on the tutorial, and fixes on Linux and Windows.
Same ABI as b36 (`1+f9;1.0.0-rc.2`): what b36 built runs on b37.

- **The last uninstall leaves the `PATH` as it found it**: when `install.ps1 -Uninstall` removes
  the last build, it takes `toolchain\bin` and `bin` off the user `PATH` (the registry value
  keeps its kind) and off the session's; with `-NoModifyPath` it says which to remove.
  `install.sh`, which never writes a profile, says to remove the line of the shell's profile
  when `bin` is gone but still on the `PATH`. Both say that the store and its refs are kept.
- **KQC-E206 says what to write**: a struct or an enum named alone in a type gave
  `struct qualifier missing`; the message now gives the fix, `write 'struct Point'` (or
  `'enum Color'`), with the name as it was written, module included.
- **`koloq test` says what its summary counts**: `koloq test: 0 passed, 1 failed (test programs
  and doc examples)`, where it read as the count of a program's own cases printed above it.
- **`:doc` finds a name written without its module**: in `koloq repl`, `:doc println` is looked
  up in the modules the session imports and the implicit ones, then in every library; one
  module that has it shows its documentation, several are listed to choose from.
- **A failed compilation shows kqc's command line only with `--verbose`**: `koloq build` and
  `koloq run` print `kqc failed (exit 1)` and the compiler's messages; `--verbose` adds the
  command line, as the help says.
- **Child processes start on a small Linux machine without swap**: the VM reserved its heap
  and each actor's arena as memory committed in advance, which every `fork()` counted again;
  on a 4 GB machine without swap, `koloq test` with several jobs could not start `kqvm`
  (`cannot allocate memory (ENOMEM)`). The reservations are now made with `MAP_NORESERVE`; the
  memory really used does not change.
- **koloq-repl links its entries faster**: the static libraries an entry links in (`base`,
  `actor`, `io`...) are read and decoded once for the session, each link taking a copy, and
  whether `kqc` compiled one is found once. About 14 % fewer instructions over a session of
  160 entries.
- **koloq-repl reads what its entries import once**: the implicit modules, the modules the
  session imports and its earlier entries are analysed once and kept; each entry is analysed
  in a copy of that analysis, where each one read every library again. About 23 % fewer
  instructions over a session of 160 entries; what each entry prints does not change.
- **Windows: `net.tls` trusts the system's roots, and a read that timed out fails**: a
  verifying client had no root certificate at all on Windows, so every public certificate was
  refused; the `ROOT` store now answers. A read whose time limit passed was taken for the end of
  the stream, so `WebSocket.receive(timeout_ms)` over `wss://` gave a closed connection; it now
  fails with its timeout, as on macOS and Linux.
- **Windows: colors on the console**: `kqvm` turns on escape sequences on its console, so a
  program started by an `.exe` launcher has its colors, as one started by a `.cmd` had; the mode
  is put back at exit, like the code page.
- **Windows: `koloq-sweep` without `--build-dir`**: the default build directory is written with
  `/`, so the cases that name `{run}` or `{bin}` no longer differ, and a long case id is cut
  shorter to stay under the 260-character path limit. The test of `time` spans reads its cases
  whatever the line ends of the checkout.
- **The older helper type names are no longer read**: the VM (deep copy, serialization), the
  linker and the assembler look for the `__kq_` helper types only; binaries that still carry
  the `__nx_` names come from before 1.0.0-rc.2, whose ABI is refused anyway.
- **Documentation**: the README says where the name comes from and how it is said
  (/ko.lɔk/), and names 1.0.0-rc.2; BUILDING.md and CONTRIBUTING.md give the first build's real
  time, the need for `rsync` and OpenSSL 3.2 or later, and what N0 and N1 count from on a
  fresh clone. The tutorial and the guide fix what a first user on Windows tripped on.

**Known issues**

- **Loading a dynamic library while other actors run is a data race**: `lang.dynlib` writes
  the VM's type tables under its lock while running actors read them without it (a class
  test as a message begins, an allocation, a method lookup). ThreadSanitizer reports it on
  the case `dynlib_type_ranges_freed`; its output is right. A program that loads its
  libraries before it starts its actors is not concerned. It was already in b36.

## 1.0.0-rc.2+b36

A test build of 1.0.0-rc.2, and the bootstrap seed of the next builds.

- **Flags: an enum marked `#flags`** holds sets of bits (specification 3.11 rule 6, guide
  16.9): a member given no value takes the next power of two, the first 1; `|`, `&`, `^`
  and `~` on its values give a value of the enum, which shows the names of its bits joined
  by `|` (`READ|WRITE`); `cast<E>(n)` takes any combination of its bits, 0 included; a
  `match` on it compares exact values and needs `_` to be complete. An enum without it is
  unchanged. The metadata of a `.kqs` records the mark in bit 1 of an enum's byte of flags.
- **A new format revision, `f9` (ABI identity `1+f9;1.0.0-rc.2`)**: an enum marked `#flags`
  has its own kind in the type table, `FLAGS_ENUM` (18), which the VM loads as an enum and
  `lang.rtti` reports as `TypeKind.FLAGS_ENUM` -- a value added to that frozen enum. Objects
  are KQOF version 6. Every `.kqx`, `.kqd`, `.kqs` and `.kqp` built before is refused and must
  be rebuilt. In KQA such a type is `Access : flags enum { READ = 1, WRITE = 2 }`, and an
  external one `.extern Access type flags enum`; `kqdis` writes it so.
- **A loop reads a variant element where it is**: `for var x in xs { match (x) { ... } }`,
  `xs` an array of a variant with a struct or a tuple member, no longer copies each element
  into a block of the heap when the `match` begins the block, has no guard, and nothing else
  in the block names `x`; each branch still reads its own copy of the member. About 40 %
  less time on such a loop. `itemaddr` throws as `geti` does: `koloq_null_pointer_exception`
  on a null array, `koloq_index_out_of_bounds_exception` outside it, where it was a fault
  (`arr[3][1] = 9` on an array of tuples included).
- **Two builds of a version installed side by side**: `install.sh` and `install.ps1` put each
  build in `toolchains/<version>+b<N>` (`1.0.0-rc.2+b36`, as `--version` shows it), where
  another build of the same version replaced the first, or was refused without `--force`;
  `--list` shows the builds, `--use` and `--uninstall` take a build's full name, or the version
  alone when one build of it is installed. A `toolchains/<version>` an earlier script made is
  renamed for its build at the next install, the version in use and the skills following it;
  `--force` is accepted and changes nothing. The Homebrew formulas, the scoop and winget
  manifests give the build in the version (`1.0.0-rc.2+b36`); the Debian packages install
  under `/usr/lib/koloq/<version>+b<N>` (Debian version `1.0.0~rc.2+b36`, `.` for `+` in the
  files' names), the Alpine ones too (apk version `1.0.0_rc2_p36`).
  A path written by hand to `~/.koloq/toolchains/<version>/...` (the VS Code extension's
  `koloq.cliPath`, a script) names the renamed directory no longer: write
  `~/.koloq/bin`, or the build's full name.
- **Names left from before the rename, renamed; no behaviour change**: the parameter of
  `kqp.read` and `kqp.verify` is `kqp_file`; the receiver of the standard extensions of
  arrays and maps is `kq_array` and `kq_map`; the compiler's helper types are `__kq_funcobj`,
  `__kq_iter_*`, `__kq_gen_*`, `__kq_closure_env_*` (the VM still reads the `__nx_` names of
  binaries built before); the assembly language is called KQA, and the flag of a dynamic
  library holding assembled code `FROM_KQA`.
- **Every tool names the options a prefix begins**: a long option is taken by its full
  name only; given its beginning (`kqc --verb`), `kqc`, `kqa`, `kql`, `kqdis`, `koloq-lsp`,
  `koloq-mcp`, `koloq-prof`, `koloq-repl`, `koloq-sweep`, `koloq-cldr`, `koloq-dbg`, `kqvm`
  and `kqvm-confine` now answer `did you mean --verbose?`, as `koloq`, `kqapp` and
  `koloq-doc` already did, and so does the `cli` module. `kqdis` refuses an unknown option
  (status 2) instead of reading it as a file; `kqvm-confine` names an unknown option as
  such, not as one that needs a value.
- **`global.` reaches a field**: `global.p.x` reads and writes a field of the module's
  variable `p` past a local, a parameter or a field of the same name (`global.p.x = v`,
  `global.b.items[1] += 1`), as `global.a[0]` already did for an element; the compiler
  refused the write and did not find the read.
- **`in` searches an array of variants**: `x in a`, `a` an array of variants, is true when an
  element is equal to `x` as `==` compares two variants; `x` is a variant of that type or a
  value of one of its member types, not converted (an `int8` is not looked for among `int32`
  members). It was refused (`KQC-E210`).

## 1.0.0-rc.1

The first public release candidate of Koloq: the language, its toolchain and its standard
library, on macOS, Linux and Windows.

- **The language**: classes, generics, interfaces, closures, pattern matching, exceptions,
  and actors -- messages, futures, supervision, timers, frozen values shared without a copy,
  actors across nodes.
- **The toolchain**: `kqc` compiles `.kq` sources to `.kqx` programs and `.kqs` libraries,
  `kqvm` runs them; `koloq` builds, tests, documents and publishes packages (`koloq.toml`),
  `kqapp` installs and runs packaged programs; `kqdoc`, `kqlsp`, `kqdbg` (with a DAP adapter),
  `kqrepl`, `kqprof`, `kqmcp`, and the assembler, linker and disassembler `kqa`, `kql`,
  `kqdis`.
- **The standard library**: text and Unicode, collections, I/O and files, processes and
  signals, time and dates, encodings (JSON, TOML, YAML, XML, CSV, Markdown...), networking
  (TCP/UDP, HTTP, TLS, WebSocket, DNS, mail), cryptography, compression, databases, a
  terminal UI, and a client and server for language models and MCP.
- **Documentation**: the language guide, the reference of every module, and the formats of
  the files the toolchain writes.
