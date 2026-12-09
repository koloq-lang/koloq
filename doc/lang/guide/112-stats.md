# 112. `stats`

`stats` is descriptive statistics over `array<float64, 0>` — the Koloq
counterpart of Python's `statistics`.

```koloq
import stats
```

An empty sample (or one too small for the requested measure) raises
`StatsException` (extends `Exception`, see [`root`](48-root.md)).
`try` used as a value ([37.11 bis](37-exceptions.md#3711-bis-try-used-as-a-value)) gives a
fallback:

```koloq
var empty : array<float64, 0> = []
var m : float64 = try stats.mean(empty) catch (e : stats.StatsException) 0.0   // 0.0
```

## 112.1 Totals

```koloq no-check
stats.sum(data: array<float64,0>) -> float64          // 0.0 for an empty sample
stats.min_of(data) -> float64                          // throws if empty
stats.max_of(data) -> float64
stats.range_of(data) -> float64                        // max - min
```

## 112.2 Central Tendency

```koloq no-check
stats.mean(data) -> float64
stats.harmonic_mean(data) -> float64                   // every value must be > 0
stats.median(data) -> float64                          // mean of the two middle values if n is even
stats.median_low(data) -> float64                      // always an element of the sample
stats.median_high(data) -> float64
stats.mode(data) -> float64                            // most common; first-seen on a tie
stats.multimode(data) -> array<float64,0>              // every value tied for most common, in first-seen order; [] for an empty sample
```

## 112.3 Spread

```koloq no-check
stats.variance(data) -> float64                        // sample, / (n-1); throws if n < 2
stats.pvariance(data) -> float64                       // population, / n
stats.stddev(data) -> float64                          // sqrt(variance)
stats.pstddev(data) -> float64                         // sqrt(pvariance)

stats.quantile(data, q: float64) -> float64            // q in [0, 1], linear interpolation (R-7 / NumPy default)
stats.quantiles(data, n: int32) -> array<float64,0>    // n-1 cut points; quantiles(data, 4) are the quartiles
```

```koloq
var d : array<float64, 0> = [2.0, 4.0, 4.0, 4.0, 5.0, 5.0, 7.0, 9.0]
io.println("{stats.mean(d)} {stats.median(d)} {stats.mode(d)} {stats.pstddev(d)}")   // 5.0 4.5 4.0 2.0
io.println("{stats.quantiles(d, 4)}")                                                  // [4.0, 4.5, 5.5]
```

## 112.4 Two-Sample Measures

```koloq no-check
export struct LinearRegression { slope : float64, intercept : float64 }

stats.covariance(x, y) -> float64                      // sample, / (n-1)
stats.correlation(x, y) -> float64                     // Pearson r, in [-1, 1]
stats.linear_regression(x, y) -> struct LinearRegression   // least squares: y ≈ slope*x + intercept
```

All three require `x.len() == y.len() >= 2`; `correlation` also throws if either sample
has zero variance, `linear_regression` if `x` has.

```koloq
var x : array<float64, 0> = [1.0, 2.0, 3.0, 4.0, 5.0]
var y : array<float64, 0> = [2.0, 4.0, 5.0, 4.0, 5.0]
var lr : struct stats.LinearRegression = stats.linear_regression(x, y)
io.println(lr.slope.to_string() + " " + lr.intercept.to_string())   // 0.6 2.2
```

## 112.5 Limitations

- Input is `array<float64, 0>` only — no generic numeric type, no iterator input.
  Convert first.
- `mode` compares floats with `==` — best suited to discrete data.
- `quantile` uses one interpolation method (R-7); the "exclusive" method of
  Python's `statistics.quantiles` is not offered.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/stats/`](../demo/stats/):
- [`main.kq`](../demo/stats/src/main.kq)
- [`README.md`](../demo/stats/README.md)

---

Continue to [`crypto.pkey`](113-crypto.pkey.md).
