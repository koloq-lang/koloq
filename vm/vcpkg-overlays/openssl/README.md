# vcpkg overlay: `openssl` without `/Gs0` (Windows ARM64)

The port is an exact copy of vcpkg's official `openssl` port. **One file differs,
`windows/portfile.cmake`**, with one block (the `# Koloq overlay` comment). It removes
`/Gs0` from OpenSSL's `Configurations/10-main.conf` on arm64.

## Why

- **The trigger.** OpenSSL compiles every MSVC target with `/Gs0`, which puts a stack
  probe (`__chkstk`) in **every** function.
- **The bug.** MSVC 18 for ARM64 at `/O2` then miscompiles shrink-wrapped functions. It
  emits `bl __chkstk` **before** saving `lr`, then saves the clobbered `lr`. The function
  returns into itself with `x0 = 1`.
- **The effect.** The first victim is `tls_parse_all_extensions`, so **every TLS
  handshake crashes with `0xC0000005`**. This happens on the client and on the server
  side, and with a 20-line C client that has no Koloq code in it. Nothing reports the
  cause.
- **The fix.** Without `/Gs0`, MSVC keeps its default threshold of 4 KiB: small frames
  get no probe at all, and large ones still do.
- **What stays.** The ARM64 assembly is **kept**. `no-asm` is not needed: the
  miscompilation has nothing to do with the assembly or with `x18`.
- **Line endings.** The patched `portfile.cmake` is LF, like the upstream port, so
  `diff` against upstream shows only the block.

## Versions it was made from and observed with

| what | version |
|---|---|
| vcpkg repository | `4cb050be2cfa7a947cdd2dd1a70e24b17774c979` (2026-09-30) |
| vcpkg tool | 2026-09-26-51bf87ca6e9bf3e622d84ff323bd202ab1ca0c0b |
| upstream port | `openssl` 3.6.4, port-version 1 |
| compiler | MSVC 19.51.36260 for ARM64 (VC tools 14.51.36231, VS Build Tools 18) |
| triplet | `arm64-windows` |

## Use

From Git Bash, outside a `vcvarsarm64` shell, because that shell puts Visual Studio's
own vcpkg first on `PATH`:

```bash
~/Dev/vcpkg/vcpkg.exe install openssl:arm64-windows \
    --overlay-ports="$(cygpath -m ~/Dev/Koloq/vm/vcpkg-overlays)"
```

To check that the overlay was applied, look at
`vcpkg/buildtrees/openssl/arm64-windows-rel/makefile`. It must read
`CNF_CFLAGS=/GF /Gy /MD`, with no `/Gs0`.

## When to drop it

Drop it when the bug is fixed upstream. To test:

1. Install the **upstream** port without this overlay.
2. Rebuild `kqvm`.
3. Run `vm/build/win/tests/test_tls_natives.exe`.

If the test passes, the overlay is no longer needed. If you move to a new vcpkg or
OpenSSL version, re-copy the new upstream port and re-apply the one block, rather than
keeping this copy.
