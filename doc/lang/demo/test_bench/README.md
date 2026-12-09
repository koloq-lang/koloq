# Koloq Unit Testing & Micro-Benchmarking Suite Demonstrator

This demonstrator shows how to write structured unit test suites with setup/teardown lifecycle hooks, comprehensive assertion checking, and automated micro-benchmarks with `ns/op` reporting using `test` and `test.bench`.

---

## Key Concepts Demonstrated

1. **Unit Testing Framework (`test`)**:
   - Condition assertions: `test.assert_true(cond, msg)`, `test.assert_false(cond, msg)`.
   - Exact value comparisons: `test.assert_eq<T>(a, b)`, `test.assert_ne<T>(a, b)`.
   - Floating-point approximate equality: `test.assert_near(actual, expected, tolerance)`.
   - Exception boundary verification: `test.assert_throws(throwing_fn)`.

2. **Test Suites & Fixture Lifecycle**:
   - Creating named suites: `test.TestSuite("SuiteName")`.
   - Per-case setup hooks: `suite.set_setup(setup_fn)`.
   - Per-case teardown hooks: `suite.set_teardown(teardown_fn)`.
   - Case registration: `suite.add("case_name", case_fn)`.

3. **Test Runner & Execution Summary**:
   - Registering suites in `test.TestRunner()`.
   - Running all test cases with `runner.run_and_report()`.
   - Reporting passed, failed, errored, and skipped case statistics.

4. **Automated Micro-Benchmarking (`test.bench`)**:
   - Creating benchmark workloads as parameterless `fn()`.
   - Registering benchmarks with `test.bench.BenchRunner()`.
   - Automatic round iteration tuning targeting a specified duration (`b_runner.set_min_millis(ms)`).
   - Standard Go-style performance formatting reporting the iterations run and the cost per operation in nanoseconds (`ns/op`).

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p test_bench_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

