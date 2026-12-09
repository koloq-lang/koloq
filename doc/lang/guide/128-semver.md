# 128. `semver`

`semver` parses, compares and increments **semantic versions** (SemVer 2.0.0,
[semver.org](https://semver.org/spec/v2.0.0.html)), and tests a version against a range of
comparators: the version numbers of packages, of a toolchain, of an API.

```koloq
import semver
```

## 128.1 Parsing

```koloq no-check
semver.parse(text: string) -> Version          // strict: the norm's grammar
semver.is_valid(text: string) -> bool          // the same, without throwing
semver.Version.create(major, minor, patch) -> Version   // a release, from three uint64
```

`Version.parse(text)` and `VersionRange.parse(text)` are the same as `semver.parse` and
`semver.parse_range`. The constructor `Version(major, minor, patch, prerelease, build)` takes
the identifiers as arrays of strings and does not check them: `parse` is the checked way.

A version is `MAJOR.MINOR.PATCH`, optionally followed by `-` and pre-release identifiers,
then `+` and build metadata:

```koloq
var v : semver.Version = semver.parse("1.4.0-rc.1+build.7")
io.println("{v.major()}.{v.minor()}.{v.patch()}")   // 1.4.0
io.println(v.prerelease().join("."))                // rc.1
io.println(v.build().join("."))                     // build.7
io.println("{v.is_prerelease()}")                   // true
io.println(v.core().to_string())                    // 1.4.0
```

Parsing is **strict**, as the norm defines it: three numeric components without a leading
zero (`01.2.3` is refused), identifiers made of `[0-9A-Za-z-]`, never empty, and a numeric
pre-release identifier without a leading zero (`1.0.0-01` is refused, `1.0.0-0a` is
accepted). Blanks around the text are ignored; `v1.2.3` and `1.2` are not versions. An
invalid text throws `SemVerException`:

```koloq
try {
    var bad : semver.Version = semver.parse("1.2")
} catch (e : semver.SemVerException) {
    io.println(e.message)      // not a valid SemVer version: '1.2'
}
```

`to_string()` gives the version back as written, build included.

A `Version` and a `VersionRange` are `Printable`: `"{x}"` and `cast<string>(x)` write their
text, as `to_string()` does, and a generic `<T isfrom Printable>` takes them
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

## 128.2 Precedence

`compare` returns an `Ordering`, and the six comparison operators are defined:

```koloq
semver.parse("1.0.0-alpha") < semver.parse("1.0.0")          // true: a pre-release comes first
semver.parse("1.0.0-beta.2") < semver.parse("1.0.0-beta.11") // true: numeric identifiers compare as numbers
semver.parse("1.0.0+a") == semver.parse("1.0.0+b")           // true: build metadata is ignored
```

The order is the norm's (§11): the numeric components, then a pre-release before its
release, then the pre-release identifiers from left to right — numerically when both are
numeric, in ASCII order when both are alphanumeric, a numeric one before an alphanumeric
one, and a longer list after a shorter one it extends:

```text
1.0.0-alpha < 1.0.0-alpha.1 < 1.0.0-alpha.beta < 1.0.0-beta < 1.0.0-beta.2
    < 1.0.0-beta.11 < 1.0.0-rc.1 < 1.0.0
```

A `Version` is `Comparable` and `Equatable`: [`sort`](57-sort.md) sorts versions in their order, with no comparator:

```koloq
import sort

var versions : array<semver.Version, 0> = [semver.parse("1.0.0"), semver.parse("1.0.0-rc.1")]
sort.sort_in_place(versions)   // 1.0.0-rc.1, 1.0.0
```

## 128.3 Increments

```koloq no-check
v.bump_patch() -> Version
v.bump_minor() -> Version
v.bump_major() -> Version
```

The norm does not define them; the module follows the common practice: a pre-release
**becomes the version it prepares** when the increment aims at it. Pre-release and build
are always removed.

| Version | `bump_patch` | `bump_minor` | `bump_major` |
|---|---|---|---|
| `1.2.3` | `1.2.4` | `1.3.0` | `2.0.0` |
| `1.3.0-beta.2` | `1.3.0` | `1.3.0` | `2.0.0` |
| `2.0.0-rc.1` | `2.0.0` | `2.0.0` | `2.0.0` |

## 128.4 Ranges

```koloq no-check
semver.parse_range(text: string) -> VersionRange
range.satisfies(version: Version) -> bool
```

A range is a list of comparators separated by `,`, **all** of which must hold. Each is an
optional operator — `>=`, `<=`, `>`, `<` or `=`, `=` when absent — and a version, which
may be partial (`1` is `1.0.0`, `1.2` is `1.2.0`):

```koloq
var supported : semver.VersionRange = semver.parse_range(">=0.2, <0.3")
supported.satisfies(semver.parse("0.2.5"))    // true
supported.satisfies(semver.parse("0.3.0"))    // false
io.println(supported.to_string())             // >=0.2.0,<0.3.0
```

## 128.5 Limitations

- The numeric components hold on 64 bits (up to 18446744073709551615); a larger one is
  not a valid version here.
- No npm- or Cargo-style ranges: no `^1.2`, `~1.2`, `1.x`, `1.2 - 1.4` nor `||`, only a
  conjunction of comparators.
- No "loose" versions: `parse` refuses `v1.2.3` and `1.2`; a tool that accepts them
  removes the `v` or completes the version itself.
- The requirement rule of a package manager (koloq's `"1.2"` meaning at least 1.2.0 and
  below 2.0.0, Appendix G) is not part of the module: it is the tool's policy, not the norm.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/semver/`](../demo/semver/):
- [`main.kq`](../demo/semver/src/main.kq)
- [`README.md`](../demo/semver/README.md)

---

Continue to [`runtime`](129-runtime.md).
