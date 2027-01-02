// Proposal A: a double-sided A4 sheet, three dense columns.
#import "common.typ": *
#show: base.with(margin: (x: 9mm, top: 9mm, bottom: 8mm), size: 8pt)

#let head(title, sub) = {
  grid(columns: (auto, 1fr, auto), column-gutter: 4mm, align: horizon,
    logo(h: 8mm),
    text(size: 15pt, weight: "bold", fill: ink)[#title],
    text(size: 7pt, fill: grey)[#sub])
  v(1mm)
  bar()
  v(2mm)
}
#let h2(t) = {
  v(1.2mm)
  text(size: 8.6pt, weight: "bold", fill: blue, t)
  v(-1.8mm)
  line(length: 100%, stroke: 0.5pt + rule-grey)
  v(-0.6mm)
}
#let kv(a, b) = grid(columns: (auto, 1fr), column-gutter: 2.5mm, row-gutter: 1.5mm,
  align: (left + top, left + top), inline(a), b)
#let tbl(..rows) = {
  let cells = rows.pos()
  grid(columns: (52%, 1fr), column-gutter: 2.5mm, row-gutter: 1.6mm,
    ..cells.map(c => if type(c) == array { c } else { (c,) }).flatten())
}

// ---------- recto: actors
#head("Actors", "Koloq quick card · 1/2 · concurrency without locks")
#columns(3, gutter: 4mm)[
#h2("The shape")
An actor handles *one message at a time*: its fields need no lock. No threads, no shared mutable state in user code.
#v(1mm)
#code("actor-counter", size: 6.9pt)
#v(1mm)
A method that changes a field is declared #inline("var"), or `KQC-E241`. Messages from one sender to one actor are handled in the order sent.

#h2("Three ways to call")
#tbl(
  ([#inline("a.m(x)")], [fire-and-forget; a result is dropped]),
  ([#inline("await a.m(x)")], [wait for the end of #inline("m")]),
  ([#inline("var r = await a.m(x)")], [wait for the reply]),
  ([#inline("var f = async a.m(x)")], [a #inline("future<T>"); #inline("await f") later]),
  ([#inline("var r = a.m(x)")], [#text(fill: err)[error `KQC-E299`]: a reply needs #inline("await")]),
)
#v(1mm)
#code-err("actor-err-reply", size: 6.9pt)
`await` and `async` start a statement, a `return` value or the value of a declaration: never part of an expression (`KQC-E100`).

#colbreak()
#h2("Fan-out")
#code("actor-async", size: 6.9pt)
#tbl(
  ([#inline("all_responses(fs)")], [every result, in input order; the first failure is raised after all finished]),
  ([#inline("first_response(fs)")], [the first future *of the array*, not the fastest]),
)

#h2("Inside an actor")
#tbl(
  ([#inline("self.m(x)")], [a direct call, now: no #inline("await")]),
  ([#inline("self().m(x)")], [a message to itself, handled after this one]),
  ([#inline("self.stop()")], [stop after the current handler]),
)
`await self().m()` is a cycle: `ActorException`. Likewise `A` awaits `B` awaits `A`: the closing `await` raises `ActorException (deadlock)` instead of hanging.

#h2("What crosses the boundary")
#tbl(
  ([numbers, `bool`, `char`, enums, strings, actor refs], [as is]),
  ([array, map, instance held in a variable], [#inline("mov x") or #inline("clone x")]),
  ([a literal or slice written in place], [as is]),
  ([a call result], [#inline("clone f()")]),
  ([a field], [#inline("clone self.items")]),
  ([raw #inline("pointer<T>")], [never]),
)

#colbreak()
#h2("mov, clone")
#code("actor-mov", size: 6.9pt)
#code-err("actor-err-mov", size: 6.9pt)
#inline("mov") only in messages: an ordinary call borrows. After #inline("mov x"), #inline("x") is unusable (`KQC-E250`). Passing a variable without either: `KQC-E295`.

#h2("Life and failure")
#tbl(
  ([handler throws, caller waits], [raised at the caller's #inline("await"); the actor goes on]),
  ([handler throws, nobody waits], [the actor crashed: restarted if supervised, else stopped; exit status 1]),
)
Hooks (`override fn`): #inline("onStart") #inline("onStop") #inline("onError") #inline("onRestart") #inline("onTimer"). Restart policy is declared in `runtime/<class>.actor`: `always`, `on-failure`, `never`.

#h2("Do not")
- share state through globals: send messages;
- `time.sleep` to wait for an actor: `await` it;
- spawn an actor for a tiny task in a hot loop: a message costs far more than a call;
- expect a given order between messages from different senders.
]

#pagebreak()

// ---------- verso: exceptions
#head("Exceptions", "Koloq quick card · 2/2 · signal, catch, clean up")
#columns(3, gutter: 4mm)[
#h2("Raise and catch")
#code("exception-custom", size: 6.9pt)
A class that extends #inline("Exception"); #inline("self.message") is its text. #inline("throw") raises any such object.

#colbreak()
#h2("The clauses of try")
#tbl(
  ([#inline("catch (e : C)")], [an exception of class #inline("C") or a subclass]),
  ([#inline("catch (e : A | B)")], [either class]),
  ([#inline("catch")], [any exception: without a type, once, last]),
  ([#inline("else")], [runs when nothing was raised]),
  ([#inline("finally")], [always runs, also on #inline("return"), #inline("break"), #inline("continue")]),
)
The first matching #inline("catch") wins; a class whose base an earlier clause catches is refused.

#h2("Standard exceptions")
#inline("Exception") #inline("OutOfBoundException") #inline("KeyNotFoundException") #inline("DivisionByZeroException") #inline("NullPointerException") #inline("TypeCastException") #inline("MovedValueException") #inline("ActorException"). Modules add their own: #inline("io.IOException"), #inline("encoding.json.JsonException").

#colbreak()
#h2("Value, rethrow, cause")
#code("exception-value", size: 6.9pt)
- #inline("try e catch (x : C) d") gives a value: one expression per clause, of the type of #inline("e"); no #inline("else"), no #inline("finally") (`KQC-E108`).
- #inline("rethrow") only inside a #inline("catch").
- #inline("throw e from c") records #inline("c") as the cause.

#h2("Nobody catches")
Out of #inline("main"): exit status 1, type, message and stack trace on the error output, then the causes under #inline("Caused by:"). Out of an actor handler: see the actors side.
]
