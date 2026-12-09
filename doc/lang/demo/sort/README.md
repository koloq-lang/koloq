# Demo: `sort` — Array Sorting & Binary Search

## Overview
This demo showcases sorting algorithms, custom three-way comparators, and search routines provided by the `sort` standard module:
1. **Multi-Criterion Comparators**: Writing custom comparator functions (`fn(T, T) -> enum root.Ordering`) implementing compound criteria (e.g. prioritizing even numbers before odd numbers, or secondary descending ranking within primary groups).
2. **Compound Key Sorting**: Sorting structured multi-column data (Department Code ascending, Performance Score descending) with stable ordering.
3. **In-Place Sorting**: `sort.sort_in_place<T>(a)` sorts the array itself (`sort.sorted<T>(a)` would return a sorted copy).
4. **Logarithmic Binary Search**: Locating elements in $O(\log n)$ using `sort.binary_search<T>()` on sorted collections.
5. **Extremums and Floats**: Identifying minimum and maximum values with `.min_by()` and `.max_by()`, as well as sorting floating-point arrays with `sort.sorted<float64>`.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p sort_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

