# 129. `runtime`

`runtime` reads the actor runtime's files as the VM reads them: a program's
`runtime.toml` (the actor runtime's worker pools and `await` timeout) and the `.actor`
descriptors (how one actor class is supervised) — see chapters [43](43-lifecycle-timers.md) and [44](44-supervision-pools.md)
for what they mean. What a file is refused for, and the message, are the VM's: `koloq
build` checks a package's `runtime/` with this module, so a file it accepts is one the
VM uses at start or at spawn.

```koloq
import runtime
```

## 129.1 `runtime.toml`

```koloq no-check
runtime.read_runtime_config(path: string) -> RuntimeConfig   // also RuntimeConfig.read(path)
runtime.MAX_POOLS : int32                    // 32

cfg.call_wait_timeout_ms() -> int64          // 0: an `await` waits without limit
cfg.has_call_wait_timeout() -> bool
cfg.pool_names() -> array<string>            // the pools whose thread count is set
cfg.threads_for(pool: string) -> int64       // 0: the VM's default
cfg.source_path() -> string
```

The reading is strict, as at the start of a program: only `[runtime]` with
`call_wait_timeout`, and up to 32 `[runtime.pools.<name>]` with `threads` (1 to
2^31 − 1) and `type` (a string, descriptive only).

```koloq
import io.file

io.file.write_file("runtime.toml", "[runtime]\nbogus = 1\n")   // a key the VM does not know
try {
    var cfg : runtime.RuntimeConfig = runtime.read_runtime_config("runtime.toml")
    io.println("compute: {cfg.threads_for("compute")} threads")
} catch (e : runtime.RuntimeConfigException) {
    io.println(e.message)   // runtime.toml: line 2: unknown key 'bogus' in [runtime]
}
```

## 129.2 `.actor` descriptors

```koloq no-check
runtime.read_descriptor(path: string) -> Descriptor   // also Descriptor.read(path)

d.path() -> string               // the file
d.actor_class() -> string        // [actor].class without blanks around it: "workers.Listener"
d.declared_class() -> string     // [actor].class exactly as written
d.type_name() -> string          // the VM's type name: "workers_Listener"
d.actor_name() / d.pool() -> string
d.call_wait_timeout_ms() -> int64
d.strategy() -> string           // [supervision]: "one-for-one" by default
d.max_restarts() / d.within_ms() -> int64   // 3 and 60000 (one minute) by default
d.restart_policy() -> string     // [restart]: "always", "on-failure" (default), "never"
d.backoff() -> string            // "none" by default
d.initial_delay_ms() / d.max_delay_ms() -> int64
```

A descriptor is refused, as at spawn, when a line is not a section, a `key = value`, a
comment or blank; when it is not TOML; when `[actor].class` is missing; when a key the VM
reads holds a value it does not take (`[restart].policy` not one of the three,
`max_restarts` not an integer from 0 to 2^31 − 1, a string where a number goes or the
reverse). The accessors' defaults are those of an actor the file is silent about.

## 129.3 A directory

```koloq no-check
runtime.check_dir(dir: string) -> array<string>        // what the VM would report
runtime.read_dir(dir: string) -> array<Descriptor>     // its descriptors
```

A directory is read as the VM indexes `KOLOQ_RUNTIME_DIR` or a program's `runtime/`:
its entries in name order -- an `.actor` file, or a sub-directory one level down (a
package's; a hidden one is left out) whose `.actor` files come in its place, in name order
too: `indexer/indexer.actor` before `listener.actor`. `check_dir` gives the message of the first file
the VM cannot use, or one message per class declared twice (`class 'W' is declared twice:
a.actor and pkg/z.actor`), and an empty array when every descriptor can be used;
`read_dir` throws `RuntimeConfigException` with that message instead.

## 129.4 Limitations

- Two checks are stricter here than in the VM: a file that is not valid TOML, or not
  UTF-8, is refused by this module, while the VM, which reads the lines of the bytes as
  they are, would use it.
- A setting of another type than the VM uses (`name = 7`, `max_restarts = "5"`) is
  refused, as the VM refuses it at spawn.

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/actor_runtime/`](../demo/actor_runtime/):
- [`main.kq`](../demo/actor_runtime/src/main.kq)
- [`README.md`](../demo/actor_runtime/README.md)

---

Continue to [`encoding.ndjson`](130-encoding.ndjson.md).
