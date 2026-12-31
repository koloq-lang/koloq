# Koloq Standard Library Demos

This directory contains standalone, real-world demonstrator programs for the **Koloq Standard Library**, authored as part of the standard library showcase initiative.

Each demo is a self-contained koloq package — its `koloq.toml`, its sources in `src/`
and a descriptive `README.md` — and `doc/lang/demo/` is the workspace that groups them.

## Running the demos

With the Koloq toolchain on `PATH` (see [§3 Compilation](../guide/03-compilation.md),
and [Appendix G](../guide/appendix-g-koloq.md) for koloq itself):

```bash
cd doc/lang/demo
koloq build                        # compiles every demo into target/debug/
koloq run -p encoding_json_demo    # builds (if needed) and runs one demo
```

Inside a demo's directory, `koloq run` alone runs that demo. Every package is named
after its directory with a `_demo` suffix (`encoding_json/` is `encoding_json_demo`,
`tui/01_hello_buffer/` is `tui_hello_buffer_demo`; `actor_runtime/` is `runtime_demo`); the suffix keeps a demo's name
apart from the module it shows, since a program can't import a module of its own
name. `koloq tree` lists the packages; `koloq doc` documents them all.

The test suite builds the whole workspace and runs the deterministic demos
(`tests/pkg/programs/demos.kq`): a demo that stops compiling is caught.

The two demos with something to build or check besides themselves show how koloq
handles it: `vm_dynlib` depends on its `plugin/` package, a dynamic library koloq
builds and places next to it; `vm_ffi` declares the native libraries it loads
(`[native]` in its `koloq.toml`).

---

## 🧭 Wave 1 Inventory: Numerics, Math, Collections & Functions

| Module | Demo Path | Key Concepts Covered |
|---|---|---|
| **`convert`** | [`convert/`](convert/) | Safe parsing, radix conversions (bases 2 to 36), `.to_hex()`, `.to_bin()`, storage unit scaling (B/KiB/MiB/GiB). |
| **`math`** | [`math/01_ballistics_simulation/`](math/01_ballistics_simulation/) | 2D kinematic trajectory, `.cos()`, `.sin()`, `.hypot()`, `.atan2()`, `.to_radians()`, ASCII trajectory profile. |
| **`math`** | [`math/02_special_functions_analysis/`](math/02_special_functions_analysis/) | Hyperbolic trigonometry (`cosh`, `sinh`, `tanh`), catenary curve, logarithms, `math.gcd`, `math.lcm`, `math.lerp`. |
| **`bigint`** | [`bigint/`](bigint/) | Arbitrary-precision math, giant factorials ($100!$), Fibonacci sequence up to $F(300)$, modular exponentiation (toy RSA). |
| **`decimal`** | [`decimal/`](decimal/) | Exact fixed-point arithmetic, float imprecision avoidance, commercial invoices with VAT, banker's rounding (`HALF_EVEN`). |
| **`random`** | [`random/`](random/) | Monte Carlo $\pi$ estimation ($100\,000$ points), weighted loot drops (`choice_weighted`), Fisher-Yates array shuffle, seeded `Rng`. |
| **`stats`** | [`stats/`](stats/) | Univariate latency metrics (mean, median, mode, variance, stddev), quartiles & $P_{95}$, Pearson correlation, linear regression. |
| **`collections`** | [`collections/`](collections/) | PriorityQueue job dispatcher with 3-way comparator, `Set` deduplication, `OrderedMap` insertion order, `Deque` sliding window. |
| **`iter`** | [`iter/`](iter/) | Lazy stream pipeline (`filter`, `transform`, `skip`, `take`), terminal operations (`all`, `any`, `find`, `collect`), `.enumerate()`, `.chain()`. |
| **`sort`** | [`sort/`](sort/) | Custom compound comparators (`enum root.Ordering`), in-place vs non-destructive sorting, binary search, float sorting. |
| **`func`** | [`func/`](func/) | Higher-order factories (`partial`, `compose`, `curry`), forward pipelines (`pipe3`), argument flipping, repeated calls, `Memoizer`. |

---

## 🧭 Wave 2 Inventory: I/O, File System, OS & Execution

| Module | Demo Path | Key Concepts Covered |
|---|---|---|
| **`io`** | [`io/`](io/) | Console output (`println`, `eprintln`), custom `io.stream` readers and writers (`ReaderBase`, `WriterBase`), `io.stream.copy`, chunked reads. |
| **`fs`** | [`fs/`](fs/) | Directory tree setup, a recursive walker with sizes (`list_dir`, `metadata`), globbing (`glob_in`), existence checks, recursive removal. |
| **`fs_temp`** | [`fs_temp/`](fs_temp/) | Managed temporary files & directories, automatic cleanup, keeping a temporary with `.keep()`. |
| **`fs_watch`** | [`fs_watch/`](fs_watch/) | File system event watching: event polling (`Watcher.watch_with`, `poll`, `ChangeKind.CREATED`/`MODIFIED`/`DELETED`), `close`/`is_open`. |
| **`path`** | [`path/`](path/) | Lexical path manipulation: components, normalization, `join`, `with_extension`, `with_name`, shell patterns (`fnmatch`). |
| **`config`** | [`config/`](config/) | Layered configuration: TOML sources merged, typed getters (`get_int`, `get_int_or`…), dotted keys. |
| **`os`** | [`os/`](os/) | The process's arguments (`args`), environment variables (`get_env`, `get_env_or`, `has_env`, `set_env`, `env_keys`), the platform name (`platform`), `exit`. |
| **`appdata`** | [`appdata/`](appdata/) | An application's data, configuration, state and cache per platform (`appdata.data_dir`, `appdata.seed`), `KOLOQ_DATA_HOME`, atomic writes (`fs.write_text_atomic`). |
| **`resources`** | [`resources/`](resources/) | A package's non-code files shipped in `resources/` and found by package name (`resources.read_text`, `resources.list`, `resources.exists`), deployed by `koloq build` beside the program, `[resources].exclude`, `ResourceException`. |
| **`runtime`** | [`actor_runtime/`](actor_runtime/) | Checking an actor deployment: a `runtime.toml`'s pools and `await` timeout, the `.actor` descriptors' supervision and restart delays, and what the VM would refuse (`read_runtime_config`, `read_dir`, `check_dir`, `RuntimeConfigException`). |
| **`env`** | [`env/`](env/) | Typed environment variable lookups with defaults, `require`, `.env` files (dotenv). |
| **`process`** | [`process/`](process/) | External process execution (`Command` builder), stdout/stderr stream capture, working directory override, exit codes; a program on a pseudo-terminal (`start_pty`), read by an actor. |
| **`os.signal`** | [`os_signal/`](os_signal/) | POSIX signal handling (`os.signal.notify`), software interrupts (`os.signal.raise`), clean shutdown simulation via `SIGUSR2`. |
| **`time`** | [`time/`](time/) | High-resolution monotonic timers (`Instant`), micro-benchmarking execution duration, thread sleep suspension. |
| **`datetime`** | [`datetime/`](datetime/) | Civil calendar dates, civil times, leap-year checks, IANA timezone conversions (`DateTime`, `TimeZone`), ISO-8601 formatting. |
| **`sys`** | [`sys/`](sys/) | Hardware metrics & identity, CPU core count, page size, total RAM, filesystem disk usage (`DiskUsage`), PID, hostname, user. |

---

## 🧭 Wave 3 Inventory: Encodings & Data Formats

| Module | Demo Path | Key Concepts Covered |
|---|---|---|
| **`encoding.binary`** | [`encoding_binary/`](encoding_binary/) | TLV protocol packetizer, multi-byte endianness (`Endian.BIG`), `BinaryWriter`, `BinaryReader`, buffer bounds checking. |
| **`encoding.codecs`** | [`encoding_codecs/`](encoding_codecs/) | Pure Koloq transcoders: Base64 (standard & URL-safe), Hex (lower/upper), Base32, DNSSEC Base32-hex, `EncodingException`. |
| **`encoding.html`** | [`encoding_html/`](encoding_html/) | Escaping between tags (`escape(s, false)`) and in attribute values (`escape(s)`), `unescape` as HTML5 decodes references (named, with or without `;`, decimal and hexadecimal, the Windows-1252 remapping), the entity table (`has_entity`, `entity`, `HtmlException`). |
| **`encoding.csv`** | [`encoding_csv/`](encoding_csv/) | RFC 4180 CSV parsing, custom dialects, column header binding, filtering records by named columns, re-formatting export. |
| **`encoding.ini`** | [`encoding_ini/`](encoding_ini/) | Multi-section INI configuration files, comments (`#` and `;`), quotation stripping, AST mutation, serialization via `stringify()`. |
| **`encoding.json`** | [`encoding_json/`](encoding_json/) | RFC 8259 JSON parser, AST tree navigation (`JsonValue`), typed scalar accessors, object factories, compact & pretty formatting. |
| **`encoding.markdown`** | [`encoding_markdown/`](encoding_markdown/) | CommonMark 0.30 rendering as markdown-it (`to_html`, `inline_to_html`), options (raw HTML escaped, HTML4 void elements, line breaks, GFM tables & strikethrough), the `MdNode` document tree: table of contents, link rewriting, table alignments. |
| **`encoding.mime`** | [`encoding_mime/`](encoding_mime/) | Static web asset MIME resolution, text vs binary detection, case normalization, reverse MIME-to-extension lookups. |
| **`encoding.pem`** | [`encoding_pem/`](encoding_pem/) | RFC 7468 PEM container encoding, multi-cert bundle traversal (`PemReader`), fast header inventory (`labels`), DER byte extraction. |
| **`encoding.toml`** | [`encoding_toml/`](encoding_toml/) | TOML v1.0.0 project manifest parser, nested table traversal, scalar extraction, programmatic AST manipulation, serialization. |
| **`encoding.xml`** | [`encoding_xml/`](encoding_xml/) | XML 1.0 document parsing, DOM tree navigation (`XmlNode`), XPath expressions & attribute predicates (`//item[@category]`), generation. |
| **`encoding.yaml`** | [`encoding_yaml/`](encoding_yaml/) | Safe YAML subset parser, multi-document Kubernetes manifest streaming (`parse_all`), AST inspection, multi-doc serialization. |

---

## 🧭 Wave 4 Inventory: Text Processing, Buffers & Serialization

| Module | Demo Path | Key Concepts Covered |
|---|---|---|
| **`text`** | [`text/`](text/) | High-performance `StringBuilder`, UTF-8 codec & validation, byte vs rune lengths, casing, paragraph layout (`wrap`, `fill`, `shorten`). |
| **`unicode`** | [`unicode/`](unicode/) | Canonical normalization (`NFC`, `NFD`), code point categories & properties, official character names, UAX 29 graphemes & cell width. |
| **`bytes`** | [`bytes/`](bytes/) | Mutable FIFO `bytes.Buffer`, sub-sequence pattern matching/replacement, streaming `Splitter`, canonical 2-column binary hexdump. |
| **`regex`** | [`regex/`](regex/) | Regex compilation, named groups `(?P<name>)`, log parsing, sensitive data masking (`replace_all`), tokenizing (`split`). |
| **`semver`** | [`semver/`](semver/) | Semantic versions (SemVer 2.0.0): strict parsing, the norm's precedence for sorting releases, increments, ranges of comparators. |
| **`serialize`** | [`serialize/`](serialize/) | RTTI-driven binary object graph serialization, circular reference preservation, header inspection (`peek_type_name`), schema validation. |

---

## 🧭 Wave 5 Inventory: Network & Communication Protocols

| Module | Demo Path | Key Concepts Covered |
|---|---|---|
| **`net.addr` & `net`** | [`net_addr/`](net_addr/) | IPv4/IPv6 address primitives (`IpAddr`), socket parsing (`net.parse_addr`), pure-Koloq CIDR subnet calculator, containment testing, Datagrams. |
| **`net.socket` & `net`** | [`net_socket/`](net_socket/) | TCP server/client streaming lifecycle (`TcpListener`, `TcpStream`), bidirectional echo, UDP connectionless datagram exchange (`UdpSocket`). |
| **`net.url`** | [`net_url/`](net_url/) | RFC-3986 URL parsing into components, absent element safety, mutation, query parameter builder (`Query`), form decoding, relative resolution. |
| **`net.http`** | [`net_http/`](net_http/) | HTTP Request/Response lifecycle, methods and RFC status codes, micro REST dispatcher pattern, multipart/form-data builder and parser. |
| **`net.tls`** | [`net_tls/`](net_tls/) | TLS Context configuration, ALPN protocols (`h2`, `http/1.1`), X.509 Certificate modeling, RFC 6125 wildcard hostname verification, exception hierarchy. |
| **`net.websocket`** | [`net_websocket/`](net_websocket/) | RFC-6455 full-duplex messaging, background server Koloq Actor, client upgrade handshake, text/binary frames, ping/pong heartbeats, clean close. |
| **`net.dns`** | [`net_dns/`](net_dns/) | CLI-style DNS inspector (dig), typed record models (`DnsRecord`, `MxRecord`, `SrvRecord`), live A/AAAA/MX/TXT resolutions, wrong-cast safety, NXDOMAIN. |
| **`net.mail` & `net.smtp`** | [`net_mail_smtp/`](net_mail_smtp/) | RFC-5322 address parsing, multipart transactional email composition (text, HTML, attachments), MIME wire rendering, inbound parsing, SMTP profiles. |
| **`net.oauth`** | [`net_oauth/`](net_oauth/) | An orders API protected by OAuth 2.1 access tokens: its RFC 9728 metadata, a `TokenVerifier` kept in an actor, a scope per route, the 401/403/400 answers of RFC 6750; served over HTTP with `--serve`; a command-line sign-in with a device code with `--sign-in`. |

---

## 🧭 Wave 6 Inventory: Data, Cryptography & Security

| Module | Demo Path | Key Concepts Covered |
|---|---|---|
| **`db`** | [`db/`](db/) | In-memory SQLite connection, DDL table definitions, parameterized typed queries (`Value`), prepared statements, cursor iteration, ACID transactions (commit/rollback), BLOB storage. |
| **`compress`** | [`compress/`](compress/) | Stream & buffer compression (Gzip, Zlib, Deflate) across compression levels (`FAST` to `BEST`), Zip archives (`ZipWriter`/`ZipReader`), batch shortcuts (`zip_create`/`zip_extract_all`), Unix Tar archives. |
| **`hash`** | [`hash/`](hash/) | Fast non-cryptographic fingerprints (xxHash64, FNV-1a), seeded hashes, incremental streaming `Hasher`, IEEE 802.3 CRC-32, 64-bit ECMA/XZ CRC-64, Adler-32, resumable checksums. |
| **`crypto`** | [`crypto/`](crypto/) | CSPRNG tokens (`random_bytes`) and bounded integers (`random_int`), cryptographic hash digests (SHA-256, SHA-512, SHA3-256, BLAKE3), streaming `Hasher`, HMAC signatures, timing attack mitigation (`constant_time_equals`). |
| **`crypto.kdf`** | [`crypto_kdf/`](crypto_kdf/) | Memory-hard Argon2id password hashing (RFC 9106), PBKDF2-HMAC-SHA256 (NIST SP 800-132), Scrypt (RFC 7914), HKDF domain-separated subkey extraction and expansion (RFC 5869), `KdfException`. |
| **`crypto.cipher`** | [`crypto_cipher/`](crypto_cipher/) | Authenticated Encryption with Associated Data (AEAD) using AES-256-GCM (NIST SP 800-38D) and ChaCha20-Poly1305 (RFC 8439), CSPRNG nonces (`random_nonce`), AAD binding, bit-flip tamper rejection. |
| **`crypto.sign`** | [`crypto_sign/`](crypto_sign/) | Asymmetric software release signing with Ed25519 (RFC 8032), public signature verification, X25519 Elliptic Curve Diffie-Hellman key agreement (RFC 7748), RFC 7748 known-answer verification test. |
| **`crypto.pkey`** | [`crypto_pkey/`](crypto_pkey/) | Enterprise public-key cryptography: RSA-2048 with PSS and PKCS#1 v1.5 schemes, NIST Elliptic Curves P-256 and P-384, ECDSA signatures, NIST ECDH key agreement pipeline with HKDF session expansion. |
| **`crypto.x509`** | [`crypto_x509/`](crypto_x509/) | X.509 v3 certificate parsing from PEM, authority chain of trust validation (`issued_by`, `is_self_signed`), RFC 6125 hostname matching (CN, SAN wildcards), public key extraction and ECDSA verification, DER/PEM roundtripping. |
| **`crypto.jwt`** | [`crypto_jwt/`](crypto_jwt/) | Access tokens between an identity service and an API: an Ed25519 key published as a JWK set, an RFC 9068 access token signed `EdDSA`, each request checked (issuer, audience, expiry, type, scopes) and answered 200, 401 or 403, key rotation. |
| **`uuid`** | [`uuid/`](uuid/) | RFC 4122 random UUID v4, modern RFC 9562 time-ordered monotonic UUID v7 (optimal for database indices), deterministic namespace UUID v5 (SHA-1), Nil UUID, string normalization, 16-byte binary wire serialization. |

---

## 🧭 Wave 7 Inventory: Concurrency, Virtual Machine & CLI

| Module | Demo Path | Key Concepts Covered |
|---|---|---|
| **`lang.actor`** | [`vm_actor/`](vm_actor/) | Concurrent worker actor pool, asynchronous non-blocking message passing (`async`), `all_responses` / `first_response` future coordination, global actor registry (`register`/`lookup`/`unregister`), `ActorInfo` introspection, pool topology. |
| **`lang.dynlib`** | [`vm_dynlib/`](vm_dynlib/) | Compiling dynamic `.kqd` module libraries, runtime late-binding (`dynlib.load`), symbol discovery & export kind inspection (`ExportKind.FUNCTION`, `TYPE`, `DATA`), RTTI struct reflection, handle invalidation (`unload`). |
| **`lang.ffi`** | [`vm_ffi/`](vm_ffi/) | Foreign Function Interface (FFI) to C native shared libraries (`libm`, `libc`), typed parameter/return signatures, CValue boxing/unboxing, POSIX & math routines, C struct/array ABI roundtrip, null pointer safety, `FfiException`. |
| **`lang.gc`** | [`vm_gc/`](vm_gc/) | Generational garbage collector telemetry (`GcStats`), manual full collection (`gc.collect`), targeted generational sweeps (`collect_generation` for YOUNG/MATURE/OLD), heap compaction (`gc.compact`), latency-critical pause/resume (`disable`/`enable`), allocation threshold tuning. |
| **`lang.vm`** | [`vm_metrics/`](vm_metrics/) | The program's own VM metrics in one snapshot (`VmMetrics`): heap size and use over every heap, collections, total time and longest pause, actors alive and heaps held, messages waiting in the mailboxes; a health rule a service checks every second. |
| **`lang.reflect` & `lang.rtti`** | [`vm_reflect_rtti/`](vm_reflect_rtti/) | Runtime type inspection (`lang.rtti`), class hierarchy & inheritance (`parent`, `is_derived_from`), dynamic field discovery (`fields`), universal reflection boxing (`lang.reflect.Any`), dynamic property access (`get_field`, `set_field`), synthesized SQL DDL/DML. |
| **`template`** | [`template/`](template/) | Text and HTML templating engine, AST compilation (`template.compile`), variable substitution, nested object traversal, conditionals (`@{ if } ... @{ else } ... @{ end }`), loops (`@{ for } ... @{ end }`), automatic HTML escaping. |
| **`test` & `test.bench`** | [`test_bench/`](test_bench/) | Test suites with setup/teardown lifecycle (`TestSuite`), assertions (`assert_true`, `assert_eq`, `assert_ne`, `assert_near`, `assert_throws`), runner summary report (`TestRunner.run_and_report`), auto-tuned micro-benchmarks (`test.bench.BenchRunner`, `ns/op` report). |
| **`log`** | [`log/`](log/) | Leveled logging (`TRACE` through `FATAL`), threshold filtering, multi-sink dispatch (`ConsoleSink`, `FileSink`, custom `JsonMemorySink`), structured contextual fields (`with_field`), fast guard evaluation (`is_enabled`), `LogException` safety. |
| **`cli`** | [`cli/`](cli/) | Declarative command-line argument parser, subcommands (`deploy`, `rollback`, `inspect`), typed options (`STRING`, `INT`, `FLOAT`), choices, multi-value repeatable options, short-flag combining (`-vd`), `--` delimiter, automatic UNIX usage/help formatting. |
| **`term`** | [`term/`](term/) | Terminal detection (`is_stdout_atty`, `is_color_enabled`, `color_depth`, `size`), ANSI-16, 256-color palette, 24-bit TrueColor RGB, Unicode metrics (`char_width`, `visible_len`, `strip_ansi`), rich markup with icon glyphs (`{{tick}}`, `{{cross}}`, `{{warn}}`), box & panel drawing (`ROUNDED`, `ASCII`), cursor escapes. |
| **`shell`** | [`shell/`](shell/) | Interactive shell interpreter, command history ring buffer with deduplication and search, variable expansion (`$VAR`, `${VAR:-default}`), pipeline and redirection parsing, extensible `Command` classes, UNIX man page generation (`format_help`), embedded `Shell` execution, auto-completion engines (`CommandCompleter`, `WordCompleter`). |
| **`tui`** | [`tui/`](tui/) | Full suite of 7 interactive Terminal User Interface applications: `01_hello_buffer`, `02_layout_dashboard`, `03_form_controls`, `04_data_browser`, `05_turbo_desktop`, `06_system_monitor`, `07_mouse_interactive`. |

---

## 🧭 Wave 8 Inventory: Internationalization & Localization

| Module | Demo Path | Key Concepts Covered |
|---|---|---|
| **`locale`** | [`locale/`](locale/) | BCP 47 language tags, regional numeric & percentage formatting, exact currency rendering with `decimal.Decimal`, localized calendar dates (months, weekdays), linguistic collation (`Collator`), ergonomic extensions (`.to_localized_string()`). |
| **`i18n`** | [`i18n/`](i18n/) | Multi-lingual message bundles (`MessageBundle`), dynamic locale switching, regional fallback cascade (`fr-CA` → `fr` → `en`), contextual disambiguation (`pgettext`), ICU/CLDR pluralization rules (`ngettext`), template interpolation (`TranslationArgs`), ergonomic extensions (`.tr()`, `.tr_args()`). |

---

## 🧭 Wave 9 Inventory: AI

| Module | Demo Path | Key Concepts Covered |
|---|---|---|
| **`ai`** (agents) | [`ai_agent/`](ai_agent/) | `AgentLoop` with tools and a hook that refuses a sensitive call (`on_tool_call`), a turn run at once (`run`), the `Agent` actor (`spawn<ai.Agent>(mov loop)`), `start` with an `AgentObserver` that approves a permission (`approve`), a turn cancelled while it waits (`cancel`, `status`), on a scripted `MockModel`. |
| **`ai.acp`** | [`ai_acp/`](ai_acp/) | The Agent Client Protocol from both sides in one program: an `ai.acp.Server` of `ai.Agent`s on stdio, and an `ai.acp.Client` that starts it, opens a session with an MCP server, follows its updates and grants a permission (`on_permission`, `option_of`). |
| **`mcp`** | [`mcp/`](mcp/) | A notes server for assistants: two tools (one with a JSON result and its schema), a resource, a prompt; a client connected in the same process (the lists, the calls, a tool error, a protocol error); a scripted model using the server's tools through an `ai.AgentLoop`; a real stdio server with `--stdio`. |
| **`mcp`** (OAuth) | [`mcp_oauth/`](mcp_oauth/) | A files server protected by OAuth 2.1 (`bind_http` with a `TokenVerifier`, a scope per tool, `access_grant`) and an assistant that signs in: the 401 and its challenge, `discover_auth`, `authorize` with the browser, the 403 `insufficient_scope` and the second sign-in, a token for another server refused; `--serve` and `--connect` for a real identity provider. |
| **`metrics`** & **`metrics.health`** | [`metrics/`](metrics/) | An HTTP service that measures itself: a counter by route (`counter_with`, `labels`), a latency histogram and its timer (`start_timer`, `stop`), a gauge, all module `val`s every connection's actor updates; readiness while the store loads (`set_ready`), liveness (`set_live`); `/livez`, `/readyz` and `/metrics` served by `health.mount`, in the Prometheus text format. |

---
