# Demo: `stats` — Descriptive Statistics & Linear Regression

## Overview
This demo shows statistical profiling and bivariate analysis using the `stats` standard module:
1. **Univariate Telemetry Metrics**: Computing sum, min, max, range, mean, median, mode, sample variance, and standard deviation ($\sigma$) over latency distributions.
2. **Quantiles & Percentile SLA Analysis**: Extracting quartiles ($Q_1, Q_2, Q_3$) and high percentiles ($P_{95}$) with `.quantile()` and `.quantiles()`.
3. **Bivariate Correlation**: Evaluating sample covariance and Pearson's correlation coefficient ($r$) between concurrent user loads and RAM usage.
4. **Least Squares Linear Regression**: Extracting model parameters (`slope`, `intercept`) from `struct stats.LinearRegression` to fit $y = \text{slope} \cdot x + \text{intercept}$ and forecast capacity requirements.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p stats_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

