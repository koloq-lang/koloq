# A sales report for a notebook (`display`)

A quarterly sales report shown three ways, each with a plain-text form:

1. **An HTML table** of the four regions (`display.html`), its text form the same table
   aligned in columns.
2. **A Markdown summary**, the total and the best region (`display.markdown`), whose text form
   is the Markdown itself.
3. **An SVG bar chart**, one bar per region (`display.svg`), its text form one sentence.

Under a host that renders rich output -- a Jupyter notebook, through `koloq-repl --json`, sets
`KOLOQ_DISPLAY` -- the table, the summary and the chart are rendered. In a terminal the
program prints the text forms, the same on every run.

To see what a host receives, name a file yourself:

```bash
KOLOQ_DISPLAY=/tmp/displays.jsonl koloq run
cat /tmp/displays.jsonl      # one display_data a line
```

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p display_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.
