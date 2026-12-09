# 71. `config`

`config` aggregates TOML files, INI files, and environment variables into a single
configuration tree, with dotted-path typed access (`"server.host"`) and priority-based
merging of multiple sources. It is pure orchestration over
[`encoding.toml`](66-encoding.toml.md), [`encoding.ini`](64-encoding.ini.md),
[`os`](72-os.md), and [`convert`](50-convert.md) — reusing `TomlValue` as its internal
tree, the same way `encoding.ini` does.

```koloq
import config
```

## 71.1 Building a `Config`

Given two small files:

```koloq
import io.file
import fs.temp

var dir : string = fs.temp.create_dir_path("cfg_")
io.file.write_file(dir + "/app.toml", "[server]\nhost = \"example.org\"\n")
io.file.write_file(dir + "/app.ini", "[server]\nport = 9090\n")
```

```koloq
var cfg : config.Config = config.Config.from_toml(dir + "/app.toml")
var cfg2 : config.Config = config.Config.from_ini(dir + "/app.ini")
var cfg3 : config.Config = config.Config.from_env("APP_")   // see §71.3
```

`from_toml` and `from_ini` throw `ConfigException` when the file is missing or malformed;
`config.Config()` is an empty configuration.

Layer sources by priority with `merge` — the argument wins on conflict. `merge` returns a new
configuration and changes neither side (the result shares no table with them), so calls chain:

```koloq no-check
var merged : config.Config = config.Config.from_toml("defaults.toml")
    .merge(config.Config.from_toml("local.toml"))
    .merge(config.Config.from_env("APP_"))
```

A key present as a table on both sides merges recursively; any other combination
(including a table on only one side, or two scalars) is fully overwritten by the
higher-priority side.

## 71.2 Typed Access

```koloq no-check
cfg.has(path: string) -> bool
cfg.keys() -> array<string, 0>     // every leaf as a dotted path ("server.host"); an array value counts as one leaf

cfg.get_string(path: string) -> string    // requires the value to already be a STRING
cfg.get_int(path: string) -> int64        // accepts a typed TOML value OR a string (parsed)
cfg.get_bool(path: string) -> bool
cfg.get_float(path: string) -> float64

cfg.get_string_or(path, default: string) -> string   // and the _or variant of each of the above
cfg.get_tree(path: string) -> encoding.toml.TomlValue  // drop to the raw tree for a sub-section
```

```koloq
var host : string = cfg.get_string("server.host")   // "example.org"
var port : int64  = cfg.get_int_or("server.port", 8080)       // 8080: app.toml has no port
```

`get_string` is stricter than `get_int`/`get_bool`/`get_float`: it requires the
underlying value to *already be* a string node — no stringification of a TOML
int/bool/float. The numeric/boolean getters, by contrast, accept either the natively
typed TOML value or a string (parsed via [`convert`](50-convert.md)) — needed because a
value sourced from the environment always arrives as text.

Any lookup failure — missing path, wrong type — throws `ConfigException` (extends
`Exception`, see [`root`](48-root.md)); use the `_or` variants, or `has()` first, to
avoid it.

## 71.3 From the Environment

```koloq no-check
config.Config.from_env(prefix: string) -> Config
```

Enumerates every environment variable starting with `prefix`, strips the prefix, then
converts the remainder to a dotted path: lowercase, and `_` becomes `.`. So with
`prefix = "APP_"`, the variable `APP_SERVER_HOST` becomes the path `"server.host"`. An empty prefix takes every variable. Each value
is a string node, read with `get_string` or parsed by the typed getters.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/config/`](../demo/config/):
- [`main.kq`](../demo/config/src/main.kq)
- [`README.md`](../demo/config/README.md)

---

This closes Part XVI. Continue to Part XVII, [`os`](72-os.md).
