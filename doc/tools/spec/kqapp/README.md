# `kqapp` specification

**Status: implemented (`T/kqp_run`, `T/kqp_install`, `T/kqp_download`, `T/kqp_auth`,
`T/kqp_trust`, `T/app_index`), the references of secrets (2.3, 3.5), the
index's paths and the official index's base (4.1, 4.2) included.** This specification defines what `kqapp`
does: the tool that installs, runs, updates, uninstalls and verifies a **Koloq
application** — a built package (`.kqp`) that has a program — on a machine that has the
Koloq runtime. Its user guide is the guide's chapter on `kqapp`; where the two disagree,
this specification is right.

`kqapp` is the tool for applications (`koloq` spec 6.12.2, 6.28 to 6.30 and 9.12 point
here): it runs and installs a built package without a project. `koloq` stays the development tool:
dependencies, builds, tests, `pack`, publishing, the index's checks, `verify-build`.
`kqdeploy`, a tool planned outside this toolchain, deploys services.

| Tool | For | Does |
|---|---|---|
| `koloq` | the developer | packages: dependencies, builds, tests, `pack`, `publish`, `index check`, `verify-build` |
| `kqapp` | the user of an application | install, run, list, update, rollback, uninstall, gc, export, image, verify, `info` |
| `kqdeploy` | operations | services, stages, secrets, several machines |

The formats `kqapp` reads are `koloq`'s, defined once in its specification and not
repeated here: the built package (`koloq` chapter 9: layout 9.2, `kqp.toml` 9.3, the ABI
identity 9.4, trust 9.7), the index (`koloq` 5.4), the declared variables (`koloq` 2.15),
downloading and credentials (`koloq` 5.7, 5.8), whom a built package must be signed by
(`koloq` 5.9), `~/.koloq/config.toml` (`koloq` 7.4, with one key more, 5.3 here).

| # | Chapter | Status |
|---|---|---|
| 1 | [Concepts and conventions](01-concepts.md): an application, the runtime, the home and the installation root, global options, output and exit statuses | implemented |
| 2 | [Commands](02-commands.md): `run`, `install`, `list`, `update`, `uninstall`, `verify`, `info`, `search`, `rollback`, `gc`, `export`, `image` | implemented |
| 3 | [Running an application](03-running.md): the VM, the environment, secrets, the VM's options, resources, C libraries, the launcher | implemented |
| 4 | [The index over HTTPS](04-index.md): the HTTPS view of an index, its base, the cache, offline | implemented |
| 5 | [Environment and files](05-environment.md): variables, `config.toml`, `install.toml`, the cache | implemented |

The implementation is the native `kqapp` (`toolchain/tools/kqapp`), on the library
module `kqtc.pkg.app` (what it shares with `koloq run`) and the modules of `kqtc.pkg`,
without the compiler, the linker nor the resolver, which keeps `kqapp.kqx` several times
smaller than `koloq.kqx` (their sizes vary by platform). The index over HTTPS is `kqtc.pkg.appindex`.
