# 116. `test.bench`

`test.bench` is micro-benchmarking — the counterpart of Go's `testing.B`. A
`Benchmark` runs a `fn()` body an automatically-tuned number of times and
reports `ns/op`. Extends [`test`](95-test.md).

```koloq
import test.bench
```

Pure Koloq, no natives — built over [`time`](76-time.md)
(`time.monotonic()` / `Instant.elapsed()`).

## 116.1 The Body

The benchmark body is a named `fn()` performing **one** unit of the work to
measure. The framework calls it a growing number of times until a timed round
lasts about `min_millis` (default 1000 ms), then divides.

A body may be a lambda that captures its inputs by value ([29.8](29-lambdas.md)), but it
cannot assign a captured variable: put a result into a global sink so the work is not
optimised away. Keep per-iteration setup cheap, or it dominates the number.

```koloq
import hash

val PAYLOAD : string = "the quick brown fox"
var sink : uint64 = 0

fn hash_one() {
    sink = sink + hash.fnv1a_string(PAYLOAD)     // PAYLOAD is a global
}
```

## 116.2 Running One

```koloq no-check
export struct BenchResult {
    name        : string,
    iterations  : int64,   // calls in the timed round
    total_nanos : int64,   // wall-clock ns for that round
    ns_per_op   : int64    // total_nanos / iterations
}

test.bench.bench(name: string, body: fn()) -> struct BenchResult          // one-shot, default time

test.bench.DEFAULT_MIN_MILLIS                 // 1000
test.bench.Benchmark(name: string, body: fn())
fn set_min_millis(ms: int64) var              // target time of the timed round (at least 1)
fn run() -> struct BenchResult
```

```koloq
var b : test.bench.Benchmark = test.bench.Benchmark("fnv1a", hash_one)
b.set_min_millis(200)                    // quicker, noisier estimate
var r : struct test.bench.BenchResult = b.run()
io.println("{r.ns_per_op} ns/op over {r.iterations} iterations")
```

## 116.3 Running a Set

`BenchRunner` mirrors `test.TestRunner` — manual `add`, then `run` /
`run_and_report`.

```koloq no-check
test.bench.BenchRunner()
fn set_min_millis(ms: int64) var              // for every benchmark of the set
fn add(name: string, body: fn()) var
fn run() var -> array<struct BenchResult>     // in the order added
fn run_and_report() var -> int32              // prints one line per result, returns 0
```

```koloq
import encoding.codecs

var BYTES : array<uint8> = encoding.codecs.base64_decode("dGhlIHF1aWNr")

fn encode_one() {
    sink = sink + cast<uint64>(encoding.codecs.base64_encode(BYTES).len())
}
fn decode_one() {
    sink = sink + cast<uint64>(encoding.codecs.base64_decode("dGhlIHF1aWNr").len())
}

var runner : test.bench.BenchRunner = test.bench.BenchRunner()
runner.add("encode", encode_one)
runner.add("decode", decode_one)
_ = runner.run_and_report()
// prints, tab-separated (the figures vary from run to run):
// encode   1250000   812 ns/op
// decode    940000  1067 ns/op
```

`test.bench.format_result(result)` returns that `"name\t<iters>\t<n> ns/op"`
line for custom reporting. `run_and_report` always returns `0` (a benchmark has
no pass/fail).

## 116.4 Limitations

- **Wall-clock `ns/op` only** — no `B/op`, no `allocs/op` (the runtime exposes
  no per-call allocation counter), no statistical distribution / variance.
- **Single-threaded**; no parallel-benchmark mode.
- The auto-tuner targets a total time, not a confidence interval — raise
  `min_millis` for a steadier figure, and pin CPU frequency scaling yourself
  for comparisons that must be reproducible.
- No warm-up phase is run separately; the first rounds at small iteration
  counts serve that role and are discarded.


---

## Example Demonstrator

A complete, runnable demonstrator program covering test suites and micro-benchmarks is available in [`doc/lang/demo/test_bench/`](../demo/test_bench/):
- [`main.kq`](../demo/test_bench/src/main.kq)
- [`README.md`](../demo/test_bench/README.md)

---

Continue to [`net.mail`](117-net.mail.md).
