# `semver` demo

Semantic versions (SemVer 2.0.0) with the `semver` module:

1. **Parsing** — the parts of `1.4.0-rc.1+build.7`, and which texts are versions
   (`semver.is_valid`): strict, as the norm defines it.
2. **Precedence** — the releases of a package sorted with `sort.sort_in_place` and
   `Version.compare`: pre-releases before their release, `beta.2` before `beta.11`.
3. **Increments** — `bump_patch`, `bump_minor`, `bump_major`: a pre-release becomes the
   version it prepares.
4. **Ranges** — `>=0.9.10, <1.1`, a conjunction of comparators with partial versions.
5. **Errors** — `SemVerException` and its message.

```bash
koloq run
```

See [chapter 128](../../guide/128-semver.md).
