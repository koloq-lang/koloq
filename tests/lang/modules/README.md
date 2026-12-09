# Standard-module test suites

Execution tests for the Koloq standard-library modules, one directory per module.

```
tests/lang/modules/
        harness.py            # shared harness: compile -> link -> run -> compare stdout
        <module>/
                tests.py      # pytest cases calling module_test_case(<module>, <program>)
                programs/     # <program>.kq test programs (import <module>, print results)
                references/   # <program>.ref expected stdout (generated in REF_MODE)
```

Each `tests.py` imports the shared harness:

```python
import os, sys
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from harness import module_test_case
```

Prerequisite: the standard library is built (`build/build.sh stdlib`, or `all`):
each module is a `<module>.kqs` in `$KOLOQ_STD_LIB` (a namespace's sub-modules are grouped
into its parent, e.g. `encoding.kqs`).

A new module comes with its test programs here, its guide chapter
(`doc/lang/guide/`, whose examples the `guide` stage runs) and its demo
(`doc/lang/demo/<module>/`); [`CONTRIBUTING.md`](../../../CONTRIBUTING.md) says how to check a change.
