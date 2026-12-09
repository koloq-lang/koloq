# Koloq Standard Library Demo: `resources`

This demonstration shows the **`resources`** standard library module: the non-code files
of a package — catalogs, templates, data — shipped in its `resources/` directory and
found **by package name**, wherever the program is started from.

---

## Features Covered

1. **Shipping resources (`[resources]` of `koloq.toml`)**:
   - `resources/` beside `src/`, deployed by `koloq build` into
     `target/<profile>/resources/resources_demo/`.
   - `exclude = ["drafts/"]`: a draft that stays out of the build.
2. **Reading them (`resources.list`, `resources.read_text`)**:
   - The greetings of a catalog directory, listed and read.
   - A template filled in.
3. **What is not there (`resources.exists`, `ResourceException`)**:
   - A missing resource, tested first, then caught.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p resources_demo`. koloq builds the demo, deploys its
resources beside it in `doc/lang/demo/target/debug/`, then runs it. The program built runs
from anywhere: `kqvm doc/lang/demo/target/debug/resources_demo.kqx` finds its resources next
to it.
