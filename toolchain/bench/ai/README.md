# The evaluation bench of Koloq for language models

How often does a language model write a Koloq program that works? This bench measures it
on a fixed set of tasks, so that what is meant to help a model (skills, `llms.txt`,
`nxc --diagnostics=json`, the `nxmcp` server, `nxpkg ai`) can be judged by a number
taken before and after. It is never run by the gate: it calls a model.

## Tasks

`tasks/<name>/` holds:

| file | role |
|---|---|
| `prompt.md` | the statement given to the model: what the program reads and prints |
| `cases.toml` | the checks, in `kqsweep`'s format, run against `programs/solution.kq` |
| `reference.kq` | a solution, **never shown to the model**: it proves the task can be done |

The twelve tasks touch a language area each: maps and sorting (`word_freq`), arguments
and exit codes (`fizzbuzz`), `encoding.json` (`json_total`), exceptions and arrays
(`rpn`), classes and a user exception (`bank`), inheritance and `virtual` (`shapes`),
enums and `match` (`traffic`), generators (`primes`), actors with `async` and
`all_responses` (`actor_sum`), text parsing (`csv_cities`), `regex` (`emails`),
`datetime` (`weekday`). The statements say what goes in and out, not how: no API name
beyond the modules a task requires.

`tasks_hard/` holds twelve harder tasks, in the same form: with
the skills, the twelve of `tasks/` no longer tell the aids apart (12/12 for
`claude-opus-5-5`). Each mixes several areas and holds the traps a model falls into:
an expression parser with precise syntax errors (`expr_eval`), actors that count and merge
(`word_actors`), a pipeline of actors whose final request must travel behind the data
(`actor_pipeline`), a topological order with cycles (`topo_order`), a log summary with
`regex` and zoned `datetime` (`log_stats`), a CSV ledger exact to the cent whatever its
size (`csv_ledger`), `bigint` (`big_factorial`), JSON read and written (`json_orders`), a
generic class (`generic_ring`), text justified by code points (`justify`), an exception
hierarchy and the exit status (`inventory`), and generators that compose (`hamming`). A
task on `net.http` is left out: a program whose server actor waits in `accept` does not
end (VM open issue).

Every reference must pass its checks:

```
nxc run_ai_bench.kq -d out -kqx run_ai_bench
nvm out/run_ai_bench.kqx --root <Koloq> --reference --condition reference
```

## Running a condition

```
nvm out/run_ai_bench.kqx --root <Koloq> --solver toolchain/bench/ai/solvers/claude.sh \
    --condition bare --attempts 3
```

- `--solver` is any shell command that reads the prompt on stdin and writes the answer on
  stdout. `solvers/claude.sh` drives Claude Code headless, isolated from everything that
  could teach it Koloq besides the prompt (an empty working directory, no skills, no
  tools); `NX_BENCH_MODEL` picks the model.
- `solvers/agy.sh` does the same through Antigravity (`agy --print`): agy has no option for
  "no tools" and its permission rules do not stop its web search, so the solver denies every
  tool with a `PreToolUse` hook of its empty directory, and reports each tool the model
  tried on its standard error (kept in `solver.err`).
- A solver that cannot answer for now — `agy.sh` on an exhausted quota (`RESOURCE_EXHAUSTED`)
  — exits with status 75: the bench then stops with status 4 and writes no summary, since
  the answers from there on would not be the model's. Rerun the condition when the quota
  is back.
- `--context FILE` adds a text to every prompt (the skills, `llms.txt`…): that is how a
  condition other than `bare` is built.
- `--attempts N`: a failed answer goes back to the model with the compiler's messages or
  the failed cases, up to N answers. The results give both the first-answer rate and the
  rate within N.
- Everything lands in `work/<condition>/<task>/attempt_<k>/` (prompt, answer, program,
  check output, the solver's standard error in `solver.err`) and
  `work/<condition>/results.json`; `work/` is not committed.

## Notes

- The checks run with one `kqsweep` worker: several programs started at once can keep each
  other's standard input open (an open VM issue, process pipes inherited across a
  concurrent fork), which would show as a false `TIMEOUT`.
- `io.read_line()` returns `""` both for an empty line and at the end of the input; the
  statements therefore promise inputs without blank lines.

## A measure

`measure.sh <claude|agy> <model> <condition>…` runs both task sets for one model, three
answers at most, into `work/<set>/<condition>/<model>/`; the condition `skills` takes its
context from `contexts/make_skills.sh` (the skills of `doc/skills/` in this repository),
whose first line names the commit of the skills measured. Several models may run side by side, each in
its own process.

```
./measure.sh claude claude-haiku-5-5 bare skills
./measure.sh agy gemini-4-argon-medium bare skills
```
