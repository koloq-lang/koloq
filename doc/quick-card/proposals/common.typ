// Shared look of the quick card proposals: Koloq colors, fonts, code from the examples.
#let cyan = rgb("#00F0FF")
#let blue = rgb("#0052FF")
#let violet = rgb("#7928CA")
#let ink = rgb("#0F172A")
#let paper = rgb("#F8FAFC")
#let grey = rgb("#64748B")
#let rule-grey = rgb("#CBD5E1")
#let tint = rgb("#EEF3FF")
#let err = rgb("#B42318")
#let brand = gradient.linear(cyan, blue, violet, angle: 20deg)

#let sans = ("Noto Sans", "DejaVu Sans")
#let mono = ("DejaVu Sans Mono", "Liberation Mono")

#let kw = ("program", "import", "fn", "var", "val", "const", "actor", "class", "extends",
  "return", "spawn", "await", "async", "for", "in", "if", "else", "try", "catch", "finally",
  "throw", "rethrow", "mov", "clone", "private", "override", "super", "self", "match", "while")

// The lines of an example that the card shows: between `// card:begin` and
// `// card:end`, or the whole file. Common indentation is removed.
#let example-lines(name) = {
  let all = read("examples/" + name + ".kq").split("\n")
  if all.last() == "" { all = all.slice(0, -1) }
  let b = all.position(l => l.trim() == "// card:begin")
  let e = all.position(l => l.trim() == "// card:end")
  let lines = if b == none { all } else { all.slice(b + 1, e) }
  let indent = calc.min(..lines.filter(l => l.trim() != "").map(l => l.len() - l.trim(at: start).len()))
  lines.map(l => if l.len() >= indent { l.slice(indent) } else { l })
}

#let colorize(line) = {
  let parts = line.split("//")
  let code = parts.at(0).replace(regex("\s+$"), "")
  let comment = if parts.len() > 1 { "//" + parts.slice(1).join("//") } else { none }
  let toks = code.matches(regex("[A-Za-z_][A-Za-z_0-9]*|\"[^\"]*\"|\s+|.")).map(m => m.text)
  for t in toks {
    if t in kw { text(fill: blue, weight: "bold", t) }
    else if t.starts-with("\"") { text(fill: violet, t) }
    else { t }
  }
  if comment != none { h(0.8em); text(fill: grey, comment) }
}

// A code block from an example file. `size`: font size.
#let code(name, size: 7pt, fill: tint, pad: 5pt) = block(
  width: 100%, fill: fill, radius: 3pt, inset: pad, breakable: false,
  text(font: mono, size: size, fill: ink, {
    for (i, l) in example-lines(name).enumerate() {
      if i > 0 { linebreak() }
      colorize(l)
    }
  }),
)

// A code block that compiles to an error: the code kqc reports.
#let code-err(name, size: 7pt) = code(name, size: size, fill: rgb("#FEF3F2"))

#let inline(s) = text(font: mono, size: 0.92em, fill: ink, s)

#let logo(h: 7mm, dark: false) = image(
  if dark { "brand/koloq_logo_horizontal_dark.svg" } else { "brand/koloq_logo_horizontal_light.svg" },
  height: h)

#let base(body, paper-size: "a4", margin: 10mm, size: 8pt, flipped: false) = {
  set page(paper: paper-size, margin: margin, fill: paper, flipped: flipped)
  set text(font: sans, size: size, fill: ink, lang: "en")
  set par(leading: 0.5em, spacing: 0.7em)
  body
}

// A thin brand gradient bar.
#let bar(h: 2.2mm) = rect(width: 100%, height: h, fill: brand, radius: 1pt)
