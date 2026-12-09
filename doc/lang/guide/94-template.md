# 94. `template`

`template` is a runtime text template engine: variable substitution, conditions, and
loops over an [`encoding.json`](65-encoding.json.md) `JsonValue` context — the classic
compile/render split (Go's `text/template`, Jinja). A template is parsed **once**
(`compile`) into a node tree, then `render`ed as many times as needed with different
contexts.

```koloq
import template
import encoding.json
```

## 94.1 Syntax

Tags are delimited with `@{ ... }` (not `{{ }}`):

```
Hello @{ name }!
@{ if vip }VIP@{ else }standard@{ end }
@{ for item in cart }- @{ item.label } (@{ item.price })
@{ end }
```

Dotted paths (`user.name`) navigate nested objects. `@@{` is the escape for a literal
`@{` in output (no tag). Every value has Jinja-style truthiness for `if`/loop-emptiness
checks: `false`, `null`, `0`, `""`, an empty array, and an empty object are falsy —
everything else is truthy.

> **A bare `{` or `}` cannot appear directly in a Koloq string literal** — it opens/
> closes [string interpolation](22-formatted-strings.md). To build template source
> containing `@{ ... }` tags from Koloq code, double the braces:
> ```koloq
> var src : string = "Hello @{{ name }}!"   // the string Hello @{ name }!
> ```

## 94.2 Compiling and Rendering

```koloq no-check
template.compile(source: string) -> Template

fn render(ctx: encoding.json.JsonValue) -> string
fn set_escape(mode: enum EscapeMode) var
```

```koloq
var t : template.Template = template.compile("Hello @{{ name }}!")

var ctx : encoding.json.JsonValue = encoding.json.json_object()
ctx.set("name", encoding.json.json_string("Ada"))
io.println(t.render(ctx))    // Hello Ada!

var ctx2 : encoding.json.JsonValue = encoding.json.json_object()
ctx2.set("name", encoding.json.json_string("Alan"))
io.println(t.render(ctx2))   // Hello Alan! (same Template, different context)
```

## 94.3 Escaping

```koloq no-check
export enum EscapeMode {
    NONE = 0,   // raw text output (default)
    HTML = 1    // escapes < > & " ' — safe for untrusted data in HTML
}
```

```koloq
t.set_escape(template.EscapeMode.HTML)
```

## 94.4 Errors and Limitations

- Substituting an **array or object value directly** (`@{ list }`, not iterated by a
  `for`) throws `TemplateException` (extends `Exception`, see
  [`root`](48-root.md)) — there is no defined textual form for those kinds, so
  nothing is silently materialized (e.g. as JSON) on your behalf.
- **No position information.** `TemplateException` carries no line/column for a
  malformed template (unclosed `@{`, an orphan `@{ end }`/`@{ else }`, an unknown
  keyword) or a render error (a missing context variable, iterating a non-array) — just
  the fact that one occurred.

`try` used as a value ([37.11 bis](37-exceptions.md#3711-bis-try-used-as-a-value)) gives a
fallback for both kinds of error:

```koloq
fn render_or(src : string, ctx : encoding.json.JsonValue, fallback : string) -> string {
    return try template.compile(src).render(ctx) catch (e : template.TemplateException) fallback
}
io.println(render_or("Hello @{{ name }!", encoding.json.json_object(), "bad template"))   // bad template
io.println(render_or("Hello @{{ name }}!", encoding.json.json_object(), "no name"))       // no name
```


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/template/`](../demo/template/):
- [`main.kq`](../demo/template/src/main.kq)
- [`README.md`](../demo/template/README.md)

---

Continue to [`test`](95-test.md).
