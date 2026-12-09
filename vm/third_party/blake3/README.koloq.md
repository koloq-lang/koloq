# BLAKE3 — vendored, portable C only

Upstream: <https://github.com/BLAKE3-team/BLAKE3>, `c/` subdirectory.
Version: **1.8.7** (`BLAKE3_VERSION_STRING` in `blake3.h`).
Licence: dual CC0-1.0 / Apache-2.0 — both texts are here, `LICENSE_CC0` and
`LICENSE_A2`, unmodified.

## Why this is vendored at all

The `crypto` module binds OpenSSL 3.x for every function except two, because
BLAKE3 is not in OpenSSL at all and Argon2id is only an optional 3.2+
provider. `crypto.Algorithm.BLAKE3` is named honestly rather than silently
substituting BLAKE2, so the algorithm has to come from somewhere. This is the algorithm authors' own
reference implementation, which is also what the Python reference VM uses via
its `blake3` package — the lowest-divergence source available.

## What was taken, and what was left out

Taken, unmodified:

    blake3.h  blake3.c  blake3_dispatch.c  blake3_impl.h  blake3_portable.c

Left out: every SIMD path (`blake3_sse2.c`, `blake3_sse41.c`, `blake3_avx2.c`,
`blake3_avx512.c`, their `*_x86-64_*.S` assembly siblings, and
`blake3_neon.c`), plus upstream's own build files and tests.

The build therefore defines `BLAKE3_NO_SSE2`, `BLAKE3_NO_SSE41`,
`BLAKE3_NO_AVX2`, `BLAKE3_NO_AVX512` and `BLAKE3_USE_NEON=0`, which routes
`blake3_dispatch.c` entirely through `blake3_portable.c`. The NEON one is a
value, not a bare define: `blake3_impl.h` autodetects AArch64 and turns NEON
*on* unless `BLAKE3_USE_NEON` is explicitly `0` — omitting it leaves an
undefined `blake3_hash_many_neon` at link time on Apple silicon.

Portable-only is a deliberate trade, not an oversight: it keeps this to five
dependency-free C files with no assembler and no per-architecture build
logic, which is what makes the MSVC and RP2040 ports free rather than a
second porting job. `crypto` hashing is not on any hot
path this VM has; if that ever changes, the SIMD files drop in beside these
without touching a single call site.

## Verification

Digests were compared byte-for-byte against the `blake3` Python package (an
independent implementation, not published vectors from memory) over
the empty input, `"abc"`, a 43-byte string and a 256-byte buffer (the last
crossing BLAKE3's block and chunk boundaries). All four identical. The
`crypto` module's own conformance programs re-check this end to end.

## Updating

Copy the same five files from a newer upstream `c/` directory and re-run the
comparison above. Do not add the SIMD sources without also adding their
build-time CPU detection — `blake3_dispatch.c` picks a path at runtime and
will call whatever it thinks is available.
