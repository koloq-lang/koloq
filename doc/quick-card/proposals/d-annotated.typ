// Proposal D: annotated examples. A real program, numbered marks, the explanation beside it.
#import "common.typ": *
#show: base.with(margin: (x: 12mm, top: 10mm, bottom: 10mm), size: 8.6pt)

#let head(title, sub) = {
  grid(columns: (auto, 1fr, auto), column-gutter: 4mm, align: horizon,
    logo(h: 8mm), text(size: 15pt, weight: "bold")[#title], text(size: 7.5pt, fill: grey)[#sub])
  v(1mm); bar(); v(3mm)
}
#let mark(n) = box(baseline: 20%, circle(radius: 5pt, fill: violet, inset: 0pt,
  align(center + horizon, text(size: 6.5pt, fill: white, weight: "bold", str(n)))))
#let notes(..items) = {
  for (i, it) in items.pos().enumerate() {
    grid(columns: (auto, 1fr), column-gutter: 2mm, mark(i + 1), it)
    v(1.4mm)
  }
}
// A code block with marks in the right margin at given lines: (line-index: mark)
#let annotated(name, marks, size: 8.5pt) = {
  let lines = example-lines(name)
  block(width: 100%, fill: tint, radius: 3pt, inset: 6pt, breakable: false)[
    #text(font: mono, size: size, {
      for (i, l) in lines.enumerate() {
        grid(columns: (1fr, 8mm), align: (left, right + horizon),
          colorize(l),
          if str(i) in marks { mark(marks.at(str(i))) })
      }
    })
  ]
}
#let pair(code-part, notes-part) = grid(columns: (1.15fr, 1fr), column-gutter: 6mm, code-part, notes-part)

#head("Actors", "Koloq quick card · annotated examples")
#pair(
  annotated("actor-counter", ("0": 1, "1": 2, "3": 3, "13": 4, "14": 5, "15": 6)),
  notes(
    [An actor is a class that extends #inline("Actor"): one message at a time, so no lock on #inline("n").],
    [A field touched only by this actor.],
    [A method that changes a field is #inline("var") (`KQC-E241` otherwise).],
    [#inline("spawn<Counter>()") starts it and gives a reference. Never #inline("Counter()").],
    [Fire-and-forget: send and go on. Messages from one sender arrive in order.],
    [#inline("await") sends, then waits for the reply. #inline("async") would keep a #inline("future<int32>").],
  ),
)
#v(4mm)
#pair(
  annotated("actor-mov", ("2": 1, "3": 2)),
  notes(
    [A variable holding an array, map or instance crosses with #inline("mov"): handed over, #inline("xs") is unusable afterwards (`KQC-E250`). #inline("clone xs") would copy it instead; passing it bare is `KQC-E295`.],
    [The reply shows the data arrived.],
  ),
)
#v(4mm)
#pair(
  annotated("actor-async", ("2": 1, "3": 2, "6": 3)),
  notes(
    [Each #inline("spawn") makes an actor of its own: the four run apart.],
    [#inline("async") sends and keeps a #inline("future<int32>").],
    [#inline("all_responses") waits for all, results in input order. The first failure is raised after all finished.],
  ),
)

#pagebreak()
#head("Exceptions", "Koloq quick card · annotated examples")
#pair(
  annotated("exception-custom", ("0": 1, "2": 2, "9": 3, "17": 4, "21": 5, "23": 6)),
  notes(
    [An exception is an object of a class that extends #inline("Exception").],
    [#inline("super.init()"), then #inline("self.message"): the text the handlers read.],
    [#inline("throw") raises it, leaving #inline("area"). Uncaught out of #inline("main"): exit status 1 and a stack trace.],
    [The first #inline("catch") whose class matches (or a base of it) takes it.],
    [#inline("else") runs only when nothing was raised.],
    [#inline("finally") always runs, even after #inline("return") or #inline("break").],
  ),
)
#v(4mm)
#pair(
  annotated("exception-value", ("1": 1, "9": 2)),
  notes(
    [#inline("try e catch (x : C) d") is a value: #inline("-1") stands in when the lookup fails.],
    [#inline("rethrow") raises the same exception again, to the handlers outside.],
  ),
)
