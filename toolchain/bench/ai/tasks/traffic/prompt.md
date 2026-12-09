Write a Koloq program modelling a traffic light with an `enum Light { RED, GREEN, YELLOW }` and a function that gives the next state for an event, using `match`.

The light starts `RED`. Read events from standard input, one per line, until the end of input (no blank line):
- `tick`: RED → GREEN → YELLOW → RED;
- `emergency`: the light becomes RED whatever its state;
- anything else: the state does not change, and the program prints `ignored: EVENT`.

After each `tick` or `emergency`, print the new state in lower case (`red`, `green`, `yellow`).
