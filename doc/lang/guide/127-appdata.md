# 127. `appdata`

`appdata` tells an application where to keep what it **writes**: its data, configuration,
state and cache, by the conventions of each platform, in directories private to the user. The
files a package ships, read-only, are its resources ([chapter 126](126-resources.md));
`appdata.seed` makes a data file from one, once.

```koloq
import appdata
```

---

## 127.1 The Four Directories

An application names itself; `appdata` gives its directories, created on demand (with
permissions `0700` on Unix):

| Function | What goes there | Linux (XDG) | macOS | Windows |
|---|---|---|---|---|
| `data_dir(app)` | what the user would lose (a wallet, a vault) | `~/.local/share/<app>` | `~/Library/Application Support/<app>` | `%APPDATA%\<app>\data` |
| `config_dir(app)` | the user's settings | `~/.config/<app>` | `…/Application Support/<app>/config` | `%APPDATA%\<app>\config` |
| `state_dir(app)` | kept between runs, not worth a backup (history, logs) | `~/.local/state/<app>` | `…/Application Support/<app>/state` | `%LOCALAPPDATA%\<app>\state` |
| `cache_dir(app)` | deletable at any time | `~/.cache/<app>` | `~/Library/Caches/<app>` | `%LOCALAPPDATA%\<app>\cache` |

On Linux and the BSDs, an absolute `$XDG_DATA_HOME`, `$XDG_CONFIG_HOME`, `$XDG_STATE_HOME` or
`$XDG_CACHE_HOME` takes the place of the default. `path_for(app, category, platform, home)` gives
the directory for another platform, without creating it:

```koloq
io.println(appdata.path_for("money", "cache", "darwin", "/Users/ada")) // "/Users/ada/Library/Caches/money"
```

`platform` takes `os.platform()`'s names (`"linux"`, `"darwin"`, `"windows"`; any other is a
Unix that follows XDG), and `category` is `"data"`, `"config"`, `"state"` or `"cache"`. When
`KOLOQ_DATA_HOME` is set (127.3), `path_for` gives its directory too.

The name follows a package name's rules (not empty, no `/`, `\` or `..`); an invalid name or
category, or a directory that cannot be created, throws `AppDataException`.

---

## 127.2 Files in the Data

`data_path(app, rel)` gives a file's path in the data directory, its directories created;
`seed(app, rel, package, resource_rel)` makes that file from a resource of a package the first
time, and never replaces it afterwards:

```koloq no-check
import appdata
import fs
import io.file

var wallet : string = appdata.seed("money", "wallet.money", "money", "default_wallet.money")
var text : string = io.file.read_file(wallet)
// ... the user changes it ...
fs.write_text_atomic(wallet, text)
```

(The block needs the package `money` and its resource deployed, and writes in the user's
data: it is not run here.) `data_path` and `seed` return the file's path.

`fs.write_text_atomic` and `fs.write_bytes_atomic` ([chapter 69](69-fs.md)) write to a temporary
file beside the target, then replace it: an interrupted save leaves the previous file intact.

---

## 127.3 Moving Everything: `KOLOQ_DATA_HOME`

When `KOLOQ_DATA_HOME` is set, the four directories of `app` are
`$KOLOQ_DATA_HOME/<app>/{data,config,state,cache}`, on every platform:

- `koloq run` sets it to `target/<profile>/data`: a development run never touches the user's
  real data (`koloq run --user-data` uses them);
- `koloq test` sets it to a new temporary directory for each test program;
- a deployment sets it to the service's place (`/var/lib/<service>`, a container volume).

The environment is read at each call: a program that changes it sees the change.

Appendix G, [Resources and user data](appendix-g-koloq.md#resources-and-user-data-what-a-program-reads-what-it-writes),
puts it together with the resources: what goes where for `koloq run`, `koloq test`, VS Code,
an installed program and a service.

---

## 127.4 Limitations

- On Windows the permissions are those of the user's profile (private already); the mode is
  not applied.
- An existing directory keeps its permissions: only the directories `appdata` creates are made
  private.
- No migration of the data's format between versions of an application: that is the
  application's own business.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/appdata/`](../demo/appdata/):
- [`main.kq`](../demo/appdata/src/main.kq)
- [`README.md`](../demo/appdata/README.md)

---

Continue to [`semver`](128-semver.md).
