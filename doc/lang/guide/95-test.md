# 95. `test`

`test` is a unit-testing framework: assertions, test cases, suites, and a runner that
executes cases, times them, and reports PASS/FAIL/ERROR/SKIP. Registration is always
**manual** (`TestRunner.add`/`add_suite`) — there is no `#test`-annotation-driven
discovery; that would be a compiler/tooling feature, out of this module's scope.

```koloq
import test
```

## 95.1 Assertions

```koloq no-check
test.assert_true(cond: bool, msg: string = "")
test.assert_false(cond: bool, msg: string = "")
test.assert_eq<T isfrom Equatable<T>>(a: T, b: T)                      // a == b
test.assert_ne<T isfrom Equatable<T>>(a: T, b: T)                      // a != b
test.assert_near(a: float64, b: float64, eps: float64)                 // |a - b| <= eps
test.assert_throws(body: fn())                                         // any exception
test.assert_throws_t<E>(body: fn())                                    // specifically an E
test.fail(msg: string)                                                 // unconditional
```

Every assertion throws `AssertException` (extends `Exception`, see
[`root`](48-root.md)) on failure — a test case is simply a `fn()` that throws to
fail.

The message of a failed `assert_eq` (its first argument is the value obtained, the second
the one expected) or `assert_ne` shows the values and their type when the type has a
text — a number, a `bool`, a `char`, a `string`, an enum by its number — a string or a
`char` quoted as a literal, its invisible characters escaped (`\n`, `\r`, `\t`, `\0`,
`\xHH` for another control character, `\u0xHHHH` for a no-break space, a zero-width or
direction mark, a byte-order mark); for another type, its name alone (a class as
`type Point`, a struct as `struct Pair`). A value longer than 200 characters is cut, its
length after it (`"abab…"… (300 characters)`):

```text
assert_eq failed: got 5, expected 4 (int32)
assert_eq failed: got "a b", expected "a\tb\n" (string)
assert_eq failed: got 1, expected 0 (enum Size)
assert_eq failed: values of type Point are not equal
assert_eq failed: values of struct Pair are not equal
assert_ne failed: both values are 4 (int32)
assert_ne failed: both values of type Point are equal
```

`koloq test` shows the `[FAIL]` and `[ERROR]` lines of a red test program (the first 20, then
`… and <n> more`), and its summary, however long its output (koloq specification, 6.13 rule 11).

`assert_throws` / `assert_throws_t` take a `fn()` **value**: pass a named
top-level function by reference, or a zero-parameter lambda whose body is a call
(`| | { f() }`) — see [Lambdas](29-lambdas.md); an inline `fn() { ... }` literal is not
valid syntax.

```koloq
fn divide_by_zero() {
    var d : int32 = 0
    var x : int32 = 1 / d
}

fn test_addition() {
    test.assert_eq<int32>(2 + 2, 4)
    test.assert_throws_t<DivisionByZeroException>(divide_by_zero)
}
```

## 95.2 Suites and the Runner

```koloq
fn before_each() { /* runs before EACH case */ }
fn after_each()  { /* runs after EACH case, even on failure */ }
fn test_subtraction() { test.assert_eq<int32>(5 - 3, 2) }
fn some_other_test() { test.assert_ne<int32>(1, 2) }

var suite : test.TestSuite = test.TestSuite("arithmetic")
suite.add("addition", test_addition)
suite.add("subtraction", test_subtraction)
suite.set_setup(before_each)       // fn() value — a named function, not an inline literal
suite.set_teardown(after_each)

var runner : test.TestRunner = test.TestRunner()
runner.add_suite(suite)
runner.add("standalone case", some_other_test)   // register directly, no suite needed

var code : int32 = runner.run_and_report()   // prints a report, returns an exit code
// os.exit(code) then ends the program with that code
```

`run_and_report()` returns `0` if every case passed, `1` otherwise — feed it directly to
`os.exit`. For programmatic access instead of the printed report, call `run()` directly:

```koloq
var results : array<test.TestResult, 0> = runner.run()
io.println("passed={runner.passed()} failed={runner.failed()} total={runner.total()}")   // passed=3 failed=0 total=3
```

`errored()` and `skipped()` count the two other statuses; `TestSuite(name = "")` names a
suite, `suite.count()` gives its number of cases.

`TestResult`: `passed() -> bool`, `get_status() -> enum TestStatus` (`PASS`, `FAIL`,
`ERROR`, `SKIP`), `to_string() -> string` (`[PASS] name (N ms)`, `[FAIL] name : message`...),
and the fields `name`, `status`, `duration` (a `time.Duration`) and `message`.
A case that throws `AssertException` is `FAIL`; a case that throws anything else (an unrelated `Exception`) is `ERROR` — the
distinction between "the assertion you wrote didn't hold" and "something else broke".
`test.skip(reason = "")` ends a case as `SKIP` (it throws a `SkipException`, which the runner
catches): neither a success nor a failure, reported as `[SKIP] name : reason`.

```koloq
fn needs_network() {
    val online : bool = false   // what the case finds out first
    if not online {
        test.skip("no network")
    }
    // ... the case itself
}
```

## 95.3 Benchmarks

Micro-benchmarking lives in the sub-module [`test.bench`](116-test.bench.md)
(`import test.bench`) — a `Benchmark` runs a `fn()` body an auto-tuned number of
times and reports `ns/op`.

## 95.4 Fuzzing

`Fuzzer` runs a `fn(string)` target against a seed corpus plus randomly mutated
strings, catching any exception as a failure and shrinking the first failing
input before reporting it. Seeded, so the whole run — corpus order, mutations,
the shrunk result — is fully reproducible.

```koloq
import encoding.json

fn parse_target(s : string) {
    try {
        var doc : encoding.json.JsonValue = encoding.json.parse(s)
    } catch (e : encoding.json.JsonException) {
        // invalid JSON is refused: expected; any other exception is a crash
    }
}

fn test_fuzz_json() {
    var fz : test.Fuzzer = test.Fuzzer(cast<uint64>(42))   // seeded -> reproducible
    fz.add("{{\"a\": [1, 2, 3]}}")                          // a domain-specific seed
    var r : test.FuzzResult = fz.fuzz(parse_target)
    test.assert_false(r.failed, r.to_string())
}
test_fuzz_json()
```

`Fuzzer(seed)` starts with a small built-in corpus of "interesting" strings
(empty, whitespace, quotes/brackets, common literals, a longer ASCII string);
`add(input)` contributes more. `set_iterations(n)` (default 200) and
`set_max_len(n)` (default 64) tune the trial budget and generated-string
length. `fuzz(target)` runs every corpus entry once, then random mutations of
a randomly-picked corpus entry, until the budget is spent or `target` throws —
any exception counts as a failure, not just `AssertException`, since fuzzing's
whole point is also catching unexpected crashes.

`FuzzResult.to_string()` reports `"FUZZ OK (N iterations)"` or `"FUZZ FAILED
after N iterations, input=\"...\" : message"`, with the failing input already
reduced to a small (not guaranteed minimal) repro case. Its fields are `failed`, `iterations`, `failing_input`
and `message`.

Fuzzes `string` inputs only (not bytes, ints, or multi-argument targets) — the
common shape for testing this stdlib's own text parsers/encoders (`encoding.json`,
`encoding.yaml`, `path.fnmatch`, `text`, ...). No on-disk corpus persistence and
no coverage-guided input selection either (unlike `go test -fuzz`'s
`testdata/fuzz/`): both need build/discovery tooling this module has never had.


---

## 95.5 Fixtures (`test.fixture`)

The sub-module `test.fixture` (`import test.fixture`) holds what a test that drives files
and processes needs around the assertions: pure Koloq over `fs`, `process`, `os`, `time`
and `net.socket`.

```koloq no-check
test.fixture.write_tree(dir: string, files: map<string, string>)    // relative path -> text
test.fixture.read_tree(dir: string) -> map<string, string>          // what write_tree writes
test.fixture.run(argv: array<string, 0>) -> process.Output          // 60 s, test's cwd and env
test.fixture.run(argv, cwd: string, env: map<string, string>, seconds: int32) -> process.Output
test.fixture.with_env(name: string, value: string, body: fn())       // value back after body
test.fixture.free_port() -> uint16                                   // a free port of 127.0.0.1
test.fixture.assert_text_eq(actual: string, expected: string)        // the line where they part
test.fixture.assert_file_eq(actual: string, file: string)

var bg : test.fixture.Background = test.fixture.Background.start(argv, cwd, env)
bg.wait_line(text: string, timeout: time.Duration) -> bool          // printed it in time
bg.output() -> string                                               // what it printed so far
bg.signal(sig: enum os.signal.Signal)                                   // SIGINT: a Ctrl-C (POSIX)
bg.wait_exit(timeout: time.Duration) -> int32                       // its exit code, -1 if still running
bg.stop()                                                           // killed, then reaped
```

The standard error of a background process is discarded; `output` is its standard output.

A test that starts a server, then runs a client against it:

```koloq no-check
import test.fixture
import process
import time

var env : map<string, string> = {"PORT": "{test.fixture.free_port()}"}
var server : test.fixture.Background = test.fixture.Background.start(["kqvm", "server.kqx"], "", env)
test.assert_true(server.wait_line("listening", time.Duration.from_seconds(10)))
var out : process.Output = test.fixture.run(["kqvm", "client.kqx"], "", env, 30)
test.fixture.assert_file_eq(process.stdout_string(out), "references/client.ref")
server.stop()
```

**Limitations.** `stop` kills the process it started, not what that process started: a
shell that runs a long command should `exec` it (`sh -c "echo ready && exec sleep 30"`),
or the command outlives the test and keeps its output open. `with_env` gives a variable
that did not exist the empty string back, not its absence (`os` cannot remove one).
`free_port` probes by binding: another process can take the port before the test does.

## 95.6 The timers' clock (`test.clock`)

The sub-module `test.clock` (`import test.clock`) puts the actors' timers on a clock the
test moves itself: a test of an expiry, a retry or a periodic task does not sleep for it.

```koloq no-check
test.clock.manual()                 // the timers' clock stops where the real one is
test.clock.advance(ms: int64)       // moves it on: the timers due by then fire
class test.clock.ClockException     // advance before manual(), or a negative duration
```

After `manual()`, a timer (`scheduleTimer`, `scheduleOnce`, `scheduleAt`) fires only when
`advance` moves the clock past its deadline; the timers due fire in the order of their
deadlines, and a periodic timer fires once for the periods it missed, then stays on its
grid. A timer armed before `manual()` keeps the delay it had left; a second `manual()`
does nothing. Only the actors' timers follow this clock: `time.now`, `time.monotonic`,
`time.sleep`, the deadline of an `await` and the restarts of supervision keep the real one.

```koloq
import io
import time
import test.clock

actor class Session extends Actor {
    var expired : bool

    fn init() {
        self.expired = false
    }

    fn open() {
        self.scheduleOnce("expiry", 30000)    // 30 s
    }

    override fn onTimer(name : string) var {
        self.expired = true
    }

    fn is_expired() -> bool {
        return self.expired
    }
}

fn main() {
    test.clock.manual()
    var s = spawn<Session>()
    await s.open()
    test.clock.advance(29999)
    time.sleep(time.Duration.from_millis(50))
    var early : bool = await s.is_expired()
    test.clock.advance(1)
    time.sleep(time.Duration.from_millis(50))
    var late : bool = await s.is_expired()
    io.println("{early} {late}")              // false true
}
```

**Limitations.** `advance` hands the timers due to the VM's timer thread, which puts their
firings in the mailboxes a moment later: a call sent right after `advance` can be served
before them, so the test waits a little (as above) before it reads what they did. The clock
is the program's: every actor of the program shares it, and it cannot go back to real time.

## Example Demonstrator

A complete, runnable demonstrator program covering test suites and micro-benchmarks is available in [`doc/lang/demo/test_bench/`](../demo/test_bench/):
- [`main.kq`](../demo/test_bench/src/main.kq)
- [`README.md`](../demo/test_bench/README.md)

---

Continue to [`log`](96-log.md).
