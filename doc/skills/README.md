# Skills for an agent that writes Koloq

These skills equip a coding agent (Claude Code, or any agent that reads the Agent Skills
format) that develops **an application or a library in Koloq**: build, test, debug, manage
dependencies, write actors, and avoid the mistakes agents make most often. They are not for
developing the toolchain itself.

**How they reach an agent.** They are shipped with the toolchain, in `$KOLOQ_STD_DOC/skills/`, next
to `koloq-doc-md.zip` (`build/build_doc.sh`). `koloq skills install` links them into the
directories agents read: `~/.claude/skills/` and `~/.agents/skills/` (`--user`, what the toolchain's
installer runs), or a project's `.claude/skills/` and `.agents/skills/` (`--project`). Under
Windows without the right to make symbolic links (or with `--copy`), they are copied, and
`koloq skills check` (also run by `koloq env doctor`) says when a copy is stale. The command
is specified in `doc/tools/spec/koloq/06-commands.md`, 6.33.

**A skill from another version of the toolchain is worse than none**: the agent follows, with
confidence, a rule that has changed. Review them at each change of the language or of a tool
(a decision, an error message, an option). Each one is measured by the agent benchmark
(`toolchain/bench/ai/`, condition `skills`) and dropped if it does not help.

**Their examples are run.** `toolchain/tests/skills/check_skills.kq` gives each skill's
` ```koloq ` blocks to one `koloq-repl --json` session: a block is read as an agent reads it (a whole
file, or a fragment that uses what earlier blocks declared; `program`, `module`, `import myapp`
and `myapp.` dropped, the declarations first), and an entry that fails to compile or throws
fails the check. A block that needs a real package (a test file of `myapp`) is fenced
` ```koloq no-check `. So a fragment must declare, or take from an earlier block, every name it
uses. The test stage `skills` (`toolchain/tests/run_tests.sh skills`) compares each
skill's transcript with `toolchain/tests/skills/references/<skill>.txt`; `UPDATE=1
toolchain/tests/skills/run_skill_checks.sh <lib> <bin>` regenerates them after a change
of a skill. Every entry passes (2026-11-12); a reference may hold an entry that fails
for a known, open reason (a compiler or VM issue), named here until it is fixed.

| skill | when the agent loads it |
|---|---|
| [`koloq-project`](koloq-project/SKILL.md) | first, in any Koloq project: the environment, the layout, the work loop, where to read the documentation |
| [`koloq-syntax`](koloq-syntax/SKILL.md) | the language and the everyday standard library in one page |
| [`koloq-build`](koloq-build/SKILL.md) | build, run, read a diagnostic of the compiler |
| [`koloq-test`](koloq-test/SKILL.md) | write and run tests: test programs, references, `cases.toml`, the documentation's examples |
| [`koloq-debug`](koloq-debug/SKILL.md) | a program that crashes, returns a wrong result or hangs |
| [`koloq-actors`](koloq-actors/SKILL.md) | actors: `await`/`async`, `mov`/`clone`, futures, supervision |
| [`koloq-pkg`](koloq-pkg/SKILL.md) | dependencies, the lock, workspaces, publishing |
| [`koloq-app`](koloq-app/SKILL.md) | install, run and upgrade someone's application (`.kqp`) with `kqapp`: a file, a URL, a delivery folder over SSH, a release, an index |
| [`koloq-pitfalls`](koloq-pitfalls/SKILL.md) | the mistakes not to make, each with the right form |
| [`koloq-repl`](koloq-repl/SKILL.md) | a quick probe with `koloq-repl`: a value and its type, whether a construct is accepted (and its `KQC` code), a symbol's documentation, without a terminal (stdin, `--json`) |

Written on 2026-11-01 for `1.0.0-beta.1`, each claim on the toolchain's behaviour replayed on
the native `kqc` and `koloq` of that version; moved here from the project's notes on
2026-11-11.
