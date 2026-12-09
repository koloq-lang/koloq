# 124. `locale`

`locale` models BCP 47 language tags, provides regional formatting conventions
for numbers, percentages, currencies, dates, and times, supports Unicode CLDR
binary datasets (`.ncdat`), and performs locale-aware string collation.

```koloq
import locale
import decimal     // for the currency examples
import datetime    // for the date examples
```

---

## 124.1 BCP 47 Language Tags

The `Locale` class parses, normalizes, and decomposes IETF BCP 47 language tags
(and common POSIX locale strings):

```koloq
var loc : locale.Locale = locale.Locale("fr-CA")
io.println(loc.get_language()) // "fr"
io.println(loc.get_region())   // "CA"
io.println(loc.tag())          // "fr-CA"

// Parent fallback hierarchy
var parent : locale.Locale = loc.parent()
io.println(parent.tag())       // "fr"
io.println("{parent.is_root()}")   // "false"
io.println("{parent.parent().is_root()}") // "true" ("und")
```

A tag follows the BCP 47 grammar: language (an extended language subtag takes its place:
`zh-yue-HK` is `yue-HK`), script, region, variants, extensions and private use, kept as written
(`en-US-u-ca-buddhist`); a POSIX name keeps its language and region, its `@latin` modifier
becomes the script (`sr_RS@latin` is `sr-Latn-RS`). A subtag the grammar does not allow throws
`LocaleException`:

```koloq
var bad : string = ""
try {
    var l : locale.Locale = locale.Locale("en--US")
} catch (e : locale.LocaleException) {
    bad = e.message
}
io.println(bad) // "invalid language tag 'en--US': '' is not a subtag"
```

`locale.current_locale()` starts as the system locale: as POSIX, the first of `LC_ALL`,
`LC_MESSAGES` and `LANG` that is set (`fr_FR.UTF-8` gives `fr-FR`); the C locale (`C`,
`C.UTF-8`, `POSIX`) and an unset environment give `en-US`. `set_current_locale` changes it.
`system_locale()` reads the system locale again, whatever was set; `root_locale()` is `und`.

`Locale.of("fr", "CA")` builds a locale from a language and a region. `get_script()` and
`get_variant()` give the other subtags (`Locale("sr_RS@latin").get_script()` is `Latn`); the
fields `language`, `script`, `region`, `variant_code` and `extensions` hold them as well.

---

A `Locale` is `Printable`: `"{x}"` and `cast<string>(x)` write its tag, as `to_string()` does,
and a generic `<T isfrom Printable>` takes it
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

## 124.2 Numbers, Percentages and Currencies

Every format follows the locale's **CLDR patterns** and symbols: grouping (`12,34,567` in Hindi;
none for four digits in Spanish: `1234`), separators (U+202F in French), minus sign, percent
sign. Numbers are rounded **half to even**, on their decimal form (a float by its shortest
writing: `0.175` is `17.5` percent, rounded to `18`).

```koloq
var fr : locale.Locale = locale.Locale("fr-FR")
var us : locale.Locale = locale.Locale("en-US")

var nf_fr : locale.NumberFormat = locale.NumberFormat(fr)
var nf_us : locale.NumberFormat = locale.NumberFormat(us)

io.println(nf_fr.format_float(1234567.891)) // "1 234 567,891" (U+202F)
io.println(nf_us.format_float(1234567.891)) // "1,234,567.891"
io.println(nf_us.format_float(2.5))         // "2.5"
nf_us.max_fraction_digits = 0
io.println(nf_us.format_float(2.5))         // "2" (half to even)
io.println(nf_fr.format_percent(0.175))     // "18 %"
```

`CurrencyFormat` takes the locale's currency pattern, the currency's digits (0 for `JPY`) and
its symbol in that locale; `display_mode` selects `SYMBOL`, `CODE` or `NAME`:

```koloq
var price : decimal.Decimal = decimal.Decimal.from_string("1450.50")
var eur_fr : locale.CurrencyFormat = locale.CurrencyFormat(fr, "EUR")
var eur_us : locale.CurrencyFormat = locale.CurrencyFormat(us, "EUR")
var jpy_us : locale.CurrencyFormat = locale.CurrencyFormat(us, "JPY")
io.println(eur_fr.format(price))         // "1 450,50 €"
io.println(eur_us.format(price))         // "€1,450.50"
io.println(jpy_us.format_float(1450.5))  // "¥1,450"

var named : locale.CurrencyFormat = locale.CurrencyFormat(us, "USD")
named.display_mode = locale.CurrencyDisplay.NAME
io.println(named.format_float(2.5))      // "2.50 US dollars"
```

A `NumberFormat` also has `min_fraction_digits` and `use_grouping` (`true` by default), and
`format_int` and `format_decimal`.

A code that is not three letters throws `LocaleException`. `locale.format_int(value, loc)`,
`format_float`, `format_decimal`, `format_currency` are one-call shortcuts (`format_int` and
`format_float` without a locale use the current one), and `to_localized_string(loc)` formats
an `int` or a `float64` (`to_localized()` in the current locale):

```koloq
var n : int64 = 42000
io.println(n.to_localized_string(fr)) // "42 000"
```

`plural_category(loc, count)` and `plural_category_of(loc, "1.5")` give the CLDR plural category
of a number, an `enum PluralCategory` (`ZERO`, `ONE`, `TWO`, `FEW`, `MANY`, `OTHER`), which
[`i18n`](125-i18n.md) uses:

```koloq
io.println("{locale.plural_category(locale.Locale("ru"), 21)}")                         // ONE
io.println("{locale.plural_category(locale.Locale("cs"), 3) == locale.PluralCategory.FEW}") // true
```

---

## 124.3 Date and Time Formatting

`DateTimeFormat` formats with the locale's CLDR date, time and date-time patterns, for a date
style and a time style:

```koloq
var d : datetime.Date = datetime.Date(2026, 10, 15)
var dtf : locale.DateTimeFormat = locale.DateTimeFormat(fr, locale.DateTimeStyle.LONG, locale.DateTimeStyle.SHORT)

io.println(dtf.month_name(10))       // "octobre"
io.println(dtf.month_short_name(10)) // "oct."
io.println(dtf.weekday_name(4))      // "jeudi" (1=Monday .. 7=Sunday)
io.println(dtf.format_date(d))       // "15 octobre 2026"
io.println(dtf.format_time(datetime.Time(21, 5, 0, 0))) // "21:05"

var ja : locale.DateTimeFormat = locale.DateTimeFormat(locale.Locale("ja"), locale.DateTimeStyle.LONG, locale.DateTimeStyle.SHORT)
io.println(ja.format_date(d))        // "2026年10月15日"
var gb : locale.DateTimeFormat = locale.DateTimeFormat(locale.Locale("en-GB"), locale.DateTimeStyle.SHORT, locale.DateTimeStyle.SHORT)
io.println(gb.format_date(d))        // "15/10/2026"
```

`format_datetime` joins the two with the locale's date-time pattern (`15 octobre 2026, 21:05` with the long date style above).
`weekday_short_name(4)` gives `jeu.`. The styles are `FULL`, `LONG`, `MEDIUM` (`15 oct. 2026`)
and `SHORT`. `locale.format_date(d, loc, style)` and `locale.format_datetime(dt, loc, style)`
are one-call shortcuts, with the same style for the date and the time.

---

## 124.4 Linguistic Collation

`Collator` compares strings in levels, as the Unicode Collation Algorithm orders Latin text:
base letters first, then accents, then case (lower-case first) — up to the `strength` asked
(`PRIMARY`, `SECONDARY`, `TERTIARY`, `IDENTICAL`). `numeric_collation` orders runs of digits by
value:

```koloq
var col : locale.Collator = locale.Collator(fr)
io.println("{col.compare("côte", "coter") < 0}") // "true" (base letters first)
io.println("{col.compare("cote", "côte") < 0}")  // "true"
col.numeric_collation = true
io.println("{col.compare("file2", "file10") < 0}") // "true"
```

The default strength is `TERTIARY`. `col.equals(a, b)` is `compare(a, b) == 0`.
`locale.locale_compare(a, b, loc)` compares with a new collator (the current locale when `loc`
is left out), and a string has `s.locale_compare(other, loc)` and
`s.locale_compare_default(other)`.

---

## 124.5 CLDR Data & `koloq-cldr`

The data is **CLDR 47**, the official release (unicode-org/cldr-json), reduced to the locales of
the standard dataset and the fields `locale` and `i18n` read, in `lib/std/locale/cldr/`
(`toolchain/tools/kqcldr/fetch_cldr.py` fetches it). `koloq-cldr` compiles it into the module's
dataset, a **resource** of `locale` (`$KOLOQ_STD_LIB/resources/locale/cldr.ncdat`, see
[chapter 126](126-resources.md)), read the first time a locale is needed. The dataset has 30
locales; a CLDR "default content" tag finds its data through the fallback chain (`de-DE` is
`de`, `en-US` is `en`, `pt-BR` is `pt` — CLDR's `pt` is Brazilian Portuguese, `pt-PT` the
European one).

A value is looked up along the locale's **fallback chain**, as CLDR defines it: the tag, then its
parents (`fr-CA` → `fr`), a region implying another script first (`zh-TW` → `zh-Hant-TW` →
`zh-Hant`); then the built-in English values.

An application that ships its own locales (or corrects some) compiles them with `koloq-cldr` — from
a CLDR tree, or from compact `<tag>.json` files (`symbols`, `calendar`, or any key in
`entries`) — puts the `.ncdat` in its package's `resources/`, and hands it to the module
explicitly — `locale` never searches the application's files:

```bash
koloq-cldr compile -i cldr -o resources/cldr.ncdat
```

```koloq
import locale
import resources

fn main() {
    locale.load_data(resources.read_bytes("myapp", "cldr.ncdat"))
}
```

`load_data` puts the dataset **ahead** of those already loaded, key by key: what it has for a
locale is taken from it, everything else still comes from the standard dataset — a partial
dataset completes it. It checks the dataset first (header, version 2, index, tables) and throws
`LocaleException` on an invalid one, adding nothing.

---

## 124.6 Limitations

- Currency names (`CurrencyDisplay.NAME`) are kept for 39 currencies (those of the dataset's
  locales and the most traded); another one is written with its code.
- Time zone fields (`z`, `v` — in the `FULL` and `LONG` time styles) write the zone's name
  (`UTC`): no localized zone names.
- Gregorian calendar and Latin digits only.
- Collation compares base letters by code point: no per-language tailoring (Swedish `ä` sorts
  with `a`, not after `z`), no DUCET ordering across scripts.
- In an actor, `locale` formats like the root and reads the module's data in place: the
  datasets, the locales resolved and the values the root looked up are frozen (chapter 139),
  shared by every actor of the process. What an actor looks up that the root has not, it
  looks up again each time (an actor stores nothing in a module global,
  [spec 11.1](../spec/11-actors.md) rule 6): a program whose actors alone format pays a few
  times the root's cost per call. A dataset added by `load_data` is added by the root: in an
  actor, it raises `ActorException`.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/locale/`](../demo/locale/):
- [`main.kq`](../demo/locale/src/main.kq)
- [`README.md`](../demo/locale/README.md)

---

Continue to [`i18n`](125-i18n.md).
