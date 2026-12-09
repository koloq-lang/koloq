# 99. `unicode`

`unicode` adds Unicode normalization and code-point properties on top of
[`text`](58-text.md) (which owns the UTF-8 codec and casing). Its main job is
making two "visually identical" strings comparable — a precomposed `"é"` versus
`"e"` + a combining accent.

```koloq
import unicode
```

## 99.1 Normalization

```koloq no-check
export enum NormalizationForm { NFC, NFD, NFKC, NFKD }

unicode.normalize(form: enum NormalizationForm, s: string) -> string
unicode.is_normalized(form: enum NormalizationForm, s: string) -> bool   // no allocation
```

Plus `string` extension methods for the common cases:

```koloq no-check
"café".to_nfc()  / .to_nfd()  / .to_nfkc()  / .to_nfkd()  -> string
"café".normalized(unicode.NormalizationForm.NFD) -> string
"café".is_nfc() -> bool
```

```koloq
var a : string = "café"                                        // 'é' == U+00E9
var b : string = unicode.normalize(unicode.NormalizationForm.NFD, a)
io.println("{a == b}")               // false — different byte sequences
io.println("{a.to_nfc() == b.to_nfc()}")   // true — same after normalization
```

## 99.2 Code Points

```koloq no-check
unicode.code_points(s: string) -> array<int32, 0>   // the Unicode scalars, in order
```

`char` in Koloq already holds a full Unicode scalar (not limited to ASCII —
[Primitive Types §5.4](05-primitive-types.md#54-character-type)), but this whole API family
(`category`, `combining_class`, `name_of`, ...) works in `int32` for
consistency across the module; `code_points` is the bridge from a string to
its scalar values:

```koloq
var cps : array<int32, 0> = unicode.code_points("😀")   // [128512]
```

## 99.3 Properties of a Code Point

```koloq no-check
unicode.category(code_point: int32) -> string          // "Lu", "Ll", "Nd", "Zs", "Cc"... ("Cn" if unassigned)
unicode.combining_class(code_point: int32) -> int32     // 0 for a base character
unicode.name_of(code_point: int32) -> string            // "LATIN SMALL LETTER A" — throws if it has no name
unicode.code_point_of(char_name: string) -> int32       // inverse of name_of — throws if unknown
unicode.decimal_value(code_point: int32) -> int32       // 0..9, or -1 if not a decimal digit
unicode.version() -> string                             // the runtime's Unicode data version, e.g. "16.0.0"
```

Derived classification helpers (all take an `int32` code point):

```koloq no-check
unicode.is_letter / is_uppercase / is_lowercase / is_decimal / is_whitespace / is_control
```

```koloq
io.println(unicode.name_of(0x1F600))               // "GRINNING FACE"
io.println("{unicode.decimal_value(0x0669)}")      // 9  — ARABIC-INDIC DIGIT NINE
io.println("{unicode.is_letter(233)}")             // true
```

## 99.4 Grapheme Clusters (Unicode Standard Annex 29)

A grapheme cluster is a "user-perceived character" — a base code point plus
any combining marks, joiners, or emoji-modifier/flag sequences that visually
form one unit. Indexing a string by code point (`code_points`, or `s[i]`)
splits these apart; `graphemes` keeps them together:

```koloq no-check
unicode.graphemes(s: string) -> array<string, 0>   // the clusters, in order
unicode.grapheme_len(s: string) -> int32            // cluster count (<= code_points(s).len())
unicode.grapheme_width(cluster: string) -> int32    // display width (0/1/2) of ONE cluster
```

```koloq
var family : string = "👨‍👩‍👧‍👦"   // man + ZWJ + woman + ZWJ + girl + ZWJ + boy
io.println("{unicode.code_points(family).len()}")   // 7 - seven scalars
io.println("{unicode.grapheme_len(family)}")         // 1 - ONE user-perceived character
var g : array<string, 0> = unicode.graphemes(family)
io.println("{unicode.grapheme_width(g[0])}")         // 2 - not 4 emoji x 2 = 8
```

`grapheme_width` is what [`term.visible_len`](98-term.md) uses to size a
cluster correctly, whether it is a combining-mark sequence (0-width
combiners, contributing nothing beyond the base), a ZWJ-joined emoji
sequence, a two-letter regional-indicator flag, or a symbol whose
presentation is forced to emoji width by a trailing `U+FE0F`.

## 99.5 Case Mapping

`string.upper()` and `string.lower()` change ASCII letters only. `to_upper` and
`to_lower` apply the full Unicode case mappings to every code point; a code point
whose mapping is several code points is replaced by all of them, so the result can
be longer than the input:

```koloq no-check
unicode.to_upper(s: string) -> string
unicode.to_lower(s: string) -> string
```

```koloq
io.println(unicode.to_upper("straße"))   // STRASSE
io.println(unicode.to_upper("ŉ"))        // ʼN
io.println(unicode.to_lower("İ"))        // i̇ (i + combining dot above)
io.println(unicode.to_lower("ΟΔΟΣ"))     // οδοσ
```

Each code point is mapped on its own, with no rule that depends on its neighbours or
on a language: a capital sigma always lowers to `σ`, never to the final form `ς`.
`unicode.to_upper(unicode.to_lower(s))` folds case for comparisons (`"Straße"` and
`"STRASSE"` both give `"STRASSE"`).

## 99.6 Punycode and International Domain Names

A domain name with characters beyond ASCII travels in its ASCII form: each such label
is written `xn--` followed by its Punycode encoding (RFC 3492).

```koloq no-check
unicode.punycode_encode(s: string) -> string      // "bücher" -> "bcher-kva"
unicode.punycode_decode(s: string) -> string      // throws UnicodeException if s is not Punycode
unicode.domain_to_ascii(domain: string) -> string    // "bücher.example" -> "xn--bcher-kva.example"
unicode.domain_to_unicode(domain: string) -> string  // the reverse; throws UnicodeException
```

```koloq
io.println(unicode.domain_to_ascii("bücher.example"))         // xn--bcher-kva.example
io.println(unicode.domain_to_unicode("xn--bcher-kva.example")) // bücher.example
io.println(unicode.punycode_encode("münchen"))                 // mnchen-3ya
```

Labels are separated by `.` or by the ideographic and fullwidth full stops (`。`, `．`,
`｡`), all written `.`. Only the Punycode step of IDNA is applied: no case mapping or
normalization, so lower-case and normalize a name first when comparing.
[`net.url`](82-net.url.md) has the same four functions, which throw its `UrlException`.

## 99.7 Errors

`name_of` and `code_point_of` throw `UnicodeException` (extends `Exception`, see
[`root`](48-root.md)) when a code point has no name / a name is unknown, and
`punycode_decode` and `domain_to_unicode` when a label is not Punycode.
`decimal_value` returns `-1` rather than throwing — it doubles as a test.

## 99.8 Limitations

- **`Indic_Conjunct_Break` (UAX 29 GB9c) is not implemented.** Grapheme
  segmentation covers the default rules (GB1-GB13); a Devanagari-style
  conjunct consonant cluster may split one grapheme earlier than a fully
  conformant implementation would. Out of scope for this module's motivating
  use case (terminal display width, "how many characters" counting).
- Code-point classification (`category`, `combining_class`, ...) operates on
  scalars; get them from a string with `code_points`, not by iterating `char`.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/unicode/`](../demo/unicode/):
- [`main.kq`](../demo/unicode/src/main.kq)
- [`README.md`](../demo/unicode/README.md)

---

Continue to [`sys`](100-sys.md).
