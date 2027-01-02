# Appendix J — kqapp (Installing and Running Applications)

> **Status (2026-11-05):** works — `run`, `install`, `list`, `update`, `uninstall`,
> `verify`, `info`, `search`, and indexes read over HTTPS without `git`. The
> specification is
> [`doc/tools/spec/kqapp`](../../tools/spec/kqapp/README.md).

**kqapp** installs and runs **Koloq applications**: programs someone built and packed
into a `.kqp` archive. You do not need the compiler, a project or `git` for it — only the
Koloq runtime. kqapp:

- **runs** an application once, from a file, a URL, a GitHub release or a package index;
- **installs** its programs as your own commands, with the settings you give them;
- **lists**, **updates** and **uninstalls** what you installed;
- **checks** an archive before you trust it: who signed it, what it needs.

Three tools share the work, each for its own reader:

| Tool | For | Does |
|---|---|---|
| `koloq` | the developer | builds, tests, packs and publishes packages ([Appendix G](appendix-g-koloq.md)) |
| `kqapp` | whoever uses an application | installs and runs it (this appendix) |
| `kqdeploy` | operations | deploys services: stages, secrets, several machines (a tool planned outside this toolchain) |

Contents:

- [J.1 Tutorial: install an application and run it](#j1-tutorial-install-an-application-and-run-it)
- [J.2 Concepts](#j2-concepts)
- [J.3 Running an application once](#j3-running-an-application-once)
- [J.4 Installing, updating, uninstalling](#j4-installing-updating-uninstalling)
- [J.5 Before you trust an application: `search`, `info` and `verify`](#j5-before-you-trust-an-application-search-info-and-verify)
- [J.6 Package indexes, public and private](#j6-package-indexes-public-and-private)
- [J.7 Command reference](#j7-command-reference)
- [J.8 Environment variables and files](#j8-environment-variables-and-files)
- [J.9 Troubleshooting](#j9-troubleshooting)
- [J.10 Limitations](#j10-limitations)

---

## J.1 Tutorial: install an application and run it

`zlog` is a log viewer published on an index your company runs, `acme`. Its program is
`zlogcat`.

**1. Tell kqapp where the index is**, once per machine, in `~/.koloq/config.toml`:

```toml
format = 1

[index.acme]
http              = "https://koloq-index.acme.com/"
require-signature = true
signers           = ["ed25519:3f9c…"]
```

`require-signature` makes kqapp refuse any archive from `acme` that one of those keys did
not sign.

**2. Look before installing:**

```
$ kqapp info zlog --index acme
zlog
  1.4.3  release  koloq-1.0.0-beta.2  signed ed25519:3f9c…
  1.4.0  (for koloq-1.0.0-beta.1)
zlog 1.4.3: A colour log viewer that follows files
  programs: zlogcat
  ZLOG_LEVEL  optional, default "info"  The log level: debug, info, warn, error [zlog]
```

**3. Try it once**, without installing anything:

```
$ kqapp run zlog --index acme -- --follow app.log
```

**4. Install it** with the level you want:

```
$ kqapp install zlog@1.4 --index acme --env ZLOG_LEVEL=debug
   Installed zlog 1.4.3 -> ~/.koloq/installs/zlog/1.4.3-7d21…
   zlogcat  ~/.koloq/bin/zlogcat
note: add ~/.koloq/bin to your PATH
$ zlogcat --follow app.log
```

**5. Later**, see what changed and update:

```
$ kqapp list
zlog 1.4.3  zlogcat  (sha256:7d21…)  -> 1.4.5 available
$ kqapp update
     Updated zlog 1.4.3 -> 1.4.5
```

---

## J.2 Concepts

**An application** is a `.kqp` that has a program — a package built with
`targets = ["kqx"]`. kqapp refuses a library, which is a dependency for `koloq`:

```
kqapp: error: zlog-core 1.4.0: a library, not an application: kqapp installs and runs programs (a package whose targets hold "kqx"); a library is a dependency, for koloq
```

A package that builds both a library and a program is an application too: kqapp takes its
programs.

**The runtime is enough.** A program embeds its standard library, so running it needs
`kqvm`, `kqapp` and the standard library's data files — not `kqc`, not `koloq`, not `git`.
The archive must be built for your runtime: its ABI identity must be your `kqvm`'s
(`kqvm --abi`), and kqapp checks it before running or installing.

**Nothing is compiled, nothing is resolved.** The archive runs as it was built, with the
libraries it carries.

**Trust.** An application runs code on your machine. A file is trusted because you chose
it (kqapp prints its SHA-256); a URL or a GitHub release needs `--checksum` or
`--signer`; an index gives the checksum of each archive, and your `config.toml` may
require a signature for everything from that index.

**Where things go.** kqapp keeps what it downloads in your home, `~/.koloq` (`--home`,
`KOLOQ_HOME`), and installs into `~/.koloq/installs/` with launchers in `~/.koloq/bin/`
(`--root`, `KOLOQ_INSTALL_ROOT`). It never edits your `PATH` or your shell's files.

---

## J.3 Running an application once

```bash
$ kqapp run zlog@1.4 --index acme -- --follow app.log    # the highest 1.4.x
$ kqapp run ./zlog-1.4.0.kqp -- app.log                   # a file
$ kqapp run github:acme/zlog@v1.4.0 --signer ed25519:3f9c… -- app.log
$ kqapp run https://dl.acme.com/zlog-1.4.0.kqp --checksum sha256:7d21… -- app.log
$ kqapp run ssh://build-01/srv/dist/zlog-1.4.0.kqp --checksum sha256:7d21… -- app.log
$ kqapp run oci://ghcr.io/acme/zlog:1.4.0 --signer ed25519:3f9c… -- app.log
$ kqapp run oci-layout:/srv/offline/koloq:zlog-1.4.0 -- app.log   # an OCI layout on disk
```

An `ssh://` URL names a file on a machine you reach over SSH (`ssh://[user@]host[:port]/path`;
`/~/` for your home there): kqapp copies it with your `sftp`, your keys and your agent (J.6).
Ending with `/`, it names a delivery folder, which follows new versions (J.4).

An `oci://<registry>/<repository>:<version>` address names the archive in an OCI registry,
where your team keeps its container images: kqapp takes the build for your runtime and
`--profile` (`release` by default), logs in with your `docker login` or an `[auth]` entry,
and checks the archive as any other: the registry is only where it is kept. An
`oci-layout:<dir>:<tag>` address reads the same from a directory, without a network
(`koloq pack --oci-layout` writes one; J.4 for a recipe with a registry on your machine).

Everything after `--` (or after the first argument that is not kqapp's) goes to the
program. When the package has several programs, `--program` picks one.

**What the run looks like.** The program runs in your directory, with your terminal, and
its status is the command's. kqapp starts from your environment, then:

1. removes `KOLOQ_RESOURCE_PATH`, `KOLOQ_RUNTIME_DIR`, `KOLOQ_RUNTIME_CONFIG` and
   `KOLOQ_LIB_DIR`, which a development shell may hold for another program;
2. leaves `KOLOQ_STD_LIB` alone: the program carries its standard library, and the VM finds
   its own data files;
3. leaves `KOLOQ_DATA_HOME` alone: the program keeps its data where an application does
   (`--data <dir>`, or `--temp-data` for a throw-away directory);
4. adds `--env-file <file>`, then `--env NAME=VALUE`;
5. gives the variables the application declares their defaults, then stops if a required
   one is still missing:

   ```
   kqapp: error: notes 1.0.0: needs DATABASE_URL (sqlite: The database to connect to, as a URL): set it, or --env DATABASE_URL=…
   ```

A **secret** variable is never shown. `--heap-size` sets the program's heap (smaller than
it declares too: see "The heap of a program" in J.4); `--stack-size` and `--workers` give
it more than it declares, never less. The C libraries it uses are looked for
first; each missing one is named, with the command that installs it (see below).

**Under a memory limit** (`ulimit -v`, a container), the heap is reserved first and each
worker thread then reserves its stack and a malloc arena. A heap that fits alone can leave
too little for the threads: the VM stops with `KQVM-E307 failed to start the actor
scheduler: the system refused a thread (EAGAIN, …)`. Give a smaller `--heap-size`, or fewer
threads with `--workers N` (`--workers 2` for instance).

**For an editor or a debugger**, `--print` shows how kqapp would run the program instead
of running it; `--print --json` writes it as an object (the VM, its options, the program,
its arguments, the variables, a secret as `<secret>`). The VS Code extension uses it to
debug an application.

---

## J.4 Installing, updating, uninstalling

```bash
$ kqapp install zlog@1.4 --index acme --env ZLOG_LEVEL=debug
$ kqapp install ./zlog-tools-0.3.0.kqp --program zlogcat     # one program only
$ kqapp list
$ kqapp list --json
$ kqapp update                  # every installed application, from where it came
$ kqapp update zlog
$ kqapp uninstall zlog
```

- **An installation** is a copy of the archive's `bin/` and a small launcher per program,
  which runs it with `kqvm` — kqapp is not involved at each start. The launcher checks the
  runtime's ABI identity and the required variables, then starts the program.
- **Your settings** (`--env`, `--env-file` read once, `--heap-size`, `--stack-size`,
  `--workers`) are written into the launcher and kept by `update`. A secret's value is
  never written: give `--secret` a *reference* to it instead (below), or set it in the
  environment that runs the program.
- **Floating or pinned.** Installed from an index by name, or from `github:<owner>/<repo>`
  without a tag, an application follows new versions (`update`). Installed from a file,
  an URL of a file (`https://`, `ssh://`, `oci://`), an OCI layout or a tag, it is pinned. An index read over SSH
  (J.6) is an index, and a delivery folder (below) follows its newest archive: what comes
  from them follows new versions.
- **The same signer.** An update must be signed by the key the first installation had;
  `--force` accepts a new one and says so.
- **Safe switch.** `update` installs the new version beside the old one, checks it, then
  moves the launchers. If anything fails, the old version keeps working.
- **A new runtime.** After a toolchain update, `kqapp list` shows `(toolchain changed:
  …)`; `kqapp update` takes the version built for the new runtime, if the author
  published one.
- **Going back**: `kqapp install zlog@=1.4.0 --force`.
- **Your data** (`appdata`) are never removed, even by `uninstall`.

### Secrets an installed program needs

> **Status:** implemented. On Windows, a file or a command gives its
> first line only, and a file's permissions are not checked.

An installed command that needs a secret — a database password, an API token — would
otherwise need it in your shell's profile, in clear. Tell kqapp **where to find it**
instead; only that is written, and the launcher looks it up each time the program starts:

```bash
$ kqapp install notes --secret DATABASE_URL=command:op read op://perso/notes/db   # 1Password
$ kqapp install notes --secret DATABASE_URL=command:secret-tool lookup app notes  # GNOME keyring
$ kqapp install notes --secret DATABASE_URL=command:security find-generic-password -w -s notes  # macOS
$ kqapp install notes --secret DATABASE_URL=file:~/.secrets/notes-db              # a file
$ kqapp install notes --secret DATABASE_URL=env:NOTES_DB                          # another variable
```

| Reference | The value is |
|---|---|
| `command:<command line>` | what the command prints (one final line ending dropped) |
| `file:<path>` | the file's content; the file must be readable by you only (`chmod 600`; on Windows, `icacls <file> /inheritance:r /grant:r %USERNAME%:R`) |
| `env:<VARIABLE>` | that variable of the environment the program starts in |

- **Your environment wins**: when `DATABASE_URL` is already set where you start the
  program, it is used as it is and the reference is not looked up.
- **When the lookup fails**, the program does not start, and the message names the
  variable and the kind of reference — never the command, the path or a value:

  ```
  notes 1.0.0: DATABASE_URL (secret) not found: not in the environment, and the command of its reference failed (status 1)
  ```
- `kqapp run --secret` takes the same references, for one run; `--print` shows
  `DATABASE_URL=<secret: command>` without looking it up. `update` keeps the references;
  `install --force` replaces them.
- The VS Code extension still asks for a secret at each run, in a masked input.

### A delivery folder over SSH

With no index, a folder on a machine you reach over SSH can hold the archives of each new
version, and `kqapp update` follows it. The folder is trusted by **the key that signs the
archives**, never by a checksum: a checksum holds for one archive, the key for every
version to come.

On the build machine, once, a key; then each release packed, signed, into the folder:

```bash
$ koloq key new ~/.config/koloq/release.key          # prints its public key, ed25519:3f9c…
$ koloq pack --sign ~/.config/koloq/release.key -d /srv/dist/zlog/
```

On each machine that runs it, the public key given once:

```bash
$ kqapp install ssh://build-01/srv/dist/zlog/ --signer ed25519:3f9c…
$ kqapp update zlog                  # later: the folder read again, the same key required
$ kqapp install ssh://build-01/srv/dist/ --package zlog --signer ed25519:3f9c…   # a shared folder
```

- **What is chosen**: the archives named as `koloq pack` names them
  (`zlog-1.5.0.kqp`, `zlog-1.5.0-debug.kqp` for `--profile debug`), the highest
  version first, each downloaded until one is built for your runtime. `update` takes
  only a version above the one installed.
- **Several packages** in one folder: `--package` names yours; `update` remembers it.
- **The key is required**, and the archive chosen must be signed by it. A new key stops
  `update`: `kqapp install ssh://…/ --signer <new key> --force` trusts it. SSH proves the
  machine, not who built the archive.
- **Without an index**: no withdrawn versions, no requirement (`zlog@1.4`), no `search`.
  To go back to a version, install its file, pinned:
  `kqapp install ssh://build-01/srv/dist/zlog/zlog-1.4.0.kqp --signer ed25519:3f9c… --force`.

### From an OCI registry

A registry already serves your container images: it can serve the archives too. To try
it with a registry on your machine (Docker's reference registry):

```bash
$ docker run -d -p 5000:5000 --name registry registry:2
$ koloq pack --sign ~/.config/koloq/release.key
$ koloq publish --kqp target/pack/zlog-1.4.0.kqp --upload oci://localhost:5000/acme/zlog --push
$ kqapp install oci://localhost:5000/acme/zlog:1.4.0 --signer ed25519:3f9c…
```

- **The tag is the version**: an address names one, and is pinned; the registry is not
  an index (no search, no withdrawn versions), so `update` does not list its tags.
  Publish to an index whose `urls` name the registry to follow new versions.
- **The build**: under the tag, one archive per runtime and profile; kqapp takes the one
  of your runtime and of `--profile`.
- **Logging in**: `docker login <registry>` once, or an `[auth."<registry>"]` entry of
  `~/.koloq/config.toml` with `username` and `token-env`; `[oci] docker-config = false`
  stops kqapp reading Docker's credentials. A public registry needs no account.
- **Without a network**, an OCI layout copied to the machine:
  `kqapp install oci-layout:/media/usb/koloq:zlog-1.4.0`.

### The application's own Koloq Runtime, and going back

A `.kqp` packed with `koloq pack --runtime` names the Koloq Runtime it was built for.
`kqapp install` then downloads that Runtime for this machine (`--target` names another),
checks it against the SHA-256 the signed archive gives, and puts it in
`~/.koloq/runtimes/<build>/`, shared by every application built for it; the launchers run
its `kqvm`, whatever your `PATH` holds. An update keeps the version it replaces
(`KOLOQ_KEEP_PREVIOUS`, one by default):

```bash
$ kqapp update zlog
     Updated zlog 1.4.2 -> 1.4.3
$ kqapp rollback zlog          # back to 1.4.2, with its Runtime
 Rolled back zlog 1.4.3 -> 1.4.2
$ kqapp gc                     # the versions and Runtimes nothing uses any more
```

On a machine with nothing installed, the installer does both: `curl -fsSL
https://koloq.org/install.sh | sh -s -- --app <source> --signer <key>` (`install.ps1 -App
<source> -Signer <key>` under Windows) installs the Koloq Runtime, then the application.

### For a machine without a network: `kqapp export`

`kqapp export` writes the application installed with its Runtime, for another machine and
the directory it will live in, into one archive -- a `.zip` for Windows:

```bash
$ kqapp export zlog@1.4 --target linux-x86_64 --root /opt/koloq --sign ~/.config/koloq/release.key
    Exported zlog 1.4.3 with its Koloq Runtime 1.0.0-rc.2+b38 for linux-x86_64 -> zlog-1.4.3-linux-x86_64.tar.gz
             9 files, to unpack into /opt/koloq
             signed by ed25519:3f9c…
$ kqapp verify zlog-1.4.3-linux-x86_64.tar.gz --signer ed25519:3f9c…
```

On that machine, `tar -xzf zlog-1.4.3-linux-x86_64.tar.gz -C /opt/koloq` is the whole
installation: `/opt/koloq/bin/zlogcat` runs on its Runtime, and `kqapp … --root
/opt/koloq` manages it. The root is fixed by the export: for another, export again. The
same archive is the layer of a container image (`COPY` it into `/opt/koloq`), or let
`kqapp image` make the image.

### As a container image: `kqapp image`

`kqapp image` puts the same installation into a container image: the last layer, on a base
image, with the application's program as the entry point. No Docker daemon runs and no
Dockerfile is written; the archive is loaded by Docker or Podman:

```bash
$ kqapp image zlog@1.4 --target linux-x86_64 --env ZLOG_LEVEL=info
    Built the image zlog:1.4.3 of zlog 1.4.3 with its Koloq Runtime 1.0.0-rc.2+b38 for linux/amd64 -> zlog-1.4.3-linux-x86_64.image.tar
             on oci://docker.io/library/debian:trixie-slim@sha256:8aa5…, id sha256:3264…
             docker load -i zlog-1.4.3-linux-x86_64.image.tar  (or podman load -i)
$ docker load -i zlog-1.4.3-linux-x86_64.image.tar
$ docker run --rm -e DATABASE_URL=postgres://db/zlog zlog:1.4.3 --port 8080
```

- **Its configuration is the container's environment.** `--env` values become the image's
  environment, which `docker run -e` replaces; the variables the application declares are
  checked when the container starts, as by any launcher (a required one missing stops it
  with `needs <NAME>`), and each is a label of the image -- `docker inspect zlog:1.4.3`
  shows what to set. A secret is never written into an image: give it at `docker run`.
- **The base** is `debian:trixie-slim` (`alpine:3.25` for a `-musl` target), pinned by its
  digest; `--base oci://<registry>/<repository>:<tag>` takes another, `--base
  oci-layout:<dir>:<tag>` one on disk, with no network.
- **The same input gives the same image**, byte for byte: build it twice, or on another
  machine, and the image id is the same.
- `--tag <name>:<tag>` names it (`<name>:<version>` by default), `--root` places the
  installation (`/opt/koloq` by default), `--program` picks the program of an application
  that has several.

### Running a program as a service

A server, a worker, a bot: `--service` installs the program and hands it to your system's
service manager, which starts it now, at each login (or each boot), and again when it
fails.

```bash
$ kqapp install notes --service --env NOTES_PORT=8080
     Service notes (launchd, user), restarted on-failure; output: /Users/you/.koloq/logs/notes.log
$ kqapp list
notes 2.1.0  notes  (sha256:4be1…)
  service notes: running (launchd, user)
$ sudo kqapp install notes --service --system --account notes --restart always   # the machine's
$ kqapp uninstall notes          # stops it and removes it from the system
```

- **The service manager** is your system's: launchd on macOS, systemd on Linux, the
  service manager on Windows. kqapp writes the definition (a `.plist`, a unit) and
  registers it; you can read it, but `install` rewrites it.
- **Yours or the machine's.** By default the service is yours: it runs in your session (on
  Linux while you are logged in, or always after `loginctl enable-linger`). `--system`
  makes it the machine's, started at boot: run it with `sudo`, or under Windows from an
  administrator's prompt — Windows has machine services only, so `--system` is needed
  there. `--account <name>` picks the account it runs as.
- **One program.** An application of several programs needs `--program` to say which one
  is the service.
- **Restarted** after a failure (a status other than 0, or killed), 2 seconds later;
  `--restart always` restarts it whenever it ends. A stop you ask of the service manager
  is never undone.
- **Its output** goes to `~/.koloq/logs/<program>.log`, or under systemd to the journal
  (`journalctl --user -u koloq-<program>`).
- **Its environment** is the service manager's, not your shell's: give the program what
  it needs with `--env` and `--secret`. An `env:` secret reference is read in that
  environment too, where your shell's variables do not exist: use `file:` or `command:`
  for a service.
- **`update`** keeps the service and restarts it on the new version, **`rollback`** on the
  version back; `install` without `--service` removes it.

### The C libraries an application needs

An application that calls a C library through `lang.ffi` declares it, and kqapp looks for it
before installing or running. When it is missing and the application names the system
package that brings it, kqapp gives the command of your system's package manager:

```bash
$ kqapp install notes
warning: notes 1.0.0: needs the C library sqlite3 >=3.40, not found on this machine
  to install: sudo apt-get install -y libsqlite3-0
  (kqapp install --system-libraries runs it)
$ sudo kqapp install notes --system-libraries     # apt and dnf need root
  Installing: apt-get install -y libsqlite3-0
```

The manager is `brew` on macOS, `apt-get` or `dnf` on Linux, `winget` on Windows.
`--system-libraries` is your agreement: without it, nothing is installed. kqapp never runs
`sudo` itself: run it as root, or type the command it gives. A library the application names
no package for is left to you (`install it by hand`). `kqapp info` shows the same command.

### The heap of a program, and small machines

Each actor of a program has its own heap, which `kqvm` reserves when the actor starts and
fills as the program allocates: a heap of 2G costs the memory the program really uses, not
2G. Its size, the same for every actor unless an actor's descriptor (`runtime/*.actor`)
gives another, comes from, in this order:

1. `kqvm --heap-size <size>`;
2. else the variable `KOLOQ_VM_HEAP_SIZE`;
3. else the heap the program declares: `heap-size` in the `[package]` of its `koloq.toml`;
4. else 1M.

A size given by 1 or 2 is the heap, smaller than the declared one too. A size is a number
of bytes, or a number followed by `K`, `M` or `G` (`512M`, `2G`).

**Where to set it.**

| What runs | Its heap | Set it with |
|---|---|---|
| An application kqapp installed | the one given to `install`, else `KOLOQ_VM_HEAP_SIZE` where it runs, else the declared one | `kqapp install <app> --heap-size 512M`: written into its launcher, kept by `update`; `kqapp run <app> --heap-size 512M` for one run |
| A program run by `kqvm` | as above | `kqvm --heap-size 512M prog.kqx`, or `KOLOQ_VM_HEAP_SIZE=512M` |
| A command of the kit (`koloq`, `kqc`, `koloq-lsp`, `kqapp`…) | the one in `bin/<command>.launch` (`heap=2G` for `koloq` and `kqc`) | `KOLOQ_<COMMAND>_HEAP_SIZE`, the command's name upper-cased with `-` as `_`: `KOLOQ_KOLOQ_HEAP_SIZE`, `KOLOQ_KQC_HEAP_SIZE`, `KOLOQ_KOLOQ_LSP_HEAP_SIZE` |

A command of the kit passes its heap with `--heap-size`, so `KOLOQ_VM_HEAP_SIZE` does not
change it: use its own variable. `koloq` runs the compiler inside itself, so a build takes
`KOLOQ_KOLOQ_HEAP_SIZE`; with `KOLOQ_COMPILE_MODE=subprocess`, the compiler is `kqc` and
takes `KOLOQ_KQC_HEAP_SIZE`.

**On a small machine.** On Linux, `kqvm` reserves a heap without counting it against the
machine's memory, so a heap of 2G starts on a machine of 2G without swap. Two settings
count it all the same, and then a heap larger than what the machine can give is refused
before the program starts:

- the strict overcommit, `vm.overcommit_memory = 2` (`cat /proc/sys/vm/overcommit_memory`);
- a limit on the address space, `ulimit -v`.

```
kqvm: …/kqx/koloq.kqx: error[KQVM-E010]: out of memory: this machine cannot reserve a heap of 2G: give a smaller one (--heap-size or KOLOQ_VM_HEAP_SIZE; a command of the kit: KOLOQ_<COMMAND>_HEAP_SIZE)
```

Give a smaller heap there (`KOLOQ_KOLOQ_HEAP_SIZE=1G koloq build`). A program that needs
more than its heap fails later, with `KQVM-E302: out of heap`: give it a larger one.

**Many actors on a small address space.** Every actor reserves its whole heap in addresses,
so the addresses, not the memory, can run out: 250 actors of 2G take 500 GiB, all that a
Raspberry Pi OS kernel (39 bits of addresses) gives a process. There, the actors' heaps share
half of the address space: the first actors get the heap asked for, the later ones smaller
ones, down to 256 MiB (kqtc's build, 423 actors asking 2G, fits so); under a `ulimit -v`, a
heap that does not fit is tried again at half its size, down to 16 MiB. A `spawn` that cannot get even that raises `ActorException`
(`spawn: no address space left for an actor of …`) instead of stopping the program. Machines
with 47 or 48 bits of addresses (x86-64, most arm64, macOS, Windows) are not concerned.

---

## J.5 Before you trust an application: `search`, `info` and `verify`

`kqapp search` finds the applications of an index you can run on this runtime:

```bash
$ kqapp search hel --index https://index-staging.koloq.org/
hello  0.1.0  A greeting: the example application of the Koloq staging index
$ kqapp search --index acme              # every application of the index
$ kqapp search log --all --index acme    # libraries and other runtimes too
```

It reads the index's list of names, then the file of each match — nothing is
downloaded but those small files, kept for the next search. A library, or an
application not yet built for your runtime, is left out (and counted); `--all` shows
them, saying why. A pattern matching more than 50 names asks for a longer one.

`kqapp info` reads an index and tells you, before anything is installed, which versions
exist for your runtime, which are signed and by whom, what the application declares it
needs — its variables, required or secret, and its C libraries:

```bash
$ kqapp info zlog --index acme
$ kqapp info ./zlog-1.4.0.kqp
$ kqapp info zlog --index acme --json
```

`kqapp verify` checks an archive you already have: its files against the checksums it
lists, its signature, its bill of materials (against the graph it was built with), whether
it is an application, which runtime it was built for:

```
$ kqapp verify zlog-1.4.0.kqp --signer ed25519:3f9c…
zlog 1.4.0 (release, koloq-1.0.0-beta.2): 14 files, their SHA-256 verified
  signed by ed25519:3f9c…
  SBOM: 3 components, licenses: MIT, MIT OR Apache-2.0
  programs: zlogcat
  built for koloq-1.0.0-beta.2
```

For a script or an assistant, `--json` gives the same as one object — `ok`, `name`,
`version`, `profile`, `abi`, `files`, `signer`, `programs`, `sbom`, `runs_here`,
`runtime_abi` and `problems` — filled with what the archive says even when a check fails:

```
$ kqapp verify zlog-1.4.0.kqp --signer ed25519:0000… --json
{
  "schema_version": 1,
  "ok": false,
  "name": "zlog",
  ...
  "programs": ["zlogcat"],
  "problems": ["zlog 1.4.0: signed by ed25519:3f9c…, but ed25519:0000… is expected"]
}
```

Proving that an archive was built from its public sources — rebuilding it and comparing —
compiles, so it is the developer's tool: `koloq verify-build`
([Appendix G](appendix-g-koloq.md)).

---

## J.6 Package indexes, public and private

An index is where applications are published by name. kqapp reads it over HTTPS, file by
file, and keeps a copy in `~/.koloq/app-index/`; it never needs `git`.

**Which index.** `--index <name | url>`, else `KOLOQ_INDEX_URL`, else the official index. The
official index is `https://index.koloq.org/`.
To try kqapp on the staging index, which may be reset at any time:
`kqapp install zlog --index https://index-staging.koloq.org/`.

**An index on GitHub** needs no configuration: `--index https://github.com/acme/koloq-index`
is enough. A private one is read with your GitHub token (`GH_TOKEN`, `GITHUB_TOKEN`, or
`gh auth login` once).

**An index elsewhere** is a set of files served over HTTPS (a static site, a bucket, a web
server). Give its address once in `~/.koloq/config.toml`, and how to authenticate if it
needs it — never the token itself:

```toml
[index.acme]
http = "https://koloq-index.acme.com/"

[auth."koloq-index.acme.com"]
token-env = "ACME_TOKEN"          # or token-command = ["vault", "read", "-field=token", "…"]
```

then `--index acme`. On the command line, `--index https://koloq-index.acme.com/` overrides
the configuration.

**A private git index on another forge** works the same way, without `git`: the forge
serves the index's files over HTTPS, with your token. Give that address as `http`:

| Forge | `http` | `[auth."<host>"]` |
|---|---|---|
| GitLab | `https://<host>/<group>/<repo>/-/raw/<branch>/` | `header = "PRIVATE-TOKEN"`, `scheme = ""`, `token-env = "…"` |
| Gitea, Forgejo | `https://<host>/<owner>/<repo>/raw/branch/<branch>/` | `scheme = "token"`, `token-env = "…"` |
| Bitbucket Cloud | `https://bitbucket.org/<workspace>/<repo>/raw/<branch>/` | `token-env = "…"` |

```toml
[index.acme]
url  = "https://gitlab.acme.com/platform/koloq-index.git"            # koloq publishes there, with git
http = "https://gitlab.acme.com/platform/koloq-index/-/raw/main/"    # kqapp reads from there

[auth."gitlab.acme.com"]
header    = "PRIVATE-TOKEN"
scheme    = ""
token-env = "ACME_GITLAB_TOKEN"
```

**An index on a machine you reach over SSH**, with no web server: kqapp reads its files with
your `sftp`. Keep a checkout of the index on that machine, and give its directory as `ssh`:

```toml
[index.build]
url               = "ssh://git@git.acme.com/platform/koloq-index.git"   # koloq publishes there, with git
ssh               = "ssh://deploy@dist.acme.com/srv/koloq-index/"         # kqapp reads from there
require-signature = true
signers           = ["ed25519:3f9c…"]
```

then `kqapp install zlog --index build`, and `kqapp update` reads it again. The archives the
index names may be there too, as `ssh://` URLs, or anywhere over HTTPS. On the command line,
`--index ssh://deploy@dist.acme.com/srv/koloq-index/` does the same. The checkout follows the
index's branch with a `post-receive` hook of the repository you publish to:

```sh
#!/bin/sh
# hooks/post-receive: keep /srv/koloq-index at the head of main
git --work-tree=/srv/koloq-index --git-dir="$PWD" checkout -f main
```

SSH is yours: the user, the port, the key and the known hosts come from `~/.ssh/config`,
and kqapp keeps nothing. It asks nothing either (`sftp` in batch mode): use a key or your
agent (`ssh-add`), and connect once with `ssh dist.acme.com` to accept the host's key.
A host reached through another goes in `~/.ssh/config` (`ProxyJump`). A table has `http`
or `ssh`, not both.

**Require signatures** for an index with `require-signature = true` and its `signers` in
the same table (J.1): kqapp then refuses an unsigned archive, or one signed by another key.

**Offline.** `--offline` uses only what kqapp already read and downloaded; a missing file
is an error that says so.

---

## J.7 Command reference

Global options, on every command: `--home <dir>`, `--index <name | url>`, `--offline`,
`-v`. `--version` before the command; `-h` (`--help`) before it or after it.

| Command | Role |
|---|---|
| `kqapp run <app> [-- <args>]` | Run a program of an application once. `<app>`: a file, an `https://`, `ssh://` or `oci://` URL, an `oci-layout:` address, a delivery folder `ssh://…/`, `github:<owner>/<repo>[@<tag>]`, or `<name>[@<req>]` of an index. `--checksum` / `--signer` for a URL or a release, `--signer` for a folder (`--package` in a folder of several); `--program`, `--profile`, `--env`, `--env-file`, `--secret`, `--data`, `--temp-data`, `--heap-size`, `--stack-size`, `--workers`; `--print [--json]` shows the command instead. |
| `kqapp install <app>` | Install its programs as your commands: `--checksum` / `--signer`, `--package`, `--program` (repeatable), `--profile`, `--env`, `--env-file`, `--secret`, the VM options, `--service` (`--system`, `--account`, `--restart`), `--force`, `--root`. |
| `kqapp list [--json]` | What is installed, newer versions, a runtime that changed, the state of a service. |
| `kqapp update [<name>…]` | Move installed applications to their newest version, keeping their settings; `--force` trusts a new signer. |
| `kqapp uninstall <name>…` | Remove them; their data stay. |
| `kqapp rollback <name>` | Go back to the version the last update replaced, with its Runtime. |
| `kqapp gc` | Remove the versions set aside past `KOLOQ_KEEP_PREVIOUS` and the Runtimes no application uses. |
| `kqapp export <app> --target <t> --root <dir>` | Write the application installed with its Runtime, for that target and root, into one archive (`-o`, `--sign <key file>`; the options of `install`). |
| `kqapp search [<pattern>] [--all] [--profile <p>] [--json]` | The applications of the index that run here: name, version, description. |
| `kqapp info <app> [--json \| --sbom]` | Versions for this runtime, signers, programs, the variables and C libraries it needs; `--sbom` its bill of materials (CycloneDX), whole. `--checksum` / `--signer`, `--package`, `--profile` as for `run`. |
| `kqapp image <app> --target <t>` | Write the application installed with its Runtime as a container image, for `docker load` and `podman load` (`--base`, `--root`, `--tag`, `-o`, `--env`; the options of `export`). |
| `kqapp verify <file.kqp> [--signer <key>] [--json]` | Check an archive's files and signature, and what it is; also an archive of `kqapp export`. |

Exit status: 0 success; 1 an error; 2 a command line that does not parse; 130
interrupted; with `run`, the program's own status.

---

## J.8 Environment variables and files

| Variable | Meaning |
|---|---|
| `KOLOQ_HOME` | where kqapp keeps downloads and the index cache (`~/.koloq`); `--home` overrides |
| `KOLOQ_INSTALL_ROOT` | where it installs (`~/.koloq`); `--root` overrides |
| `KOLOQ_INDEX_URL` | the default index, instead of the official one; `--index` overrides |
| `KOLOQ_HTTP_TIMEOUT` | seconds to connect and to wait for data (30 s and 60 s by default) |
| `KOLOQ_MAX_DOWNLOAD` | the largest download (`1G` by default; `512M`, `2G`…) |
| `KOLOQ_MAX_UNPACKED` | the most an archive may unpack to (`4G` by default) |
| `KOLOQ_SSH_TIMEOUT` | seconds to connect over SSH (30 by default) |
| `KOLOQ_SFTP` | another SFTP client than `sftp` (tests) |
| `HTTPS_PROXY`, `NO_PROXY` | a proxy (`http://` proxies only) |
| `GH_TOKEN`, `GITHUB_TOKEN` | your GitHub token, else `gh auth token` |
| `KOLOQ_VM_HEAP_SIZE` | the heap of a program `kqvm` runs without `--heap-size` (J.4, "The heap of a program") |
| `KOLOQ_<COMMAND>_HEAP_SIZE` | the heap of a command of the kit: `KOLOQ_KOLOQ_HEAP_SIZE`, `KOLOQ_KQC_HEAP_SIZE`, `KOLOQ_KQAPP_HEAP_SIZE`… |

| File | What |
|---|---|
| `~/.koloq/config.toml` | your indexes (`[index.<name>]`: `http` or `ssh`, `url`, `require-signature`, `signers`) and hosts (`[auth."<host>"]`); shared with koloq |
| `~/.koloq/installs/<name>/<version>-<h>/install.toml` | what an installation is and where it came from; written by kqapp only |
| `~/.koloq/bin/<program>` | the launchers |
| `~/.koloq/logs/<program>.log` | the output of a service (not under systemd: its journal) |

---

## J.9 Troubleshooting

**`zlog 1.4.0: built for koloq-1.0.0-beta.1, this runtime is koloq-1.0.0-beta.2: take a .kqp built for it`**
The archive was built by another toolchain. Take the version built for yours
(`kqapp update zlog`, or `kqapp info zlog` to see which exist).

**`zlog@1.4: no version with a .kqp for koloq-1.0.0-beta.2 (1.4.0 is for koloq-1.0.0-beta.1)`**
The author has not published a build for your runtime yet.

**`zlogcat: no kqvm on PATH: install the Koloq runtime`**
An installed command runs the `kqvm` of your `PATH`, looked up at each start. The terminal
it started from has none: put the runtime's `bin` on your `PATH` (under Windows, the folder
of `kqvm.exe`, in your account's variables), or run it where your Koloq environment is
active.

**`error[KQVM-E010]: out of memory: this machine cannot reserve a heap of 2G: give a smaller one …`**
The machine counts reserved memory (Linux with `vm.overcommit_memory = 2`, or a
`ulimit -v`) and has less than the heap asked for. Give a smaller heap: `--heap-size` for
an application, `KOLOQ_KOLOQ_HEAP_SIZE=1G` for `koloq` (J.4, "The heap of a program").

**`… a library, not an application`**
The archive has no program: it is a dependency for a project, used through koloq.

**`notes 1.0.0: needs DATABASE_URL (…): set it, or --env DATABASE_URL=…`**
The application declares a variable it requires. Set it in your environment, or give
`--env` (for a secret with `install`: `--secret`, a reference to it).

**`acme-db 2.0.0: signed by ed25519:77aa…, which index acme does not trust`**
Your `config.toml` lists other keys for that index. If the publisher changed its key, add
the new one there.

**`…: 401 (no credentials for koloq-index.acme.com: see [auth] in ~/.koloq/config.toml)`**
The host wants a token: say where yours is (`token-env`, `token-command` or `netrc`).

**`<url>: a git index: kqapp reads it over HTTPS: give its address in ~/.koloq/config.toml …`**
kqapp does not use `git`. Give the forge's address of the index's files as
`[index.<name>] http = …` (J.6 lists GitLab's, Gitea's and Bitbucket's).

**`ssh://build-01/…: Permission denied (publickey)`**
SSH found no key the machine accepts: add yours to your agent (`ssh-add`), or name it in
`~/.ssh/config` (`IdentityFile`). kqapp never asks for a password.

**`ssh://build-01/…: Host key verification failed`**
The machine's key is not in your `known_hosts` (or it changed): connect once with
`ssh build-01` to check and accept it.

**`--system: a service of the machine is registered by root: run it with sudo`**
A service of the machine is the administrator's: `sudo kqapp install … --service --system`,
or drop `--system` for a service of your own.

**`launchctl bootstrap gui/501 … failed (status 5): …`** (or `systemctl`, `sc.exe`)
The service manager refused the service; its message follows. The installation is in
place without a running service: fix the cause, then `kqapp install … --service --force`.

**`zlogcat: already installed by zlog-tools 0.3.0`**
Two applications provide a command of the same name: uninstall one, or `--force`.

---

## J.10 Limitations

- **Search by name only**: `search` matches the packages' names, not their
  descriptions, and reads at most 50 files.
- **One program, one machine.** kqapp runs one program of an application as a service;
  several services that work together, and several machines, are `kqdeploy`'s.
- **A service's log** is never rotated nor removed by kqapp (systemd's journal rotates
  itself).
- **Stopping a Windows service** ends the program at once: a service has no console, so
  the program gets no Ctrl-C to finish its work.
- **No automatic update**, by design: nothing runs in the background.
- **A delivery folder over SSH** has no withdrawn versions, no requirement and no `search`,
  and `list` does not read it for newer versions: `update` does.
- **The Windows launcher** (`<program>.exe` with its `<program>.launch`): a `command:`
  secret runs under `cmd.exe`, its input closed.
- **C libraries** are installed only by your system's package manager (`apt`, `dnf`, `brew`,
  `winget`), with `--system-libraries`, and only those the application names a package for.
