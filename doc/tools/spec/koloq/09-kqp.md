# 9. Built packages, `.kqp`

**Status: draft.**

A **built package** is a package as `koloq` builds it, in one archive ready to be
distributed: a file `<name>-<version>.kqp`. `koloq pack` makes it (6.25); a dependency or a
tool may come from one instead of its sources (2.4, 2.14). It is the unit developers
exchange; installing programs on machines, with their configuration, is `kqdeploy`'s,
which a `.kqp` may feed.

Bytecode is portable: one `.kqp` serves the six targets. There is one per version of a
package, profile and ABI identity (9.4), not one per platform.

## 9.1 What a `.kqp` holds

1. **The package alone, its whole perimeter.** A `.kqp` holds what the package itself
   produces, never its dependencies' libraries: those stay dependencies, which `koloq`
   resolves (9.5). Its perimeter is whole: its libraries, its resources, its actor
   descriptors, its manifest.
2. **A program is autonomous.** For each program the package builds (`"kqx"` in its
   `targets`), the `.kqp` holds what running it needs, as `<target>/<profile>/` holds it
   (7.2): the `.kqx`, the `.kqd` of every dynamic dependency of its graph, the resources
   and actor descriptors of every package of its graph, its `runtime.toml`. A program
   embeds its static libraries already, the standard library's included; it needs no
   resolution to run, so two programs never constrain each other's versions (3.8 rule 3).
   Only the standard library's data files (its resources: time zones, locale data) come
   from the toolchain (9.4).
2 bis. **An Actor Mesh package is autonomous too** (Actor Mesh 17.2): its package has a
   `[mesh]` table and builds one `.kqd`, which links the code of its whole graph and
   of the standard library it uses; the `.kqp` carries it under `mesh/` with the
   resources and actor descriptors of every package of its graph (9.2 rule 6). A node
   loads it alone: nothing of it is resolved.
3. **Out of scope**: the native libraries a package uses through `lang.ffi` (2.10
   `[native]`), which belong to each platform and are installed apart, as today; the
   global libraries (2.8), which a packed package may not import (6.25 step 2).

## 9.2 Layout

```
kqp.toml                      what the archive is (9.3) -- always the first entry
koloq.toml                    the package's manifest, as in its sources
lib/<name>.kqs                the library part: the package's own libraries
lib/<name>.kqd
resources/                    the package's own resources (2.10), as a dependent deploys
                              them under resources/<name>/
runtime/                    its own actor descriptors (7.3)
runtime-ref.toml              the Koloq Runtime its program runs on, with
                              `koloq pack --runtime` (9.15)
sbom.cdx.json                 its bill of materials, CycloneDX (9.14)
security.toml                 its security descriptor, when its sources have one
schema/<module>.json          the schema files of its actor interfaces, with
                              `schemas = true` (9.13)
bin/                          the program part, autonomous (9.1 rule 2), laid out as
  <program>.kqx               <target>/<profile>/:
  <dep>.kqd                     the dynamic libraries of its graph
  resources/<package>/          the resources of every package of its graph
  runtime/<package>/          their descriptors, and the program's runtime.toml
mesh/                    an Actor Mesh package, in place of lib/, resources/ and
  <name>.kqd                  runtime/ (rule 6): its .kqd, which links its graph,
  resources/<package>/          the resources of every package of its graph,
  runtime/<package>/          their actor descriptors
src/                          optional (6.25 --with-sources): the package's sources,
                              the files its kqsum2 counts (5.1)
README*, LICENSE*, CHANGELOG* the package root's files of these names, when present
```

1. `lib/` holds the kinds of library the package builds (`"kqs"`, `"kqd"`), with their
   documentation embedded (`--embed-docs`), so that the language server is useful without
   the sources. `bin/` exists only for a package that builds a program; `lib/`,
   `resources/` and `runtime/` only for one that builds a library.
2. **The archive** is a POSIX tar (ustar) compressed with gzip, and is **deterministic**:
   entries in code-point order of their paths, `kqp.toml` first; no directory entries;
   modification time 0, owner and group 0 with empty names, mode `0644` for every file
   (a `.kqx` is run by `kqvm`, not by the system); a path outside ASCII also written whole, in UTF-8,
   in a pax `path` record (typeflag `x`) before its entry, which every `tar` reads (the
   `tar` of Windows reads a bare ustar name in its own code page); a gzip header without name and with time
   0, at a fixed compression level. Two `pack` of the same tree with the same toolchain
   **on the same platform** give the same bytes, whatever the directory it is in and
   whatever the profile: the debug data name the source files relative to the package.
   Across platforms the content is the same -- the entries, `kqp.toml`,
   every file's bytes -- but the gzip stream is that of the VM's zlib, which may compress
   differently from one platform or zlib to another; what is compared to check a
   `.kqp` against its sources is its files, not the archive (9.7 rule 2).
3. **Its checksum** is the SHA-256 of the archive file, written `sha256:<64 hex>`. The
   lock, the index and a manifest name a `.kqp` by it.
4. A reader refuses an archive that holds anything but regular files, a path that is
   absolute, has a `..` component, a `\`, a `"` or a control character, two entries of
   one path, or a file but `kqp.sig` (9.7 rule 3) that `kqp.toml` does not list or whose
   SHA-256 differs from it: `<file>: not a valid .kqp: <reason>`.
5. **Readable without Koloq.** The archive stays a plain ustar tar in gzip, and `kqp.toml`
   a text whose `[[file]]` lines a shell reads: a `.kqp` can be unpacked and checked with
   `tar`, `gzip` and a SHA-256 tool alone, before any Koloq tool exists. A later `format`
   keeps this property.
6. **An Actor Mesh package** (9.1 rule 2 bis) has `targets = ["kqd"]`: its `.kqd` is
   `mesh/<name>.kqd`, and the resources and actor descriptors of each package of its
   graph, itself included, are under `mesh/resources/<package>/` and
   `mesh/runtime/<package>/`; it has no `lib/`, `resources/` or `runtime/`. `pack`
   refuses another target, `<name>: an Actor Mesh package builds one .kqd: targets =
   ["kqd"]`, and a dependency of its graph loaded as a `.kqd` of its own (`link =
   "dynamic"`, or one that builds no `.kqs`): `<name>: an Actor Mesh package links its whole
   graph into its .kqd, and <dep> would be loaded apart: link it statically`. The mark of
   the mode is the `[[policy]]` entry of the `mesh` profile (9.3 rule 4 ter), under the
   signature like the rest. *(`T/pack`: `test_a_mesh_package_is_autonomous`,
   `test_a_mesh_package_builds_one_kqd`, `test_a_mesh_package_links_its_whole_graph`.)*
7. **`security.toml`**, the security descriptor at the root of a package's sources
   (Actor Mesh A.3), is at the root of the archive for every package that has one, a
   contract as well as an Actor Mesh package, and `[contents].security` names it
   *(`T/pack`: `test_a_library_carries_its_security_descriptor`)*.

## 9.3 `kqp.toml`

```toml
format = 1

[package]
name     = "zlog"
version  = "1.4.0"
profile  = "release"
targets  = ["kqs", "kqx"]
programs = ["zlogcat"]
checksum = "kqsum2:ab…"

[toolchain]
version = "1.0.0-alpha.1"
build   = "1.0.0-alpha.1+b5"
abi     = "koloq-1.0.0-alpha.1"

[built-with]
packages = ["core 0.3.1", "json 1.1.0"]

[needs]
services = ["kam:shop.database"]
external = ["ext:pgsql"]

[contents]
sbom = "sbom.cdx.json"
schema = ["schema/zlog.json"]

[native]
sqlite3 = { version = ">=3.40", packages = ["sqlite"], system = { apt = "libsqlite3-0", brew = "sqlite" } }

[[env]]
name        = "DATABASE_URL"
package     = "sqlite"
description = "The database to connect to, as a URL"
required    = true
secret      = true

[[file]]
path   = "bin/zlogcat.kqx"
sha256 = "…"
```

1. `format`: the schema, `1`.
2. `[package]`: `name`, `version`, `profile` (the profile it was built with, 9.6),
   `targets` (those of its manifest, by their names `kqx`, `kqs`, `kqd`; a reader takes
   `nxe`, `nxl`, `nxd`, which archives packed before build 34 wrote, as the same),
   `programs` (the names of the `.kqx` of `bin/`, sorted; `[]` for none) and `checksum`,
   the `kqsum2` of the sources it was built from (5.1), recorded even when the sources are
   not in the archive: it names them without revealing them, and ties the `.kqp` to the
   version an index or a lock records (9.5).
3. `[toolchain]`: `version`, the version of the toolchain that built it without build
   metadata (3.1); `build`, its full version (`1.0.0-alpha.1+b5`, `+b6.dev` for a tree's),
   which a rebuild needs (9.7 rule 2); `abi`, its ABI identity (9.4).
4. `[built-with]`: `packages`, the packages of its graph it was compiled against,
   `"<name> <version>"`, sorted. Informative: resolution does not impose them; what a
   library of the `.kqp` needs from them is the API its compatibility section records (9.5 rule 3, 9.9).
4 bis. `[contents]`, in this order: `mesh`, an Actor Mesh package's `.kqd`,
   `"mesh/<name>.kqd"` (9.2 rule 6); `schema`, the schema files it carries (9.13),
   sorted, absent when it carries none; `sbom`, its bill of materials, `"sbom.cdx.json"`
   (9.14), which every `.kqp` `pack` writes carries; `security`, `"security.toml"` (9.2
   rule 7). Each names an entry of the archive, else it is `not a valid .kqp: [contents].<key>
   names <path>, which it does not hold`.
4 ter. `[schemas]`: one key per configuration schema the build applied (2.19), its `sha256:`, absent
   without one. `[[policy]]`: the policies the build applied (2.17), as the lock writes them (4.2
   rule 5), sorted by name, absent without a policy; `kqp.sig` covers them, and
   `verify-build` applies them again (6.26 rule 6). `kqp.sig` covers `[schemas]` too, and
   `verify-build` compares it with the schemas of its toolchain (2.19 rule 6); they are not
   the schema files of 9.13, which `[contents]` lists. Any other unknown key makes the
   archive `not a valid .kqp: unknown key '<key>' in the top level of kqp.toml`.
4 quater. `[needs]`: what the package's descriptors (7.3 rule 5) need from where it is deployed:
   `services`, the `kam:` targets, and `external`, the `ext:` targets, each sorted, without
   repeats; absent when they name none. A deployment compares them with what it offers.
4 quinquies. `[[bus.actor]]`: reserved, beside `[needs]`, for a merged list of the names the
   package publishes on the bus, should the `#bus` annotation be adopted; its form is not set.
   `pack` never writes it. A reader accepts a top-level `bus` table that holds only `actor`,
   an array of tables, and ignores it: it reads none of its keys. Another key of `bus` makes
   the archive `not a valid .kqp: unknown key '<key>' in [bus] of kqp.toml`. An `actor` that
   is not an array of tables makes it `not a valid .kqp: [[bus.actor]] in kqp.toml is not an
   array of tables`.
5. `[native]`: the C libraries the programs of `bin/`, or whoever uses the library part (a
   provider of a service), need through `lang.ffi`, the union of the `[native]` tables
   (2.10) of the package's graph: each library with `version` (the requirement, `""` for presence only) and
   `packages`, the packages that declare it, sorted. Two requirements of one library are
   both kept, joined (`">=3.40, <4"`). `system`, when a package of the graph names system
   packages for it (2.10 rule 1): the name of each manager, the first package's in the
   graph's order when several name one. Absent when there is none. `kqapp` checks them
   before running, and gives the command that installs a missing one (`kqapp` 3.8).
6. `[[env]]` *(5 and 6 tested by `T/env_decl`)*: the environment variables the
   programs' graphs declare (2.15), one table per variable and declaring package, sorted
   by name then package, with `name`, `package`, `description`, and `type`, `required`,
   `secret`, `default` when the declaration has them. Two packages that declare one
   variable must agree on `type`, `required`, `secret` and `default`, else `pack` fails
   naming both: `DATABASE_URL: sqlite declares it required, store declares a default`.
   Their descriptions may differ: both are kept.
7. `[[file]]`: one table per other entry of the archive, in the order of the archive,
   with `path` and `sha256` (64 lowercase hex digits).
8. **What a shell reads** (9.2 rule 5): each `[[file]]` table is the line `[[file]]`,
   then `path = "<path>"`, then `sha256 = "<hex>"`, one key per line, in that order, with
   no other spacing; a path needs no TOML escape (9.2 rule 4), so the text between the
   quotes is the path itself.
9. The text is canonical: the same content always gives the same bytes. Another key is an
   error for a reader of the same `format`. *Until 1.0, the format changes in place, with
   no compatibility kept: an older archive is packed again.*

## 9.4 The ABI identity

1. The ABI identity names the bytecode a `.kqp` needs from the toolchain that runs or
   links it: the format of the binaries and the standard library's API.
2. **Before 1.0** it is `koloq-` and the identity the toolchain's binaries carry: its
   version without build metadata, then the revision of the binary formats
   (`koloq-1.0.0-beta.5+f4`; `VERSION`, `format`). A `.kqp` serves only a toolchain of the
   same identity: two builds of one version across a change of format are two identities.
3. **From the first release candidate** it is reduced, and its prefix is `koloq-`: the major
   version and the revision of the formats, then after `;` the version that built it
   (`koloq-1+f4;1.0.0-rc.1`). An identity under `koloq-` is then one of a beta, which such a
   toolchain does not use: the refusal adds `(a package of a beta, to be rebuilt)` after it. A toolchain accepts a `.kqp` of its own identity, or of the
   same part before `;` with a version not newer than its own, in SemVer 2.0 order (a
   pre-release comes before its version): every 1.x toolchain runs what an older 1.x built.
   A version that is not SemVer 2.0 is refused. The rule is the VM's (`kqvm --accepts-abi`),
   written once for the tools in `kqtc.abi`: the linker, `koloq` choosing or checking a
   `.kqp`, `kqapp` installing and running one.
4. A `.kqp` whose identity the toolchain does not accept is not used: a dependency from
   the index falls back to its sources (9.5 rule 2); one named by `kqp =` alone is an
   error: `zlog 1.4.0: built for koloq-1.0.0-alpha.1, this toolchain is koloq-1.0.0-alpha.2:
   take a .kqp built for it, or its sources`.
5. **The binaries carry it.** The header of every `.kqx`, `.kqs` and `.kqd` records the
   ABI identity of the toolchain that wrote it, and whatever reads one checks it: the
   linker for a library, the VM's loader for a program or a dynamic library. A binary of
   an identity it does not accept is refused, with both identities named:
   `zlogcat.kqx: built for koloq-1.0.0-alpha.1, this VM runs koloq-1.0.0-alpha.2`. A
   program taken out of a `.kqp`'s `bin/` and run by `kqvm` directly is thus checked as
   `koloq` would check it.

## 9.5 Using a `.kqp`

1. **Direct.** A dependency or a tool may name a `.kqp` instead of a source (2.4):
   `zlog = { kqp = "https://h/zlog-1.4.0.kqp", checksum = "sha256:…" }`, an `ssh://` URL
   (read over SFTP with the user's keys), an `oci://<registry>/<repository>:<tag>`
   reference or an OCI layout on disk, `oci-layout:<dir>:<tag>`, or a local
   file (`kqp = "../dist/zlog-1.4.0.kqp"`, relative to the package that declares it).
   A URL may have mirrors, `mirrors = ["https://…"]`, tried in order after it, all of
   the same bytes (2.4, 5.7 rule 7) *(`T/source_mirror`)*.
   Its name and version are those of its `kqp.toml`; the name must be the entry's.
   `koloq add --kqp` writes such an entry (6.3); `update` reads its archive again (6.6). A `.kqp`'s
   own dependencies may be `.kqp` too, named by their URL (6.25 step 2).
2. **From the index.** A version of the index may list `.kqp` beside its sources (5.4).
   Resolution is unchanged: it chooses versions from the index, as for any index
   dependency. At build time, for each package of the graph from the index, `koloq` takes
   a `.kqp` of that version whose ABI identity the toolchain accepts and whose profile
   fits (9.6), when there is one, instead of compiling its sources; `--from-source` (6.10)
   compiles them all. **The ABI is a dependency**: a version's
   built packages all have one ABI identity (5.4 rule 1). For a dependency, a version
   whose ABI is not accepted is compiled from its sources; for `kqapp`, which never
   compiles, the candidates are the versions whose built package has
   the runtime's ABI, and the highest is taken (`kqapp` 2.1 rule 3). The `.kqp`'s `[package].checksum` must equal the version's
   `kqsum2`: a `.kqp` of other sources is refused.
3. **Its dependencies** are those of its `koloq.toml`, resolved as any package's (3.3).
   **The versions resolved need not be those it was built with** (`[built-with]`): a
   compatible version (3.2) is enough, **provided its API is the one the library
   was compiled against** (9.9). Semantic versioning promises compatible sources; a
   compiled library also relies on what the compiler took from its dependencies (a
   struct's fields, an enum's values, a class's methods, a constant, a generic's body),
   which a compatible version may change. Before it uses the library part, `koloq`
   compares the compatibility section of the `.kqp`'s library with those of the
   dependencies resolved (9.9 rule 3). When one differs, the library part is not used: a
   package from the index is compiled from its sources, with a note; one named by `kqp =`
   alone is an error, naming the packages and the first declaration that differs:
   `zlog 1.4.0: compiled against another API of core 1.3.0 (struct core.Record changed)`.
4. **Only what is used is read.** A dependency uses the library part: `lib/`,
   `resources/`, `runtime/` take the place of what compiling its sources would have
   produced (6.11); nothing of it is compiled. A tool uses the program part only (9.1
   rule 2): it has no graph to resolve, and the lock records none (4.1); `exec` and the
   build steps run `bin/<tool>.kqx` (6.24 rule 6). A dependency on a package whose `.kqp`
   has no library part, or a tool whose `.kqp` has no program of its name, is an error,
   as for sources (2.4 rule 2, 2.14 rule 1). An Actor Mesh package's `.kqp` (9.2 rule 6) is
   never a dependency: a package reaches it through its contract (Actor Mesh 17.2 rule 1),
   `cart 1.5.0: an Actor Mesh package's .kqp is not a dependency: depend on its contract`
   *(`T/pack`: `test_a_mesh_kqp_is_not_a_dependency`)*.
5. **The store.** A `.kqp` is downloaded into `kqp/<name>/<version>-<h>.kqp` of the
   store (`<h>`: the first 16 hex digits of its SHA-256, 5.2), checked against the
   checksum expected (the manifest's, the lock's, or the index's) —
   `zlog 1.4.0: checksum mismatch: expected sha256:…, downloaded sha256:…`, nothing
   written — then unpacked into `kqp/<name>/<version>-<h>/` and checked (9.2 rule 4).
   Both are immutable, as the store's other entries. **The lock pins the archive**: a
   build takes the one of the checksum it records, from the store when it is there, even
   if the file it names has changed since; on a machine without it, the changed file is a
   mismatch, ``hint: the archive changed since it was locked: `koloq update zlog` takes
   the new one`` (a checksum written in the manifest is never overridden: no hint).
6. **Offline** (5.5), a `.kqp` is used when its store entry exists; a package named by
   `kqp` is otherwise taken from `vendor/` (6.17), a package of the index is compiled
   from its sources.

## 9.6 Profiles

1. `pack` builds with the `release` profile by default; `--profile <p>` (or `--debug`)
   packs another one, with its debug data. The file of a profile other than `release` is
   named `<name>-<version>-<profile>.kqp`.
2. A build takes, for a dependency from the index, the `.kqp` of its own profile when the
   index lists one, else the `release` one.

## 9.7 Trust


1. **Integrity**: a `.kqp` is checked against the SHA-256 the lock, the index or the
   manifest give (9.5 rule 5), and each of its files against `kqp.toml` (9.2 rule 4).
2. **Provenance by rebuilding.** Compilation is deterministic: the sources a `.kqp` names
   (`[package].checksum`), built with the same toolchain (`[toolchain].build`, 9.3 rule 3)
   and the same profile, give the same `lib/`, `bin/` and `mesh/`. `koloq verify-build` does it
   (6.26): it takes the sources from the archive's `src/` (`pack --with-sources`), else
   from the version of the index whose `kqsum2` they have, else from `--source <dir>`,
   packs them again in a work directory — without running its build steps, so that a
   rebuild never runs the package's tools (6.26 rule 4) — and compares each file of
   `lib/`, `bin/` and `mesh/` --
   the archives themselves are not compared (9.2 rule 2). A difference names the files;
   with another build of the toolchain than `[toolchain].build`, the command says so,
   since the difference may come from it.
3. **Provenance by signature**, for a package whose sources are not public. The publisher
   has an Ed25519 key pair (`koloq key new`, 6.27), kept in **PEM**: the private key as
   PKCS#8 (`-----BEGIN PRIVATE KEY-----`), the public key as SubjectPublicKeyInfo
   (`-----BEGIN PUBLIC KEY-----`), RFC 8410 -- the files OpenSSL reads and writes.
   `pack --sign <key>` (6.25) adds the entry `kqp.sig`, two PEM blocks: the signer's
   `PUBLIC KEY`, then a `SIGNATURE` block holding the 64 bytes of the Ed25519 signature of
   `kqp.toml`'s bytes. `kqp.toml` lists every other file with its SHA-256, so the
   signature covers the whole archive; and the archive can be checked without Koloq
   (9.2 rule 5): `openssl pkeyutl -verify -pubin -inkey <the PUBLIC KEY block> -rawin -in
   kqp.toml -sigfile <the SIGNATURE block, base64-decoded>`. `kqp.sig` is the only entry
   `kqp.toml` does not list (9.2 rule 4); it comes second in the archive. A key is written
   short where a file names one: `ed25519:<the 32 bytes of the public key, 64 hex>`.
4. **Who is trusted.** A signature alone proves nothing: the key must be the one expected.
   - A manifest's `kqp` source may give `signer = "ed25519:<hex>"` (2.4): the archive must
     carry a valid `kqp.sig` of that key.
   - An index's `[[versions.kqp]]` may give `signer` (5.4), written by `publish --kqp` for
     a signed archive: a build that takes it checks it.
   - **The first key seen is kept** (as SSH's `known_hosts`):
     the lock records the signer of a package's `.kqp` (`signer`, 4.1) -- of a `kqp`
     source when it is resolved, of a package of the index when its version's
     `[[versions.kqp]]` name one signer. From then on every `.kqp` of that package must be
     signed by that key, whatever the manifest or the index say later: `zlog 1.5.0: signed
     by ed25519:a1b2…, but koloq.lock trusts ed25519:3f9c… for zlog: if the publisher
     changed their key, `koloq update zlog` trusts the new one`. Only `update` replaces
     a recorded signer, and prints `note: zlog: now trusting ed25519:a1b2… (was
     ed25519:3f9c…)`. A compromised index cannot then swap a package's archive, checksum
     and key at once.
   - Without an expected or recorded signer, a `kqp.sig` is checked for validity (a
     damaged signature is an error) and its key printed by `kqapp verify`, nothing more.
   Errors: `zlog 1.4.0: not signed, but signer ed25519:3f9c… is expected`; `zlog 1.4.0:
   signed by ed25519:a1b2…, but ed25519:3f9c… is expected`; `zlog 1.4.0: kqp.sig does not
   verify: the archive was changed after it was signed`.
5. A tool runs code on the machine that builds: `koloq` names the tools a build runs
   before running them (2.14, 6.11), whether they come from sources or from a `.kqp`.

## 9.8 Hosting

`koloq` sends a `.kqp` to where it is hosted itself, then publishes its URL (6.16).

1. **Upload targets.** `--upload <target>` (6.15, 6.16) names one:
   - `github:<owner>/<repo>`: an asset of the GitHub release of the version's tag
     (`v<version>`, or `<subdir>/v<version>`, 5.3 rule 1), on `api.github.com`;
   - `github:<owner>/<repo>@<tag>`: the same, on the release of `<tag>`, for a project
     whose releases are not tagged by version (the toolchain's own: `b<N>`, 9.10).
   - `oci://<registry>/<repository>`, **without a tag nor a digest** (the tag is the
     version): pushed to that repository of an OCI registry, as 5.11 rule 7 says, its
     credentials those of 5.8 rule 7; the URL the index records is the address by tag,
     `oci://<registry>/<repository>:<version tag>`, so that it stays right when another
     build is added to the version's index (5.11 rule 3). With a tag: `--upload
     oci://ghcr.io/acme/zlog:1.4.0: the tag is the version: give
     oci://<registry>/<repository>`.
   An unknown kind is an error:
   `unknown upload target 'ftp:…': expected github:<owner>/<repo> or oci://<registry>/<repository>`.
2. **The default target.** When the package's repository (`--repo`, else `origin`) is on
   `github.com`, `release` and `publish` upload to `github:<owner>/<repo>` without
   `--upload`. Otherwise, without `--upload` or `--url`, they stop before writing the
   index: `<repo> is not on GitHub: name where the .kqp goes (--upload) or where it is
   hosted (--url)`.
3. **The credentials.** The token is `GH_TOKEN`, else `GITHUB_TOKEN`, else what
   `gh auth token` prints when `gh` is on the `PATH`; without one, the command fails
   before sending anything: `github:acme/zlog: no token: set GH_TOKEN, or log in with gh
   auth login`. The token is never printed, written to a file, nor passed on a command
   line.
4. **GitHub steps.** The release of the tag is looked up; when there is none, it is
   created on that tag, named `<name> <version>`, neither draft nor pre-release (unless
   the version is a pre-release). An asset of the archive's file name that holds the same
   bytes is kept as it is; one with other bytes is an error, never replaced:
   `github:acme/zlog: release v1.4.0 already has zlog-1.4.0.kqp, with other bytes`.
   Otherwise the archive is uploaded. The URL the index records is the asset's download
   URL (`https://github.com/<owner>/<repo>/releases/download/<tag>/<file>`), checked
   then as 6.16 checks any URL.
5. **Downloading from a private repository.** For a URL of a GitHub release asset,
   `koloq` sends the token of rule 3 when there is one, through the API; without one, a
   refused download says so: `zlog 1.4.0: https://github.com/…: not found (a private
   repository needs a token: GH_TOKEN, or gh auth login)`.
6. The network is used whatever `--offline` says, as for `--push` (5.5).
7. **Any HTTPS host.** A built package may be
   hosted anywhere HTTPS reaches (`--url`, 6.16); its credentials are those of 5.8. An
   index lists the original and its mirrors in `urls` (5.4 rule 1); the official index
   mirrors every archive when it is published (5.10 rule 5).

## 9.9 API fingerprints

Fingerprints hold for every library, not only those of a `.kqp`. They are the
**compatibility section** (`COMPAT`) of each binary, which `doc/format/compat.md` defines:
this chapter says what `koloq` does with them.

1. **What it covers.** A binary's section says what it **offers** -- its package's
   identity, and each declaration it exports with its **ABI fingerprint**: its functions,
   globals, constants and types, and their members (fields, methods, constructors,
   operators, enum values), each an entry of its own -- and what it **depends on**: for each
   library it was compiled against, each declaration of it the binary uses, with the
   fingerprint it had then (`compat.md` §2). A fingerprint covers the declaration as the
   binary declares it: a function's signature, its default values and which of its
   parameters are `var`; a struct's fields; a class's shape (its parents, its fields that
   are not `static`, its virtual methods in order); a global's type and its `val` or `var`;
   a constant's value (`compat.md` §3). What belongs to a language only -- an alias, a
   generic, the interfaces an extension adds -- is not in it: the compiler checks those in
   the metadata when it compiles again.
2. **What changes it.** A change to a declaration or a member the binary uses, as listed
   above. Adding declarations, or changing one the binary does not use, does not: a library
   compiled against `core 1.1.0` stays usable with a `core 1.3.0` that only added to it.
   **Adding a member** that is not part of a shape -- a method that is not virtual, a
   constructor, an overload, a value at the end of an enum, a `static` member -- refuses
   nothing; adding a field or a virtual method to a class changes its shape, and the
   message names the class.
3. **Who checks it.** Each declaration of the `depends` that names a library must be in
   that library's `offers` with the same fingerprint; the first that is not is named, gone
   or changed, by its source's name (`compat.md` §2: `core.make`, `core.Record.level`):
   - the linker, `kqc` and `kql` alike, when it links a library in or links against a
     dynamic one (`compat.md` §4.1, `KQL-E004`); and a dynamic library against the static
     libraries the program links in, of the same module (`linked`): `KQL-E004: extb.kqd
     links \`basea\` 1.2.0, the link links \`basea\` 1.3.0: two versions: rebuild one
     against the other`;
   - the VM's loader, when it loads a dynamic library, both ways (`compat.md` §4.2 and §4.3,
     `KQVM-E201`, `KQVM-E202`);
   - `koloq`, before it uses a `.kqp`'s library part (9.5 rule 3): the section of the
     `.kqp`'s library against those of the libraries of its dependencies resolved, found
     beside it then in the build's library directories (`<module>.kqs`, else
     `<module>.kqd`), so that the error names packages rather than files.
   A difference is an error, never a warning. `koloq` names each binary by the package and
   version its section records, by its module's name when it records none: `zlog 1.4.0:
   compiled against another API of core 1.3.0 (struct core.Record changed)`, `(core.make is
   gone)`. A library not found, or a binary without the section, is not checked. This is the
   only check of an API in the toolchain: the `api_data` records of the metadata
   (`doc/format/kqo.md`) are written for the documentation tools and the API index, and no
   check reads them.
   > **Deviation.** The linker checks every link, `koloq`'s builds included, but names
   > the modules (`KQL-E004: zlog was compiled against another API of core (...): rebuild
   > zlog`), not the packages.
4. **Sources are never refused.** A package compiled from its sources against the
   versions resolved has the fingerprints of those versions: the check cannot fail. It
   protects what was compiled elsewhere or earlier: a `.kqp`, a `.kqs` of the global
   libraries (2.8), a `.kqd` deployed beside a program.

## 9.10 The toolchain's own `.kqp`

1. **Every tool of a published build is a `.kqp`.** Each tool of the toolchain is a
   package (`toolchain/tools/<tool>`) that builds programs only; `pack` makes it into
   `<tool>-<version>-debug.kqp`, the program part alone (9.1 rule 2), in the profile the
   toolchain is installed in, and the program inside is the installed one byte for byte
   (checked). A published build `b<N>` carries the fourteen tools that way, beside the
   native VM of each platform: `build/seed.sh pack <dir>` makes them for a build
   published by hand, `build/dist.sh` for the release pipeline. `kqapp` installs
   them.
2. **The seed** is three of these packages: those of `kqc`, `kqa` and `kql`.
   `build/seed.txt` names them (`repo`, `tag`, `format = kqp`, `asset.<tool>`) with
   their SHA-256; `build/seed.sh fetch` takes them from a cache, else downloads them,
   checks their SHA-256 without any Koloq tool, and gives the directory of the three
   programs, which the build runs on the C VM to compile the standard library and then
   the tree's own tools. Before it packs them, `seed.sh pack <dir>` builds the tree's
   `kqtc`, `kqc`, `kqa` and `kql` with the installed `kqc` (stage 2), then again with the
   packed `kqc` on the tree's VM (stage 3); the two must give the same bytes. Anyone can
   rebuild them from the tag's sources the same way and compare the programs. (The
   builds published before `b18` carried the seed as one archive,
   `koloq-seed-b<N>.tar.gz`, which `seed.txt` can still name.)
3. **The VM of the tree must accept the seed's bytecode format**: `kqvm` reads the format's
   version in a program's header and refuses another. A change of the binary format
   therefore publishes a new seed in the same push. Across a change the published seed
   cannot follow, the build gives it what it needs (a source rewritten for its assembler,
   say) until `seed.txt` names a seed packed by the new tree (`seed.sh pack`: stage 3 =
   stage 2), published, and the build drops the bridge.
4. **Not for the toolchain's own build.** Building Koloq compiles the standard library
   and `kqtc` from the tree's sources with the tree's compiler, and the selfhost check
   compares the bytes: neither is taken from a `.kqp`. A shared build cache of `.kqp`
   (not before v1.0) may serve the CI then, keyed so that a change of the
   sources or of the compiler misses it.
5. **Open: the version of the tool packages.** They carry the toolchain's version
   without its build number, so two builds would pack the same file name; a release `b<N>`
   holds them apart, an index would not ("never published twice"). To decide before the
   tools go through an index: the build number in the package version, or only
   published builds in the index.

## 9.11 What a `.kqp` reveals

*(measured on the archives `koloq pack` makes)*

A `.kqp` without `--with-sources` does not hold the text of the sources, but it is **not a
closed distribution**: its libraries hold nearly all of their structure.

1. **Always there**, in either profile: the names of every function and method (private
   ones too, in the symbols), the names and types of their parameters and local variables,
   the fields, enum members and types, string literals, the values of constants put in the
   code; `kqdis` reads them back with the control flow.
2. **The source of the generics** an archive exports: an importer compiles their bodies
   again (`generic_data`). The `release` profile writes each of their comments as blanks,
   line ends kept, so that an error in a body keeps its line; the `debug` profile keeps
   them as written.
3. **The documentation of the exported API** (signatures, doc comments, line numbers),
   unless the package sets `embed_docs = false` (2.2); never that of private declarations.
4. **The `debug` profile adds** the line of each instruction, the source files' names,
   relative to the package (9.2 rule 2), and the comments of the generics; no other
   source text.
5. **Never there**: comments outside the generics (in `release`, none at all), the text of non-generic code, the names
   of private constants, an absolute path or an account's name (9.2 rule 2).
6. **The archive itself** holds the package's `koloq.toml`, the versions it was built with
   (`[built-with]`) and the `kqsum2` of its sources (9.3), which a dependent needs.

*(implemented: `pack` (6.25); the `kqp` source (2.4, 4.1, 5.2, 6.3, 6.6,
6.8, 6.17, 9.5); the index, the upload to GitHub, `release --pack`,
`--from-source` (5.4, 6.10, 6.15, 6.16, 9.5 rule 2, 9.8); tools from a `.kqp`, named
by `kqp` or from the index (2.14, 9.5 rule 4); trust -- signatures, keys,
`verify`, the signer the lock keeps (4.1, 6.26, 6.27, 9.7) -- tested by
`tests/pkg/programs/pack.kq`, `kqp_dependency.kq`, `kqp_tools.kq`, `kqp_trust.kq`,
`kqp_publish.kq` (GitHub: a local stand-in) and `toolchain/tests/pkg/kqp_test.kq`,
`github_test.kq`, `signing_test.kq`. A
built package with no library part is not resolved further: its graph is in its `bin/`.
Not covered by the tests: a download from a private
repository through the API (9.8 rule 5) is written but checked against GitHub itself only
by hand. The fingerprints (9.9) and the identity in the headers (9.4 rule 5) are outside
this list)*

## 9.12 Running a built package: `kqapp`

How a program of a built package runs — the runtime, the VM, the environment, secrets, the VM's options,
resources, C libraries, the launcher — is `kqapp`'s (`kqapp` spec chapter 3), the tool
that installs and runs applications; the runtime is `kqvm`, `kqapp` and the standard library's data. The
launching point applies the declared variables (2.15) the same way for `koloq run`
(6.12.1).

## 9.13 Schema files

1. **On demand.** A package with `schemas = true` in its `[package]` (2.2) has, for each
   module of its library that exports an `actor interface`, a schema file
   `schema/<module>.json`: `build` writes it beside the library
   (`target/<profile>/schema/`), `pack` puts it in the `.kqp` and lists it in `[contents]`
   (9.3). A package that sets the key and exports no actor interface gets a warning,
   `warning: <name>: schemas = true, but it exports no actor interface: no schema file`, and
   no file. Without the key nothing is written; `ai.tool_specs` on a missing file raises an
   error that says to add it.
2. **Made without running anything.** The file is read from the library's metadata -- its
   declarations, and the documentation it embeds (`schemas` embeds it) -- never by running
   code of the package. It is not in the binaries.
3. **Its form** (format 1):
   ```json
   {"format": 1, "module": "media", "interfaces": [
     {"name": "media.Player", "messages": [
       {"name": "play", "description": "Starts the track.",
        "input": {"type": "object", "properties": {"track": {"type": "string"}}, "required": ["track"]},
        "output": {"type": "boolean"}, "read_only": false, "destructive": true}]}]}
   ```
   One entry per exported actor interface of the module, by its qualified name; one message
   per public method that is not a signal, in the order of the interface: its name, its
   description (the summary of its doc comment, then its description), the JSON schema of its
   arguments (an object; a parameter whose default value the metadata records is not required -- they do not record those of an actor interface's messages, whose parameters are then all required), of its result
   (`output`, absent for a message that returns nothing), and its marks from its `@effect`
   tag: `read_only`, `destructive` (a message without `@effect read-only` is destructive), and
   `may_repeat: true` with `@effect may-repeat` (doing it again is safe: a caller may retry
   it).
4. **The types**: `bool` a boolean; the integers up to 32 bits an
   integer; `int64` and `uint64` a string of decimal digits (`pattern`); `float32`, `float64` a
   number; `char`, `string` a string; `array<uint8>` a Base64 string (`contentEncoding`);
   another array a list (`items`); a tuple a list of fixed length (`prefixItems`); a map with
   text keys an object (`additionalProperties`), another map a list of pairs; a struct, a class
   of the module an object of its fields (not `static`, not `transient`); an enum a string, the
   member's name (`enum`); a variant a `oneOf` of objects `{"case", "value"}`; a reference to
   an actor a string, its URL; `bigint.BigInt` and `decimal.Decimal` a decimal string. A type of
   another module is named in a `description`, its schema being that module's.

## 9.14 The bill of materials

1. **Every `.kqp` carries one**: `sbom.cdx.json` at its root,
   listed by `[contents].sbom` (9.3) and by a `[[file]]` like any entry. It is a
   **CycloneDX 1.6** document in JSON, indented by two spaces, made by `pack` from the lock
   and the packages' manifests, without running anything.
2. **Deterministic**: no timestamp; `serialNumber` is `urn:uuid:` and a name-based UUID
   (version 5 layout) from the SHA-256 of the document without it. The same package built
   the same way gives the same bytes (9.2 rule 2).
3. **What it holds**:
   - `metadata.tools`: `koloq` and its version;
   - `metadata.component`: the package (`type` `application` when it has a program, else
     `library`), its `name`, `version`, `purl`, `licenses` (its manifest's `license`, as an
     SPDX `expression`), and as its `components` each library and program of the archive
     (`type` `file`, `name` its path, `hashes` its SHA-256);
   - `components`: each package of `[built-with]`, then the standard library of the
     toolchain (`name` `std`, the toolchain's version, `MIT OR Apache-2.0`), each with
     `name`, `version`, `purl`, `licenses` when its manifest declares one,
     `externalReferences` from its lock entry (`vcs` for a `git+` source, `distribution`
     for a `.kqp`, `other` for its index), and its `kqsum2` as the property `koloq:kqsum2`
     (CycloneDX has no such hash algorithm);
   - `dependencies`: for the package and each component, what it depends on, from the lock;
     every package depends on the standard library.
4. **`purl`**: `pkg:generic/<name>@<version>`, as no `purl` type exists for Koloq yet; one
   may be asked for after 1.0. `bom-ref` is the `purl` (`#<path>` added for a file).
5. **Read by `kqapp`**: `verify` prints `SBOM: <n> components, licenses: …` and refuses an
   archive whose bill names another graph than `[built-with]`; `info --sbom` prints it
   whole (`kqapp` 2.7, 2.8).

**Tested by** `T/pack` (`test_the_kqp_carries_an_sbom`: the entry, `[contents]`, its form,
`kqapp verify` and `info --sbom`), `NT/sbom_openrpc_test.kq` (determinism, the serial number,
read back, a graph that differs).

## 9.15 The Runtime a program runs on

1. **On demand.** `koloq pack --runtime <SHA256SUMS>` (6.25) adds `runtime-ref.toml` at the
   root of the archive of a package that builds a program: the Koloq Runtime (`kqvm`,
   `kqapp`, the standard library's data) it was built for, and where to get it. Whoever
   installs the program can then install that Runtime with it. A package without a
   program has none.
2. **Covered by the signature.** It is an entry like any other: listed by a `[[file]]` of
   `kqp.toml` with its SHA-256 (9.3), so `kqp.sig` covers it (9.7 rule 3). No other key of
   `kqp.toml` names it, and the format stays 1: a reader that knows nothing of it accepts
   the archive.
3. **Its form**, TOML:

   ```toml
   format = 1

   [runtime]
   version = "1.0.0-rc.2"
   build = "1.0.0-rc.2+b37"
   abi = "koloq-1.0.0-rc.2+f9"
   source = "github:koloq-lang/koloq@b37"

   [[archive]]
   target = "linux-x86_64"
   file = "koloq-runtime-1.0.0-rc.2-linux-x86_64.tar.gz"
   sha256 = "<64 lowercase hex digits>"
   ```

   - `[runtime]`: the toolchain's `version` and `build`, as `[toolchain]` (9.3), the ABI
     identity of its binaries `abi` (9.4), and `source`, where its archives are published:
     `github:<owner>/<repo>@<tag>` (the release's assets), or an `https://` or `file://`
     (a mirror on the installing machine) URL each file
     name is appended to.
   - one `[[archive]]` per target, sorted by target: the `target` (`macos-universal`,
     `linux-x86_64`, `linux-arm64-musl`, `windows-x86_64`…, as `build/dist.sh` names it),
     the archive's `file` name and its `sha256`.

   The archives are those of the release's `SHA256SUMS` named
   `koloq-runtime-<version>-<target>.tar.gz` or `.zip`, `<version>` the toolchain's
   without `+` (`1.0.0-rc.2` for a published build, `1.0.0-rc.2-b38.dev` between two);
   the release's other files are left out.
4. **Read strictly.** An unknown key, a `format` other than 1, a missing key, a `source`
   of another form, a target other than lowercase letters, digits, `_` and `-`, a `file`
   holding `/` or `\`, or starting with `.`, a SHA-256 other than 64 lowercase hex digits, or a target named
   twice makes it invalid (`<archive>: not a valid runtime-ref.toml: …`).
5. **Deterministic**: the same toolchain, `SHA256SUMS` and source give the same bytes
   (9.2 rule 2).

**Tested by** `T/pack` (`test_a_program_names_its_runtime`: the entry and its `[[file]]`,
its text, the archives kept and left out, the refusals), `NT/runtime_ref_test.kq` (reading
it back, each refusal).
