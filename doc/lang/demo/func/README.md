# Demo: `func` — Higher-Order Functions & Combinators

## Overview
This demo illustrates functional programming constructs and combinators provided by the `func` module:
1. **Partial Application**: Generating specialized single-argument functions from binary functions using `func.partial<A, B, R>(f, first)`.
2. **Function Composition**: Combining operations into a pipeline where output flows forward using `func.compose<A, B, C>(g, h)`.
3. **Currying**: Transforming multi-parameter functions into chains of unary functions using `func.curry<A, B, R>(f)`.
4. **Eager Forward Pipelines**: Chaining data transformations through `func.pipe3<A, B, C, D>(val, f1, f2, f3)`.
5. **Argument Manipulation & Repetition**: Swapping arguments of non-commutative operations with `func.flip()`, and applying iterative functions with `func.repeat()`.
6. **Result Memoization**: Caching return values of pure computations across invocations with `func.Memoizer<K, V>`.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p func_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

