# Internationalization, Translation Catalogs & Pluralization (`i18n`)

A comprehensive demonstration of application internationalization in Koloq, showcasing multi-lingual message bundles, contextual disambiguation (`pgettext`), ICU/CLDR pluralization categories (`ngettext`), dynamic placeholder interpolation with `TranslationArgs`, and ergonomic string extensions (`.tr()`, `.tr_args()`).

## Features Covered

1. **Multi-lingual Message Bundles**:
   - Registering message translations for multiple target locales (`en`, `fr`, `es`).
   - Dynamic locale switching via `i18n.set_locale(loc)`.
   - Fallback hierarchy (regional tag $\rightarrow$ language tag $\rightarrow$ default locale $\rightarrow$ raw key).
2. **Context Disambiguation (`pgettext`)**:
   - Disambiguating identical keys with distinct contexts (e.g. `menu` vs `button` for "File" or "Save").
3. **Pluralization Rules (`ngettext`)**:
   - CLDR plural category selection based on cardinal count values (`one` vs `other`).
   - Proper dynamic insertion of `{count}` into plural patterns.
4. **Placeholder Interpolation (`TranslationArgs`)**:
   - Named argument binding (`{name}`, `{count}`).
5. **Ergonomic String Extensions**:
   - Direct translation via `"welcome".tr()`.
   - Parameterized translation via `"greeting".tr_args(args)`.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p i18n_demo`.
