# Regional Localization, Currency & Calendar Formatting (`locale`)

A comprehensive demonstration of cultural localization conventions in Koloq, showcasing BCP 47 language tag parsing, regional numeric/percentage conventions, precise financial currency rendering, calendar date and time formatting, and linguistic string collation.

## Features Covered

1. **BCP 47 Tag Modeling & Decomposition**:
   - Parsing standard language tags (`fr-FR`, `en-US`, `zh-Hans-CN`, `de-AT`).
   - Normalizing language (lowercase), script (title-case), and region (uppercase).
   - Parent fallback traversal (`fr-CA` $\rightarrow$ `fr` $\rightarrow$ `und`).
2. **Numeric & Percentage Formatting**:
   - Regional decimal and grouping separators (e.g. `1 234 567,89` in French vs `1,234,567.89` in US English).
   - Percentage formatting with culture-appropriate placement.
3. **Exact Currency Formatting**:
   - Currency amounts rendered with `decimal.Decimal` to avoid floating-point inaccuracies.
   - Regional symbol placement and spacing (`1 450,50 €` in French vs `$1,450.50` in English).
4. **Calendar Date & Time Formatting**:
   - Long and short month names in the local language (`octobre` / `oct.`).
   - Localized weekday names (`jeudi` / `jeu.`).
   - Formatted civil dates according to `DateTimeStyle.FULL`, `LONG`, `MEDIUM`, `SHORT`.
5. **Linguistic Collation (Sorting)**:
   - Comparing accented strings respecting regional collation tables (`cote` vs `côte`).
6. **Ergonomic Extensions**:
   - Direct `.to_localized_string(locale)` on integers and floats.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p locale_demo`.
