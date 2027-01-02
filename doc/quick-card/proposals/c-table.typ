// Proposal C: a table, "syntax -> what it does". No program is shown whole; each row is one form.
#import "common.typ": *
#show: base.with(margin: (x: 12mm, top: 10mm, bottom: 10mm), size: 8.4pt)

#let head(title, sub) = {
  grid(columns: (auto, 1fr, auto), column-gutter: 4mm, align: horizon,
    logo(h: 8mm), text(size: 15pt, weight: "bold")[#title], text(size: 7.5pt, fill: grey)[#sub])
  v(1mm); bar(); v(3mm)
}
#let section(t) = { v(2mm); text(size: 10pt, weight: "bold", fill: blue, t); v(-1mm) }
#let tab(..rows) = table(
  columns: (42%, 1fr), stroke: (x: none, y: 0.4pt + rule-grey), inset: (x: 2mm, y: 1.9mm),
  fill: (_, y) => if calc.even(y) { none } else { tint },
  align: left + top,
  table.header(text(weight: "bold", fill: grey, size: 7pt)[SYNTAX], text(weight: "bold", fill: grey, size: 7pt)[WHAT IT DOES]),
  ..rows.pos().flatten())
#let c(s) = inline(s)

#head("Actors", "Koloq quick card · syntax → what it does")
#section("Declare and start")
#tab(
  (c("actor class A extends Actor { ... }"), [An actor: one message at a time, no lock on its fields.]),
  (c("private var n : int32 = 0"), [A field, reachable from this actor only.]),
  (c("fn m(k : int32) var { n = n + k }"), [A handler that changes a field is #c("var"); otherwise `KQC-E241`.]),
  (c("var a = spawn<A>()"), [Starts an actor and returns its reference. #c("A()") is not how.]),
)
#section("Call")
#tab(
  (c("a.m(x)"), [Fire-and-forget: send, go on; a result is dropped.]),
  (c("await a.m(x)"), [Send, wait until #c("m") ends.]),
  (c("var r = await a.m(x)"), [Send, wait, take the reply.]),
  (c("var f = async a.m(x)"), [Send, keep a #c("future<T>").]),
  (c("var r = await f"), [Wait for a future.]),
  (c("await all_responses(fs)"), [All results in input order; the first failure is raised after all finished.]),
  (c("await first_response(fs)"), [The result of the first future *of the array*, not the fastest.]),
  (c("var r = a.m(x)"), [#text(fill: err)[`KQC-E299`]: a reply needs #c("await") or #c("async").]),
  (c("1 + await a.m()"), [#text(fill: err)[`KQC-E100`]: #c("await") is never part of an expression.]),
)
#section("Inside an actor")
#tab(
  (c("self.m(x)"), [A direct call, now, in the current message.]),
  (c("async self().m(x)"), [A message to itself, handled after the current one.]),
  (c("await self().m(x)"), [A cycle: raises #c("ActorException").]),
  (c("self.stop()"), [Stops the actor after the current handler.]),
  (c("override fn onStart()"), [Hooks: #c("onStart onStop onError onRestart onTimer").]),
)
#section("Cross the boundary")
#tab(
  (c("a.put(mov xs)"), [Hand the array, map or instance over; #c("xs") is unusable after (`KQC-E250`).]),
  (c("a.put(clone xs)"), [Deep copy; the caller keeps its own.]),
  (c("a.put(xs)"), [#text(fill: err)[`KQC-E295`]: a variable crosses with #c("mov") or #c("clone").]),
  (c("a.put(clone self.items)"), [A field or a call result is cloned; a field cannot be #c("mov")ed.]),
  (c("a.m(5)  a.m(\"s\")  a.m([1, 2])"), [Numbers, strings and literals written in place cross as they are.]),
)

#pagebreak()
#head("Exceptions", "Koloq quick card · syntax → what it does")
#section("Raise")
#tab(
  (c("class E extends Exception { ... }"), [An exception class; #c("self.message") holds its text.]),
  (c("throw E(\"text\")"), [Raises an exception; any other value is refused.]),
  (c("throw e from c"), [Records #c("c") as the cause of #c("e").]),
)
#section("Handle")
#tab(
  (c("try { ... } catch (e : C) { ... }"), [A #c("C") or a subclass; clauses are tried in order.]),
  (c("catch (e : A | B)"), [Either class.]),
  (c("catch { ... }"), [Any exception: no type, once, last.]),
  (c("else { ... }"), [Runs when nothing was raised.]),
  (c("finally { ... }"), [Always runs, also after #c("return"), #c("break"), #c("continue").]),
  (c("rethrow"), [In a #c("catch"): raise the exception again, outward.]),
  (c("var v = try e catch (x : C) d"), [A value: #c("e") or the clause's expression; same type; no #c("else"), no #c("finally") (`KQC-E108`).]),
)
#section("Nobody catches")
#tab(
  (c("(out of main)"), [Exit status 1; type, message and stack trace on the error output, then #c("Caused by:").]),
  (c("(out of an actor handler)"), [The caller's #c("await") raises it; with nobody waiting the actor crashed.]),
)
