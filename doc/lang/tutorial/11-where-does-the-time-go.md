# 11. Where does the time go

`shop report` reads a day of events. On a big day, you want to know where its time and its
memory go before you change anything. You profile it, find what holds the memory, change
one thing, and compare.

This step shows no figures: they depend on your machine. Read your own.

## A big day

Make a file of many events, for instance with the shell:

```sh
for i in $(seq 1 3000); do
    echo "sold lamp 1"; echo "sold bulb 2"; echo "refused sofa not sold"
done > events.txt
```

## Profile it

`koloq profile` builds the program, runs it under the profiler with your arguments and
your input, and prints the report. `--heap` adds what the memory holds at its peak:

```sh
koloq profile --heap --out day.kqprof -- report < events.txt
```

The program's own output comes first, then the profile, on the error stream, in sections:

- **functions by inclusive time**: each function with everything it called. `main`,
  `shop_cli_run` and `shop_cli_report` lead, since every sample falls under them;
- **functions by self time**: what each function spent in its own code. Natives and the
  collector have names between brackets: `[native io_stdin_read]`, `[gc young]`;
- **heap**: the collections, and how much memory was live at most;
- **live objects at the peak**: what the memory held at its highest, by type, and **where
  those objects were born**, by function and line.

On this run, the live objects at the peak are mostly the day's events (`shop_reports_Event`)
and the strings read from the input, born in `shop_cli_report`, at the lines that append to
`events`. The program keeps the whole day in memory, though the report needs only the
counts.

## Read it again, differently

The profile is in `day.kqprof`; `koloq-prof` reads it again without running anything:

```sh
koloq-prof report --lines day.kqprof          # the hottest source lines
koloq-prof report --heap day.kqprof           # the heap, in more detail
koloq-prof annotate day.kqprof cli/cli.kq     # the file, each line with its share
```

A source file is named as the profile names it, from `src/`: `cli/cli.kq`.

In VS Code, open `day.kqprof` from the explorer: the extension shows the same views, and puts
each line's share in the margin of the source. *Koloq: Profile Program* makes a profile
without the terminal.

## Change one thing

`Day` can count an event as it comes, so `report` needs no array of events. Give `Day` a
method:

```koloq from=shop/11/src/reports/reports.kq#add
/# Counts one more event. #/
fn add(event : Event) var {
    match (event) {
        Event.Sold: self.sold.add(event.code, event.quantity)
        Event.Refused: self.refused += 1
    }
}
```

and let `report` add each event as it reads it:

```koloq from=shop/11/src/cli/cli.kq#report
// `report`: the day's report, from the events on standard input, one a line:
// `sold <code> <quantity>` or `refused <code> <reason>`.
fn report(catalog : cat.Catalog) -> int32 {
    var day = shop.reports.Day()
    var input = io.stdin()
    var line = input.read(4096)
    while line != "" {
        val words = line.trim().split(" ")
        if words.len() >= 3 and words[0] == "sold" {
            day.add(shop.reports.Event.Sold { code: words[1], quantity: cast<int64>(words[2]) })
        } else if words.len() >= 3 and words[0] == "refused" {
            day.add(shop.reports.Event.Refused { code: words[1], reason: words.slice(2, words.len()).join(" ") })
        }
        line = input.read(4096)
    }
    for var text in shop.reports.summary(catalog, day) {
        io.println(text)
    }
    return 0
}
```

`day_of` now calls `day.add` too; the tests still pass.

## Compare

```sh
koloq profile --heap --out day2.kqprof -- report < events.txt
koloq-prof diff day.kqprof day2.kqprof
```

`koloq-prof diff` lists each function's time before and after, and the difference. The
collector's lines (`[gc young]`, `[gc full]`) shrink, and `shop_reports_day_of` no longer
appears under `report`. In the heap section, `max_live_mb` falls to almost nothing: the
peak now holds the catalog and a few strings, no longer the day's events. A run on a busy machine varies: compare runs made the same way, and
profile again before you trust a small difference.

## What you learned

- `koloq profile -- <arguments>` runs the program under the profiler and reports by
  function, by line, and on the heap.
- The live objects at the peak, and where they were born, say what holds the memory.
- `koloq-prof report`, `annotate` and `diff` read a saved profile again.
- Change one thing, profile again, compare.

**Read next**: [the `koloq-prof` appendix](../guide/appendix-l-koloq-prof.md).
Next step: [12. Share it](12-share-it.md).
