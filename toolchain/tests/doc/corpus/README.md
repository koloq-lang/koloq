# A frozen corpus for kqdoc

Copies of five modules of the standard library, taken unchanged at Koloq
`f11f20c3d` (2026-10-29): `math`, `collections`, `cli`,
`lang.actor` and `test`. They are inputs of `../run_doc_references.sh`: what `kqdoc`
extracts from their doc-comments, and what its checks find there, is frozen in
`../references`. Copies rather than the live modules, so that editing a module's
documentation does not change a reference: only a change of `kqdoc` does. They are
never compiled.
