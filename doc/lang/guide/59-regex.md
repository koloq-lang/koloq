# 59. `regex`

`regex` provides pattern compilation and matching: `is_match`/`find`/`find_all`/
`find_iter`, substitution (`replace`/`replace_all`), splitting, and numbered/named
capture groups.

```koloq
import regex
```

> **Braces in a pattern string literal.** Koloq double-quoted strings treat `{...}` as
> [string interpolation](22-formatted-strings.md). A literal brace in a pattern — e.g.
> `\d{4}` to match exactly 4 digits — must be **doubled**: `"\\d{{4}}"`, not `"\\d{4}"`.
> The latter still compiles and runs, but silently *drops* the braces, producing `\d4` —
> a different, and likely invalid, pattern. Easy to trip over since `{n}`/`{n,m}`
> quantifiers are common in regex.

## 59.1 Compiling

```koloq
var re : regex.Regex = regex.compile("\\d{{4}}-\\d{{2}}-\\d{{2}}")
// or: regex.Regex.compile(pattern, flags)
```

`compile`/`Regex.compile` throw `RegexException` if the pattern is syntactically
invalid. A failed *match* later is **not** an error — check it with `is_match`/
`Match.found()`.

### 59.1.1 Flags

```koloq
export enum RegexFlags {
    NONE = 0x00,
    IGNORE_CASE = 0x01,
    MULTILINE   = 0x02,   // ^/$ anchor at every line, not just the text's bounds
    DOTALL      = 0x04,   // . also matches \n
    IGNORE_WS   = 0x08,   // ignore unescaped whitespace in the pattern ("verbose" mode)
    UNICODE     = 0x10    // accepted, but a no-op (see §59.3)
}
```

`compile`'s `flags` parameter is `int32`, not `RegexFlags` — combine flags by casting
each member and OR-ing:

```koloq
var pattern : string = "^error"
var flags : int32 = (cast<int32>(enum regex.RegexFlags.IGNORE_CASE)
                    | cast<int32>(enum regex.RegexFlags.MULTILINE))
var re : regex.Regex = regex.compile(pattern, flags)
// A single flag needs no combination:
var re2 : regex.Regex = regex.compile(pattern, cast<int32>(enum regex.RegexFlags.IGNORE_CASE))
```

## 59.2 Matching

| Method | Returns | Description |
|---|---|---|
| `is_match(text) -> bool` | `bool` | Whether `text` contains a match anywhere |
| `find(text) -> Match` | `Match` | The first match; check `.found()` before using it |
| `find_iter(text) -> iterator<Match>` | lazy | Every non-overlapping match, lazily — see [`iter`](56-iter.md) |
| `find_all(text) -> array<Match>` | eager | Every non-overlapping match, materialized |
| `split(text) -> array<string>` | | `text` split on every match; captured groups are kept between the pieces |
| `group_count() -> int32` | | Number of capture groups in the pattern |

`Match`:

```koloq no-check
export class Match {
    fn found() -> bool                       // whether this Match represents a real match
    fn text() -> string                      // the full matched substring
    fn start() -> int32 / fn end() -> int32  // character (code point) offsets of the whole match
    fn has_group(i: int32) -> bool
    fn group(i: int32) -> string             // group 0 = the whole match
    fn has_group_name(name: string) -> bool
    fn group_name(name: string) -> string
    fn group_start(i: int32) -> int32 / fn group_end(i: int32) -> int32   // code point offsets
}
```

`group` and `group_name` throw `RegexException` for a group that does not exist or did
not take part in the match: test `has_group` / `has_group_name` first. `group_start` and
`group_end` give `-1` for such a group, and `start` and `end` give `-1` when nothing was found.

```koloq
var re : regex.Regex = regex.compile("(\\w+)@(\\w+)\\.com")
var m : regex.Match = re.find("contact: alice@example.com")
if m.found() {
    io.println("user={m.group(1)} host={m.group(2)}")
}

var text : string = "alice@example.com, bob@test.com"
for var m2 in re.find_iter(text) {
    io.println(m2.text())
}
```

Named groups use **Python** syntax, `(?P<name>...)` — not `(?<name>...)`:

```koloq
var re : regex.Regex = regex.compile("(?P<year>\\d{{4}})-(?P<month>\\d{{2}})")
var m : regex.Match = re.find("2024-03")
io.println(m.group_name("year"))   // "2024"
```

## 59.3 Substitution

```koloq no-check
fn replace(text: string, repl: string) -> string           // first match only
fn replace_all(text: string, repl: string) -> string       // every match
fn replace_all_fn(text: string, f: fn(Match) -> string) -> string  // computed per match
```

`repl` is a Python-style template: `\1`/`\2`/... for numbered groups, `\g<name>` for
named groups, `\\` for a literal backslash. A reference to an unmatched (optional) group
yields an empty string.

```koloq
var re : regex.Regex = regex.compile("(\\w+)\\s+(\\w+)")
io.println(re.replace_all("John Smith", "\\2 \\1"))          // "Smith John"
io.println(re.replace_all_fn("John Smith", |m : regex.Match| -> string { m.text().upper() }))
                                                             // "JOHN SMITH"
```

## 59.4 Limitations

- **Engine: PCRE2 (backtracking), not RE2.** Patterns may use backreferences
  (`\1` *inside* the pattern) and lookaround, a strict superset of RE2's syntax — but
  there is **no linear-time guarantee**. A pathological pattern (e.g. nested
  quantifiers) can backtrack exponentially against attacker-controlled input. Do not
  compile untrusted patterns against untrusted input without a timeout of your own.
- **`RegexFlags.UNICODE` is a no-op.** Pattern matching is Unicode-aware by default
  regardless of this flag.
- **No automatic handle cleanup.** A compiled `Regex`'s native handle is never freed by
  a GC finalizer (no such hook exists in the VM). Compile a bounded, small number of
  distinct patterns and reuse them — the intended usage pattern — rather than compiling
  a fresh pattern in a hot loop.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/regex/`](../demo/regex/):
- [`main.kq`](../demo/regex/src/main.kq)
- [`README.md`](../demo/regex/README.md)

---

Continue to [`serialize`](60-serialize.md).
