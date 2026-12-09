Write a Koloq program with a base class `Shape` whose virtual method `area() -> float64` is overridden by `Circle` (radius), `Rect` (width, height) and `Square` (side), and a virtual `name() -> string` returning `circle`, `rect` or `square`.

Read shapes from standard input, one per line, until the end of input (no blank line): `circle R`, `rect W H`, `square S` (numbers may have decimals). Print each shape as `name area` with the area to two decimals, sorted by area from largest to smallest (input order on a tie), then a last line `total T` (two decimals). Use π = 3.141592653589793.
