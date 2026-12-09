# 143. `display`

`display` shows rich output -- HTML, Markdown, an SVG or PNG image, any MIME type -- where the
host can render it, and a plain-text form everywhere else. Under a Jupyter notebook, whose
Koloq kernel drives [`koloq-repl --json`](appendix-m-koloq-repl.md), a table written as HTML appears as
a table and a PNG as a picture; the same code in a terminal or an ordinary program writes the
text it was given.

```koloq
import display
```

## 143.1 The functions

```koloq no-check
// the API, without bodies
export fn show(mime : string, data : string, text : string = "")
export fn html(html : string, text : string = "")
export fn markdown(md : string)
export fn svg(svg : string, text : string = "")
export fn png(bytes : array<uint8>, text : string = "")
export fn is_rich() -> bool
```

| function | shows | its plain-text form |
|---|---|---|
| `show(mime, data, text)` | `data` as the MIME type `mime` (`"text/html"`, `"application/json"`...) | `text`, or `[<mime>, <n> bytes]` when it is empty |
| `html(html, text)` | an HTML fragment | `text`, or `[text/html, <n> bytes]` |
| `markdown(md)` | Markdown | the Markdown itself |
| `svg(svg, text)` | an SVG document | `text`, or `[image/svg+xml, <n> bytes]` |
| `png(bytes, text)` | a PNG image, from its file's bytes | `text`, or `[image/png, <n> bytes]` |
| `is_rich()` | -- | `true` when a host renders rich output |

Without a host, each call writes its plain-text form on a line of the standard output:

```koloq
display.html("<table><tr><td>a</td><td>1</td></tr></table>", "a = 1")   // prints a = 1
display.markdown("**bold** and `code`")                                  // prints **bold** and `code`
display.png([137, 80, 78, 71])                                           // prints [image/png, 4 bytes]
display.show("application/json", "[1, 2]", "two numbers")                // prints two numbers
io.println("{display.is_rich()}")                                        // prints false
```

Give a `text` whenever the output means something without its rendering: it is what a terminal,
a log or a test reads.

## 143.2 Under a host

A host names a file in the environment variable `KOLOQ_DISPLAY`. Each call then appends one
record to it instead of writing to the standard output: a JSON line in the form of a Jupyter
`display_data`, the data under its MIME type and the text, when one is given, under
`text/plain`:

```
{"data": {"text/html": "<b>hi</b>", "text/plain": "hi"}, "metadata": {}}
```

A PNG goes in base64, as Jupyter expects it. `koloq-repl --json` is such a host: it names a file of
its session, reads it after each entry, and adds what was shown to the entry's response, in a
key `displays` -- the records in the order of the calls, present only when the entry showed
something ([specification](../../tools/spec/koloq-repl/README.md), chapter 7):

```sh
printf '%s\n' '{"id": 1, "entry": "import display"}' \
  '{"id": 2, "entry": "display.html(\"<b>hi</b>\", \"hi\")"}' | koloq-repl --json
```

```
{"koloq-repl":"...","protocol":1}
{"id":1,"kind":"import",...}
{"id":2,"kind":"statement",...,"displays":[{"data":{"text/html":"<b>hi</b>","text/plain":"hi"},"metadata":{}}],"duration_ms":...}
```

The [Koloq kernel for Jupyter](appendix-n-jupyter.md) passes each record on as it is. Another host -- a tool that runs
programs and shows their output -- takes the same channel: set `KOLOQ_DISPLAY` to a file before
starting the program, and read the lines it appended.

`show` throws `io.IOException` when the host's file cannot be written.

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/display/`](../demo/display/):
- [`main.kq`](../demo/display/src/main.kq)
- [`README.md`](../demo/display/README.md)

---

Continue to the appendices, from [Appendix A](appendix-a-grammar.md).
