# 82. `net.url`

`net.url` parses, builds, and manipulates URLs per RFC 3986: scheme, userinfo, host,
port, path, query, and fragment, plus multi-valued order-preserving query-string
handling and percent-encoding. Pure string processing — no I/O.

```koloq
import net.url
```

## 82.1 `Url`

```koloq
var u : net.url.Url = net.url.parse("https://user:pw@example.com:8443/api/v1?q=1#top")
```

```koloq no-check
fn scheme() -> string / host() -> string / path() -> string / raw_path() -> string
fn has_port() -> bool / port() -> uint16
fn has_userinfo() -> bool / username() -> string / has_password() -> bool / password() -> string
fn has_query() -> bool / query() -> Query / raw_query() -> string
fn has_fragment() -> bool / fragment() -> string

fn set_scheme(v) / set_host(v) / set_port(v) / set_path(v) / set_fragment(v) / set_query(q)
fn to_string() -> string
```

**Test `has_*()` before reading an optional component** — `port()`, `username()`,
`password()`, `fragment()` all throw `UrlException` (extends `Exception`, see
[`root`](48-root.md)) if the component is absent.

```koloq
if u.has_port() {
    io.println("{u.port()}")
}
```

`net.url.parse(s: string, strict: bool = true) -> Url` throws `UrlException` on
malformed input: an invalid scheme, a port that is not a number from 0 to 65535, unbalanced IPv6
brackets, a malformed `%XX`. With `strict = false` it parses on a best-effort basis, in the
style of Python's `urllib.parse`. `path()` is the path with its `%XX` decoded; `raw_path()` is
the path as written.

`net.url.resolve(base: Url, ref: string) -> Url` resolves a relative reference against a
base URL, the same algorithm a browser uses for a relative `href`.

A path or a query written with characters beyond ASCII is kept as written by `parse`
(`raw_path()` returns it unchanged). The HTTP and WebSocket clients send it as the `%XX`
of its UTF-8 bytes, which `net.url.encode_non_ascii` gives:

```koloq
io.println(net.url.encode_non_ascii("/café/a%20b"))   // /caf%C3%A9/a%20b
```

A `Url` and a `Query` are `Printable`: `"{x}"` and `cast<string>(x)` write their text, as
`to_string()` does, and a generic `<T isfrom Printable>` takes them
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

## 82.2 `Query`

Query strings are **multi-valued and order-preserving** — a key can appear more than
once (`?tag=a&tag=b`), and insertion order is retained:

```koloq
var q : net.url.Query = u.query()
```

```koloq no-check
q.has_query_param("q") -> bool
q.query_param("q") -> string           // first value; throws UrlException if absent
q.query_param_all("tag") -> array<string, 0>   // every value for that key
q.keys() -> array<string, 0>
q.query_params() -> map<string, string>        // first value per key, collapsed to a map

q.set_query_param(key, value)   // replace every value for key with one
q.add_query_param(key, value)   // append another value for key
q.remove_query_param(key)
q.to_string() -> string
```

```koloq
var params : map<string, string> = { "search": "koloq lang" }
io.println(net.url.encode_query(params))   // "search=koloq%20lang"

var decoded : net.url.Query = net.url.decode_query("a=1&a=2&b=3")
io.println("{decoded.query_param_all(\"a\").len()}")   // 2
```

`net.url.decode_form`/`encode_form` are the `application/x-www-form-urlencoded`
equivalents (`+` for space, instead of `%20`), for form bodies rather than query
strings.

## 82.3 Percent-Encoding

```koloq no-check
net.url.encode_component(s: string) -> string   // percent-encode a single path/query segment
net.url.decode_component(s: string) -> string   // throws UrlException on a malformed %XX
```

## 82.4 Punycode and International Domain Names

A domain name with characters beyond ASCII travels in its ASCII form: each such label
is written `xn--` followed by its Punycode encoding (RFC 3492).

```koloq no-check
net.url.punycode_encode(s: string) -> string      // "bücher" -> "bcher-kva"
net.url.punycode_decode(s: string) -> string      // throws UrlException if s is not Punycode
net.url.domain_to_ascii(domain: string) -> string    // "bücher.example" -> "xn--bcher-kva.example"
net.url.domain_to_unicode(domain: string) -> string  // the reverse; throws UrlException
```

Labels are separated by `.` or by the ideographic and fullwidth full stops (`。`, `．`,
`｡`), all written `.`. Only the Punycode step of IDNA is applied: no case mapping or
normalization, so lower-case and normalize a name first when comparing. These are the
functions of [`unicode`](99-unicode.md#996-punycode-and-international-domain-names),
throwing this module's `UrlException`; a module that does not need `net` calls
`unicode`'s. To put a whole host name in the form it has on the wire -- normalized,
in lowercase, then converted -- use [`net.host_to_ascii`](78-net.md#781-resolving-and-parsing-addresses).


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/net_url/`](../demo/net_url/):
- [`main.kq`](../demo/net_url/src/main.kq)
- [`README.md`](../demo/net_url/README.md)

---

This closes Part XVIII. Continue to Part XIX, [`db`](83-db.md).
