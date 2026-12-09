# `appdata` demo

A notebook that keeps its pages in the user's data directory:

- the first run copies the template the package ships (`resources/notebook.txt`) with
  `appdata.seed`; later runs keep what is there;
- each run appends a line, written with `fs.write_text_atomic` (never half written);
- the number of runs is kept in the **state** directory.

```bash
koloq run        # KOLOQ_DATA_HOME=target/debug/data: the user's own data are not touched
koloq run        # "Run 2." is added
```

On a user's machine (no `KOLOQ_DATA_HOME`), the same program writes to
`~/.local/share/appdata_demo` (Linux), `~/Library/Application Support/appdata_demo` (macOS)
or `%APPDATA%\appdata_demo\data` (Windows).

See [chapter 127](../../guide/127-appdata.md).
