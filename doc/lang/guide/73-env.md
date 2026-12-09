# 73. `env`

`env` is a strictly complementary layer over [`os`](72-os.md)'s raw environment access:
typed reads with a default, required variables, and `.env` (dotenv) file loading. It does
**not** duplicate `os.get_env`/`os.has_env`/etc. — use `os` directly for raw string
access.

```koloq
import env
import os
```

## 73.1 Typed Access With a Default

```koloq no-check
env.get_int(name: string, default: int64) -> int64
env.get_bool(name: string, default: bool) -> bool
env.get_float(name: string, default: float64) -> float64
```

Returns `default` if the variable is unset; throws `EnvException` if it is set but not
parseable as the requested type: an integer in base 10, `true` or `false` (in any case), a
float. The `EnvException` chains the conversion error as its `cause`.

```koloq
var port : int64 = env.get_int("PORT", 8080)
var debug : bool = env.get_bool("DEBUG", false)
```

## 73.2 Required Variables

```koloq no-check
env.require(name: string) -> string
env.require_int(name: string) -> int64
env.require_bool(name: string) -> bool
env.require_float(name: string) -> float64
```

Throw `EnvException` if the variable is unset, or (for the typed variants) unparseable.
Use these for configuration your program cannot run without.

The deployment normally sets the variable; to try the example, set it first:

```koloq
os.set_env("DATABASE_URL", "postgres://localhost/app")
```

```koloq
var db_url : string = env.require("DATABASE_URL")   // fail fast if not configured
```

## 73.3 Loading a `.env` File

```koloq no-check
env.load_dotenv(path: string)         // throws EnvException if the file is missing/malformed
env.load_dotenv_or(path: string)      // silently does nothing if the file doesn't exist
```

Parses one `KEY=value` pair per line (split at the first `=`, both sides trimmed; one pair
of matching `"` or `'` quotes around the value is removed; blank lines and lines starting with
`#` are skipped) and applies each via `os.set_env` — **without**
overwriting a key already present in the real environment, so real environment variables
always take priority over the `.env` file.

```koloq
env.load_dotenv_or(".env")
try {
    var api_key : string = env.require("API_KEY")
} catch (e: env.EnvException) {
    io.println("API_KEY is set neither in the environment nor in .env")
}
```


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/env/`](../demo/env/):
- [`main.kq`](../demo/env/src/main.kq)
- [`README.md`](../demo/env/README.md)

---

Continue to [`process`](74-process.md).
