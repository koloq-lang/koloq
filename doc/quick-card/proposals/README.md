# Quick card: format proposals

Four formats for the Koloq quick card, each made on the same two witness sections,
**Actors** and **Exceptions**, so they can be judged on real pages. The final card is not
written here.

| | Format | Witness pages | PDF | Pages (PNG) |
|---|---|---|---|---|
| A | Double-sided A4 sheet, three dense columns | 2 (recto, verso) | [a-sheet.pdf](pages/a-sheet.pdf) | [1](pages/a-sheet-1.png) [2](pages/a-sheet-2.png) |
| B | A5 booklet, one page a topic | 5 (cover + 4) | [b-booklet.pdf](pages/b-booklet.pdf) | [1](pages/b-booklet-1.png) [2](pages/b-booklet-2.png) [3](pages/b-booklet-3.png) [4](pages/b-booklet-4.png) [5](pages/b-booklet-5.png) |
| C | Table "syntax → what it does" (A4) | 2 | [c-table.pdf](pages/c-table.pdf) | [1](pages/c-table-1.png) [2](pages/c-table-2.png) |
| D | Annotated examples (A4) | 2 | [d-annotated.pdf](pages/d-annotated.pdf) | [1](pages/d-annotated-1.png) [2](pages/d-annotated-2.png) |

## The proposals

Estimates for the whole language (lexicon, types, declarations, expressions and
statements, functions, classes and interfaces, exceptions, memory, actors, modules, native
interface: eleven topics) are extrapolated from the space the two witness sections take.

### A. The dense A4 sheet

One topic takes a half to two thirds of a side: the call forms and the rules as small
tables, the example programs in a narrow column, the errors with their `KQC-E` code.

- **Whole language:** about 3 sheets, 6 sides. One sheet holds the witness and is a useful card
  on its own.
- **For:** a programmer who knows another language and wants the forms and the rules to
  hand, printed.
- **Gives up:** explanation. A rule is one line; a beginner does not learn *why*. Examples
  are short and lose their comments (narrow columns).
- **Stays right:** examples come from compiled files (below); the tables are written by
  hand next to them.

### B. The A5 booklet

One topic takes a page or two at a comfortable size: a lead sentence, a whole example,
what to notice, the error cases.

- **Whole language:** about 24 pages, against the 4 to 8 the brief suggests. Actors and
  exceptions each needed two pages; one page a topic does not hold them. Fewer pages means
  dropping examples, which is format A.
- **For:** the beginner who leaves the guide and wants something to flip through.
- **Gives up:** the "card" itself: it is a small manual. Hardest to keep next to the screen.
- **Stays right:** same compiled examples; the prose is the largest part to maintain.

### C. The table, syntax → what it does

Each row is one form and its effect; errors are rows too. No program is shown whole.

- **Whole language:** about 7 A4 pages.
- **For:** a confirmed programmer who looks a form up.
- **Gives up:** context. A row says what `async a.m(x)` does, not how it fits in a program;
  the order of reading is lost. A row is a fragment, so it cannot be compiled on its own:
  the build checks the claims through the example files (every rule that names an error
  code has a file that fails with it), but the rows themselves are hand written.
- **Stays right:** the weakest of the four on this point: the link between a row and the
  example that proves it is by convention.

### D. Annotated examples

A real program, numbered marks on its lines, the explanation beside it.

- **Whole language:** about 9 A4 pages.
- **For:** the beginner, and whoever learns by reading a program.
- **Gives up:** density and lookup. To find a rule, one must find the example that shows
  it; rules the example does not show are missing.
- **Stays right:** the best of the four: the listing is the compiled file, and the marks are
  line numbers, so a change of a line shows.

## Recommendation

**Format A**, with the three tables of C inside it (the call forms, what crosses, the
clauses) and, where a rule needs a line-by-line reading, D's numbered marks on one
example.

- It is the only one that is really a *card*: about 3 sheets for the whole language, printable,
  beside the keyboard. B is 24 pages; C and D are 7 to 9 and neither prints as a card.
- The guide already serves the beginner who wants explanation. A card is for the
  programmer who needs the form and the rule at a glance; A is the densest format that is still readable.
- A keeps the errors with their code, which is what one needs when kqc refuses a line.
- The cost is the small type. The witness is set at 8 pt with 6.9 pt code, which reads
  on paper but not on a phone; a PDF made for screens would be format D.

## How it is built and kept right

```
build.sh             checks the examples, then renders every proposal
check-examples.sh    compiles and runs every file of examples/
examples/*.kq        whole programs, the source of every listing on a page
examples/*.expect    `ok` and the expected output, or `error KQC-Exxx`
*.typ                the pages (Typst); common.typ holds the colors, fonts and the listing function
brand/               the Koloq logo
pages/               the PDFs and the PNGs, as built
```

- A listing on a page is read from `examples/<name>.kq` at build time (the part between the
  `// card:begin` and `// card:end` lines, or all of it): a page cannot show code that was not compiled.
- `check-examples.sh` compiles each file with `kqc`, runs it and compares its output with
  `<name>.expect`; an error example must fail with exactly the announced code. The build
  stops on the first difference, so a toolchain change that alters a message or a code
  breaks the build instead of the card.
- The build also refuses a page that carries an internal reference (a task or decision
  number).
- The examples were checked with `kqc 1.0.0-rc.3+b38.dev` (build 38) and all pass.
  Checking a card means running `build.sh` on the toolchain of the release it documents.

While making them, the check corrected two things the first draft had wrong: `catch`
without a type is written `catch { ... }`, not `catch (e)`; and `await self().m()` needs an
`m` that returns a value.

## Charter

- Logo: the horizontal Koloq logo (`brand/`), light version on the pages, dark on the booklet cover.
- Colors: the brand gradient (`#00F0FF`, `#0052FF`, `#7928CA`), ink `#0F172A`, paper `#F8FAFC`.
- Language: English, as the specification.
- Fonts: the site's fonts are not installed as TrueType here, so the pages use Noto Sans and
  DejaVu Sans Mono. Switching to the charter fonts is one line of `common.typ` once they are
  available to Typst.
