# 142. Compilation Policies

A compilation policy is a file of rules that refuse some uses in your sources: importing a
module, naming a type, calling a function or a method. A company forbids its developers a
logger, a team keeps its code off the network, a profile of the standard library limits
what a kind of package may use. You give the compiler the policy; a use it refuses is an
error, with the policy's reason and what to use instead. Without a policy, nothing changes.

The rules are specified in [chapter 16 of the specification](../spec/16-policies.md).

## 142.1 A first policy

A policy is a TOML file named `<name>.policy.toml`:

```toml
format = 1
name   = "acme"
about  = "ACME's rules for its services"

[[code.rule]]
target  = "fs"
effect  = "deny"
message = "a service reads its files through acme.store"

[[code.rule]]
target  = "log"
effect  = "replace"
use     = "acme.log"
message = "the journal goes through acme.log"
```

Compile with it:

```text
$ kqc app.kq --policy acme.policy.toml --kqx app.kqx
./app.kq:3:8: error[KQC-E376]: `fs` is refused by the policy `acme`: a service reads its files through acme.store
./app.kq:4:8: error[KQC-E376]: `log` is refused by the policy `acme`: the journal goes through acme.log
   help: use acme.log
```

`format` is `1`, `name` names the policy in the diagnostics. A mistake in the file is an
error of its own, `KQC-E377`, with the line:

```text
acme.policy.toml:6: error[KQC-E377]: unknown effect "forbid" (allow, deny, host, replace)
```

## 142.2 Targets and effects

A rule's `target` names:

| target | what it names |
|---|---|
| `fs`, `net.http` | a module, a sub-module, and every declaration in it |
| `log.FileSink` | a type of a module |
| `lang.ffi.load` | a function |
| `io.file.File.write` | a method |
| `string.find` | a method a library adds to a type of the language |
| `net.*` | a module and every module under it |

Its `effect` is `allow`, `host` (permitted: the host serves it), `deny` or `replace`. A
refusal needs a `message`; `replace` needs `use`, which `deny` may give too.

**The most precise rule wins.** With these two rules, `log.info` is permitted and
`log.FileSink` refused, where it is written:

```toml
[[code.rule]]
target = "log"
effect = "host"

[[code.rule]]
target  = "log.FileSink"
effect  = "deny"
message = "write with log: the entry goes to the journal"
use     = "log"
```

```text
./app.kq:7:15: error[KQC-E376]: `log.FileSink` is refused by the policy `hostp`: write with log: the entry goes to the journal
   help: use log
```

A rule on `fs` covers `fs.exists` and every other declaration of `fs`, not the module
`fs.temp`; `fs.*` covers both.

## 142.3 A list of permissions

`default = "deny"` turns the policy into a list of what is permitted: a module no rule names
is refused.

```toml
format = 1
name   = "closed"

[code]
default = "deny"
deduce  = true

[[code.rule]]
target = "io"
effect = "allow"

[[code.rule]]
target  = "fs"
effect  = "deny"
message = "no files"
```

A list of permissions cannot name every library in the world. With `deduce = true`, a
module no rule names is judged by what it imports: permitted when everything it imports
is, refused otherwise, and the error names the chain:

```text
./app.kq:5:8: error[KQC-E376]: `zcache` is refused by the policy `closed`: app imports zcache, which imports fs: no files
```

A module a rule permits (`allow`, `host`) stops the deduction: what it imports is not
judged. That is how a policy permits `log`, which writes through `io` itself.

## 142.4 Exceptions, and several policies

A rule's `exceptions` lists modules it does not apply to. The company's own logger may
import `log`:

```toml
[[code.rule]]
target     = "log"
effect     = "replace"
use        = "acme.log"
message    = "the journal goes through acme.log"
exceptions = ["acme.log"]
```

Several policies apply together: a use is refused as soon as one of them refuses it, and
no policy permits what another refuses.

```text
$ kqc app.kq --policy acme.policy.toml --policy team.policy.toml --kqx app.kqx
```

## 142.5 Giving the policies

| how | what |
|---|---|
| `kqc --policy <file>` | a policy file; repeatable |
| `KOLOQ_POLICY` | policy files, separated like `KOLOQ_LIB_DIR` (`:`, `;` under Windows) |
| `kqc --policy-profile <name>` | a policy of the standard library, `<std>/policy/<name>.policy.toml` |

A build cached without a policy is compiled again under one: the objects depend on the
policies' names and contents.

Under `koloq`, a package names its policies in `koloq.toml`, and a machine in
`~/.koloq/config.toml`; `koloq` passes them to every compilation of the build, the
dependencies' included, and records them in `koloq.lock` and in the `.kqp` it packs:

```toml
[policy]
files    = ["policies/team.policy.toml"]   # relative to the package
profiles = ["playground"]                  # shipped with the standard library
```

A policy changed since the lock stops the build until `koloq lock` records it.
`KOLOQ_POLICY` is not passed on by `koloq`. Under a policy with rules on the code, a
dependency without sources (a `.kqp`, a global library) is refused unless every such policy
trusts it in `[[packages.binary]]` (the `koloq` specification, 2.17).

A policy may also say which packages the graph of dependencies may hold, in its
`[packages]`: the licenses allowed, the indexes and repositories, the signers, the packages
banned, the duplicates and the yanked versions. `koloq` judges every resolution by it, and
`koloq policy check` judges the lock, for a CI (the `koloq` specification, 2.18 and 6.36).

## 142.6 Rules on the language

A policy may also refuse notions of the language, whatever module the code uses: a module
`var`, a `pointer<T>`, and requirements on the classes derived from a type and on the
exported actor classes.

```toml
[[code.construction]]
name    = "module-var"
message = "no state outside the fields"

[[code.construction]]
name    = "nondeterministic-val-initializer"
message = "a module value is the same on every node"

[[code.type]]
name    = "pointer"
message = "a pointer does not travel"

[[code.derived]]
base                    = "acme.Entity"
portable-fields         = true
no-argument-constructor = true
exported                = true
message                 = "an entity is stored and rebuilt elsewhere"

[[code.exports]]
actor-classes-implement-actor-interface = true
message = "an exported actor answers through a contract"
```

```text
./app.kq:3:5: error[KQC-E376]: the module variable `counter` is refused by the policy `code`: no state outside the fields
./app.kq:9:8: error[KQC-E376]: the class `Line` is refused by the policy `code`: its constructor must be one, without arguments: an entity is stored and rebuilt elsewhere
```

`[[code.derived]]` requires, of every class derived from `base`: `portable-fields` (no field
holds what cannot be serialized, a `transient` field aside), `no-exclusive-fields` (no field
holds an `exclusive` object), `no-frozen-fields` (no field holds a `frozen` value, in it or
in what it holds: a frozen value is shared within a process, and does not sleep with its
holder), `implements-actor-interface`, `no-argument-constructor` (one
constructor, without arguments), `exported`. A `val` of a module is never refused: only a
`var`. The rules do not apply to a module the policy itself permits by a rule.

`nondeterministic-val-initializer` keeps a module `val` the same wherever the code runs: its
initializer may call only deterministic functions, whose result depends on their arguments
alone -- `math`, `text`, the methods of strings and arrays, the functions of the unit that
call only such functions. The compiler deduces it, and marks it in a library's metadata for
the code that imports it. `random`, `time.now()`, a module `var`, a function value, a method
a subclass may redefine are not.

```text
./app.kq:5:5: error[KQC-E376]: the module value `greeting` is refused by the policy `code`: its initializer calls `announce`: a module value is the same on every node
```

A literal, an operator, a map or an array written out are permitted. This is not the
deterministic mode of `kqvm --deterministic`, which replays a run from a seed: under it,
`random` and `time.now()` are reproducible, and still refused in a module `val`.

`int-to-pointer` names the cast of an integer to a pointer, which the language already
refuses.

## 142.7 Checking a policy

A misspelt target refuses nothing. When a unit imports a library a rule names, the
compiler warns about each target that names nothing in it (`KQC-W006`):

```text
./app.kq:4:8: warning[KQC-W006]: the target `log.FileSnk` of the policy `misspelt` (misspelt.policy.toml:5) names nothing in log
```

`--check-policy` checks every target of the policies at once against the libraries of the
library path, and compiles nothing:

```text
$ kqc --check-policy --policy misspelt.policy.toml
misspelt.policy.toml:5: error[KQC-E377]: `log.FileSnk` names nothing in log
```

## 142.8 The profile of Koloq Actor Mesh

The standard library ships one policy, `mesh`: what the code of a mobile package of
Koloq Actor Mesh may use. Each module of the library is permitted (it touches only the
actor's memory, the clock and randomness: `math`, `text`, `encoding.json`, `net.url`...),
served by the host (`log`, `datetime`, `locale`, `i18n`, `resources`), or refused (`fs`,
`io`, `net`, `os`, `process`...).

```text
$ kqc app.kq --policy-profile mesh --kqx app.kqx
./app.kq:5:8: error[KQC-E376]: `fs` is refused by the policy `mesh`: a mobile actor does not touch the file system
```

The file, `<std>/policy/mesh.policy.toml`, is the list. The build of the library checks
its targets, and that no library it permits keeps a module `var`.

## Limitations

- `--check-policy` and `KQC-W006` find a member of a type by its name, whatever its
  signature, and a method of a language type among the extensions of `stdext` only.
