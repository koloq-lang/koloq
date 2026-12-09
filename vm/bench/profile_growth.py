"""profile_growth.py small.prof large.prof [input_ratio]: per-function instruction growth.

Finds the functions whose cost grows faster than a tool's input: a tool is run on two
input sizes under bin/kqvm-prof with KQVM_PROFILE_TOP=0 (every function), and the
"kqvm function profile (instructions)" section of its stderr is saved as <name>.prof:

    KQVM_PROFILE_TOP=0 KQVM_PROFILE_OUT=err vm/bin/kqvm-prof $KOLOQ_STD_BIN/kqx/kqdoc.kqx -- build ...
    awk '/=== kqvm function profile \(instructions\)/{p=1;next} /^=== /{if(p)exit} p' err > small.prof

(`make bin/kqvm-prof`; the report also gives each function's self time, allocations and natives:
include/kqvm/profile.h.)

A function whose count grows faster than the whole program's is a candidate for a
superlinear algorithm; its share in the large run says whether it matters. Instruction
counts are deterministic, so the machine's load does not matter here -- but they are not
time: the gain of a fix is measured in A/B wall-clock afterwards (2026-11-01: 12 % of the
instructions of a cold koloq build in one linear scan were 5 % of its time, 50 % of
koloq-doc's in its navigation were 43 % of its time).
"""
import sys


def load(path):
    d = {}
    for line in open(path):
        parts = line.split(None, 2)
        if len(parts) == 3 and parts[0].isdigit():
            d[parts[2].strip()] = int(parts[0])
    return d


small, large = load(sys.argv[1]), load(sys.argv[2])
ratio_in = float(sys.argv[3]) if len(sys.argv) > 3 else None
ts, tl = sum(small.values()), sum(large.values())
print(f"total instructions: small={ts:,} large={tl:,} growth={tl/ts:.1f}x"
      + (f" (input x{ratio_in:g})" if ratio_in else ""))
rows = []
for fn, c in large.items():
    s = small.get(fn, 0)
    g = c / s if s else float("inf")
    rows.append((c / tl, g, c, s, fn))
print(f"\n{'share':>7} {'growth':>7} {'large':>14} {'small':>12}  function   (top 25 by share in the large run)")
for sh, g, c, s, fn in sorted(rows, reverse=True)[:25]:
    print(f"{100*sh:6.2f}% {g:7.1f}x {c:14,} {s:12,}  {fn}")
print(f"\n{'share':>7} {'growth':>7} {'large':>14} {'small':>12}  function   (growth above 1.5x the total's, share >= 0.3%)")
for sh, g, c, s, fn in sorted(rows, key=lambda r: -r[1]):
    if sh >= 0.003 and g > 1.5 * tl / ts:
        print(f"{100*sh:6.2f}% {g:7.1f}x {c:14,} {s:12,}  {fn}")
