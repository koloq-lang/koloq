# Demo: `decimal` — Fixed-Precision Decimal Arithmetic

## Overview
This demo shows how the `decimal` module guarantees strict numerical correctness for monetary and financial computations:
1. **Binary Floating-Point Imprecision vs. Exact Decimals**: Demonstrating the contrast between `float64` (`0.1 + 0.2 = 0.30000000000000004`) and `Decimal` (`0.1 + 0.2 = 0.3`).
2. **Commercial Ledger Calculations**: Computing multi-item enterprise invoices with unit pricing, discounts, and VAT tax assessment.
3. **Controlled Division & Banker's Rounding**: Using `.div(other, scale, mode)` and `.round(scale, mode)` with `RoundingMode.HALF_EVEN` (banker's rounding), and amounts rounded to cents.

## Structure
- `src/main.kq`: The complete invoice calculation program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p decimal_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

