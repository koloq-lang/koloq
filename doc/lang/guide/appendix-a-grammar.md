# Appendix A — Grammar

The grammar of Koloq is defined by the [specification, chapter 2](../spec/02-grammar.md),
derived from the native parser. Tokens, comments and literals are in
[chapter 1](../spec/01-lexical.md).

Every form of the language has its production there, the interfaces (`interface`,
`actor interface`, `implements`, explicit methods `fn I.m()`), the constraints of a type
parameter (`isfrom`), `within`, and the modifiers `exclusive` and
`transient` included; [Appendix B](appendix-b-keywords.md) lists the keywords, the
contextual ones with where they are keywords.
