# Demo: `math/01_ballistics_simulation` — 2D Ballistics Kinematics

## Overview
This demo shows practical application of trigonometry and vector math using the `math` module in Koloq:
1. **Trigonometric Functions**: Converting angles with `.to_radians()` and `.to_degrees()`, computing horizontal and vertical vector components using `.cos()` and `.sin()`.
2. **Euclidean Geometry**: Calculating instantaneous projectile velocity using `.hypot(curr_vy)` and impact angle with `.atan2(curr_vx)`.
3. **Kinematic Modeling**: Stepping through time $t \in [0, t_{flight}]$ to calculate horizontal position $x(t) = v_x \cdot t$ and vertical position $y(t) = v_y \cdot t - \frac{1}{2} g t^2$.
4. **ASCII Trajectory Profiling**: Dynamically rendering altitude bars for quick visual feedback in terminal environments.

## Structure
- `src/main.kq`: The complete simulation program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p math_ballistics_simulation_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

