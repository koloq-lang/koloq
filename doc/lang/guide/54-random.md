# 54. `random`

`random` provides pseudo-random number generation — **not** cryptographically secure
(see [`crypto`](86-crypto.md) for that). It offers two API levels:

- **Module-level convenience functions**, built on a single global generator held by the
  VM, seeded from the clock at first use and re-seedable with `seed(...)`.
- **`Rng`**, a class whose state lives in the instance, giving independent, reproducible
  sequences (a pure-Koloq SplitMix64 generator).

```koloq
import random
```

## 54.1 The Global Generator

| Function | Description |
|---|---|
| `random.seed(value: uint64)` | Reseeds the global generator (makes it reproducible) |
| `random.rand_int(lo: int64, hi: int64) -> int64` | Uniform integer in `[lo, hi)`. Throws `RandomException` if `lo >= hi` |
| `random.rand_float() -> float64` | Uniform float in `[0.0, 1.0)` |
| `random.rand_bool() -> bool` | `true`/`false` with probability 0.5 |
| `random.rand_gaussian(mean: float64, stddev: float64) -> float64` | Normal distribution (Box–Muller). Throws `RandomException` if `stddev <= 0` |

```koloq
random.seed(2024)
var a : int64 = random.rand_int(1, 7)   // reproducible: same seed -> same draw
```

Every array also gets `choice()`, `choice_weighted(weights)`, and `shuffle()` (on a
dynamic array), all driven by the global generator:

```koloq
var deck : array<int32, 0> = [1, 2, 3, 4, 5, 6]
deck.shuffle()                                    // in place, Fisher-Yates
var card : int32 = deck.choice()                  // throws OutOfBoundException if empty

var loot : array<string> = ["common", "rare", "epic"]
var drop : string = loot.choice_weighted([0.70, 0.25, 0.05])
```

`choice_weighted` throws `RandomException` if `weights` has a different length than the
array, contains a negative value, or sums to `<= 0`.

## 54.2 `Rng` — an Independent, Seeded Generator

```koloq no-check
export class Rng {
    fn init()                                        // seeded from the global generator
    static fn with_seed(seed: uint64) -> Rng         // deterministic sequence
    fn next_u64() var -> uint64
    fn int_range(lo: int64, hi: int64) var -> int64
    fn next_float() var -> float64                   // [0.0, 1.0)
    fn next_bool() var -> bool
    fn gaussian(mean: float64, stddev: float64) var -> float64
    fn choice<T>(items: array<T>) var -> T
    fn choice_weighted<T>(items: array<T>, weights: array<float64>) var -> T
    fn shuffle<T>(var items: array<T>) var
}
```

Two `Rng` instances created with the same seed produce **identical** sequences,
independently of the global generator and of each other:

```koloq
var g1 : random.Rng = random.Rng.with_seed(123)
var g2 : random.Rng = random.Rng.with_seed(123)
io.println("{g1.int_range(0, 100) == g2.int_range(0, 100)}")   // true
```

## 54.3 Limitations

- `random` is **not** cryptographically secure: use [`crypto`](86-crypto.md) for keys,
  tokens and nonces.
- `Rng.choice(items)`, `Rng.choice_weighted(items, weights)` and `Rng.shuffle(items)` take
  the array as an argument and draw from the instance; the array forms of §54.1
  (`arr.choice()`, ...) always draw from the global generator.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/random/`](../demo/random/):
- [`main.kq`](../demo/random/src/main.kq)
- [`README.md`](../demo/random/README.md)

---

This closes Part XIII. Continue to Part XIV, [`collections`](55-collections.md).
