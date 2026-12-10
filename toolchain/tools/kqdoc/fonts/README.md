# The documentation's fonts

The two fonts of the documentation's titles and code, served with the documentation rather than
fetched from a font service at each page: `build/build_doc.sh` copies them into the site's
shared `assets/fonts/`, and the stylesheet of `kqdoc` declares them (`@font-face`). A site built
without them falls back on the system's fonts. The running text uses the system's font.

| file | font | from |
|---|---|---|
| `plus-jakarta-sans.woff2` | Plus Jakarta Sans, variable weight, Latin | `@fontsource-variable/plus-jakarta-sans` 5.3.0 |
| `jetbrains-mono.woff2`, `jetbrains-mono-italic.woff2` | JetBrains Mono, variable weight, Latin | `@fontsource-variable/jetbrains-mono` 5.3.0 |

Both are under the SIL Open Font License 1.1: `OFL-plus-jakarta-sans.txt`, `OFL-jetbrains-mono.txt`
(THIRD_PARTY_LICENSES, 9).
