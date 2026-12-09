# Demo: `math/02_special_functions_analysis` — Special Functions & Analysis

## Overview
This demo explores non-elementary mathematical utilities and analysis functions in Koloq:
1. **Mathematical Constants**: Standard constants including `math.PI`, `math.TAU`, `math.E`, `math.SQRT2`, `math.LN2`, `math.LN10`.
2. **Hyperbolic Trigonometry**: Applying `.cosh()`, `.sinh()`, and `.tanh()` to model physics curves (such as the catenary curve of hanging cables).
3. **Logarithmic & Exponential Equivalences**: Testing base-$e$, base-10, and base-2 logarithms alongside the `.exp()` inverse.
4. **Number Theory & Interpolation**: Demonstrating `math.gcd()`, `math.lcm()`, and linear interpolation (`math.lerp()`).
5. **Rounding & Extremums**: Comparing `.floor()`, `.ceil()`, `.round()`, `.trunc()`, as well as `math.inf()` and `math.nan()`.

## Structure
- `src/main.kq`: Source file.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p math_special_functions_analysis_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

