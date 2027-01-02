// Proposal B: an A5 booklet, one page per topic, prose and examples at a comfortable size.
#import "common.typ": *
#show: base.with(paper-size: "a5", margin: (x: 12mm, top: 12mm, bottom: 14mm), size: 9pt)

#let page-no = context counter(page).display()
#set page(footer: context [
  #set text(size: 7pt, fill: grey)
  #grid(columns: (1fr, auto), [Koloq quick card · booklet], counter(page).display())
])
#let title(n, t, lead) = {
  grid(columns: (1fr, auto), align: horizon,
    { text(size: 19pt, weight: "bold")[#text(fill: blue)[#n]]; h(2.5mm); text(size: 10pt, fill: grey)[#t] }, logo(h: 6mm))
  v(0.5mm)
  bar(h: 1.6mm)
  v(2mm)
  text(fill: grey, style: "italic", lead)
  v(3mm)
}
#let h2(t) = { v(2mm); text(size: 10.5pt, weight: "bold", fill: blue, t); v(0.5mm) }
#let note(body) = block(stroke: (left: 2pt + violet), inset: (left: 3mm, y: 1mm), body)

// ---- cover
#page(footer: none, margin: 0mm)[
  #rect(width: 100%, height: 100%, fill: ink, inset: 16mm)[
    #logo(h: 13mm, dark: true)
    #v(1fr)
    #text(fill: white, size: 30pt, weight: "bold")[Quick card]
    #v(2mm)
    #text(fill: cyan, size: 13pt)[The language in a booklet: one page a topic]
    #v(6mm)
    #rect(width: 40mm, height: 2mm, fill: brand, radius: 1pt)
    #v(4mm)
    #text(fill: rgb("#CBD5E1"), size: 9pt)[Sample pages: *Actors* and *Exceptions*. \ Every example compiles with `kqc`.]
    #v(20mm)
  ]
]

// ---- actors 1
#title("Actors", "Concurrency without locks", [An actor handles one message at a time, so its fields need no lock. Koloq has no threads and no shared mutable state in user code.])
#code("actor-counter", size: 8pt)
#h2("What to notice")
- An actor is *spawned*, never built with #inline("Counter()").
- #inline("c.add(2)") sends and goes on. #inline("await c.total()") sends, then waits for the reply.
- A method that changes a field is #inline("var"); otherwise `KQC-E241`.
- Messages from one sender to one actor are handled in the order sent, awaited or not.

#h2("Three ways to call")
#table(columns: (auto, 1fr), stroke: none, column-gutter: 3mm, inset: (x: 0mm, y: 1.8mm),
  inline("a.m(x)"), [fire-and-forget; a result is dropped],
  inline("var r = await a.m(x)"), [wait for the reply],
  inline("var f = async a.m(x)"), [keep a #inline("future<T>"); #inline("await f") when needed],
)
#code-err("actor-err-reply", size: 8pt)
#note[A reply needs #inline("await") or #inline("async"): `KQC-E299`. And #inline("await") never sits inside an expression: assign it first.]

#pagebreak()
// ---- actors 2
#title("Actors", "Many at once, and what crosses", [Fan out with futures; hand data over with #inline("mov"), or copy it with #inline("clone").])
#code("actor-async", size: 8pt)
#inline("all_responses") returns the results in input order, and raises the first failure once all have finished. #inline("first_response") gives the first future *of the array*, not the fastest.
#h2("Crossing from one actor to another")
#code("actor-mov", size: 8pt)
#code-err("actor-err-mov", size: 8pt)
#table(columns: (1fr, auto), stroke: none, inset: (x: 0mm, y: 1.4mm),
  [numbers, strings, enums, actor references, literals], [as is],
  [an array, map or instance in a variable], [#inline("mov x") or #inline("clone x")],
  [a call result, a field], [#inline("clone") it],
  [a raw pointer], [never],
)
#note[After #inline("mov x"), #inline("x") is unusable. #inline("mov") is for messages only.]

#pagebreak()
// ---- exceptions
#title("Exceptions", "Signal, catch, clean up", [An exception is an object of a class that extends #inline("Exception"). #inline("throw") raises it; #inline("try") handles it.])
#code("exception-custom", size: 7.4pt)
#h2("The clauses")
#table(columns: (auto, 1fr), stroke: none, column-gutter: 3mm, inset: (x: 0mm, y: 1.1mm),
  inline("catch (e : C)"), [a #inline("C") or any subclass; the first matching clause wins],
  inline("catch (e : A | B)"), [either class],
  inline("else"), [nothing was raised],
  inline("finally"), [always, even after #inline("return") or #inline("break")],
)
#pagebreak()
#title("Exceptions", "As a value, and rethrow", [A #inline("try") can give a value; a #inline("catch") can pass the exception on.])
#code("exception-value", size: 8pt)
- #inline("try e catch (x : C) d") gives a value: one expression per clause, of the type of #inline("e"); no #inline("else"), no #inline("finally") (`KQC-E108`).
- #inline("rethrow") only inside a #inline("catch"); #inline("throw e from c") records #inline("c") as the cause.
#note[Uncaught out of #inline("main"): exit status 1, the type, the message and a stack trace on the error output.]
