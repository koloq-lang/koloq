# Demo: `random` — Monte Carlo & Stochastic Simulation

## Overview
This demo demonstrates stochastic simulation and pseudo-random utilities provided by the `random` module:
1. **Monte Carlo Pi Estimation**: Generating 100,000 coordinate pairs in the unit square and calculating the proportion falling within a quadrant of the unit circle ($x^2 + y^2 \le 1$) to approximate $\pi \approx 3.1416$.
2. **Weighted Probability Sampling**: Using `.choice_weighted()` to simulate loot tables with exact probability distributions (70% Common, 20% Rare, 8% Epic, 2% Legendary).
3. **In-Place Array Shuffling**: Shuffling an integer array using the Fisher-Yates algorithm via `.shuffle()`, followed by random sampling with `.choice()`.
4. **Deterministic Pseudorandom Streams**: Initializing `Rng.with_seed(seed)` to produce identical, reproducible random sequences across independent streams.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p random_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

