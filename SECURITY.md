# Security policy

## Reporting a vulnerability

Please do **not** open a public issue for a security problem. Report it privately
through GitHub's private vulnerability reporting: on the repository, open the
**Security** tab, then **Report a vulnerability**. Only the maintainers see the report.
Without a GitHub account, or for a problem of the site or the package index, write to
<security@koloq.org>.

Please include what you can: the version (`kqvm --version`), the platform, what an
attacker can do, and a program or steps that reproduce it. We acknowledge a report
within a week, keep you informed while we fix it, and credit you in the advisory
unless you prefer otherwise.

## Supported versions

Koloq is in beta: only the latest published build receives fixes.

## Scope

The Koloq VM is **not a sandbox by default**: a program has access to the files,
processes, network and native libraries of the user who runs it, as a program in any
other language does (see `doc/format/kqx.md`). Bounding what code may do is a matter of
trust levels: a package loaded at a limited level is bounded to its capabilities, and code
of unknown origin runs in an isolated node.

What is in scope:

- **The load-time verifier.** The VM checks every executable and library it loads, so
  that a malformed or hostile file is refused instead of corrupting memory. Its promise is
  that a malformed file is never run wrongly -- not that a well-formed one is harmless. A
  file that gets past the verifier and makes the VM crash, read or write outside what it
  was given, or misbehave is a vulnerability.
- **Limited code.** A program run with `kqvm --limit` (and the actors a host starts under a
  mask) is refused the natives of the classes its mask
  names and the writes to the process's globals (`doc/tools/spec/kqvm.md`, section 7). **An
  escape is a vulnerability of the VM**: limited code that reaches what its mask refuses --
  through a native it may call, a native given an address it fabricated, the runtime, or a
  defect of the interpreter -- or that corrupts memory shared with other actors of its
  process. A native that does more than its documentation says, from limited code, is one.
- **The confinement.** A program started by `kqvm-confine` that reaches files, the network
  or processes beyond what its confinement grants (`doc/tools/spec/kqvm-confine.md`), or
  goes past the limits it sets, has escaped: that is a vulnerability. A confinement the
  user wrote too wide is not an escape: the program does what it was granted.
- **The package manager and the tools that read untrusted input**: `koloq` and `kqapp`
  (archives, signatures, indexes), and every tool that reads a file it did not make.

What is not in scope:

- **A program at the full level of trust** doing what its rights allow: it is the user's
  program, as a native one would be.
- **Code that must not be risked at all.** Limited code shares its process with other
  actors, and a defect of a native is a possible way out: code of unknown origin belongs in
  an isolated process: `kqvm-confine` starts `kqvm` confined by the system's mechanisms --
  the files it may use, no network but a socket its caller gives, no child process
  (`doc/tools/spec/kqvm-confine.md`). On Windows, a directory it reads is granted through
  an ACE it sets on the user's own files and keeps until `kqvm-confine --revoke <dir>`: the
  user's ACLs stay changed between launches (spec §4).
  Without it, run only programs you trust, limited or not.
- **Side channels** -- timing, load, memory observed -- at any level.
