/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_NATIVE_H
#define KQVM_NATIVE_H

/* ---- Native catalog dispatch contract --------------------------------------
 * The CALN_IMM opcode's actual implementation function bodies live in
 * dedicated per-module files under src/native/ (math_natives.c,
 * io_natives.c, random_natives.c, convert_natives.c, ...), one per Koloq
 * standard-library module -- one <module>_natives.c file per
 * module, instead
 * of piling every module's handlers into src/core/cpu.c (which is already
 * large with the rest of the CPU's own opcode dispatch).
 *
 * This does NOT change CALN_IMM's own dispatch mechanism: cpu.c's
 * kqvm_native_call is still the single, central switch invoked from
 * TARGET(CALN_IMM) -- a real runtime registry (a handler table filled
 * at startup) buys nothing here, since per-module enable/disable is
 * already a compile-time KQVM_ENABLE_<MODULE> #if (kqvm_config.h), not a
 * runtime concern. What moves out is only each module's OWN id #defines
 * and handler bodies: cpu.c's `default` case does a cheap MIN/MAX id-range
 * check per enabled module and delegates to that module's own
 * kqvm_native_dispatch_<module> entry point declared here, which owns a
 * further switch over its own (module-private) ids. Each dispatch
 * function returns cpu.c's own established native-call contract: 1 if it
 * handled the call, 0 if it already raised a fault itself (e.g. a wrong
 * argument type).
 *
 * Every native module file also needs the small ABI helpers native code
 * reads/writes its stack arguments and result through
 * (kqvm_native_read_stack/kqvm_native_write_stack), plus the two general
 * string helpers most of them need (kqvm_string_bytes,
 * kqvm_cpu_alloc_string_result) -- all four declared in cpu.h (not here):
 * they are genuine CPU-level primitives used well beyond natives (admin
 * SYSCALLs, CAST_REG_REG_IMM's STRING destination), not native-specific.
 */

#include "kqvm/cpu.h"
#include "kqvm/kqvm_config.h"
#include "kqvm/pal.h" /* pal_socket_t, in the net.socket / net.tls bridge below */

#if KQVM_ENABLE_MATH
#define KQVM_NATIVE_ID_MATH_MIN 0x0001u
#define KQVM_NATIVE_ID_MATH_MAX 0x0027u
int kqvm_native_dispatch_math(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_IO
/* The `io` ids, IO_PRINT 0x0201 .. IO_FILE_IS_OPEN 0x0217, all wired (io_natives.c); the
 * unassigned ids in the range (0x0204/0x0205) fault via kqvm_native_dispatch_io's own
 * `default`. A new id past the end moves IO_MAX: an id the range leaves out is known to
 * the loader and refused when it is called.
 */
#define KQVM_NATIVE_ID_IO_MIN 0x0201u
#define KQVM_NATIVE_ID_IO_MAX 0x021Cu
int kqvm_native_dispatch_io(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_RANDOM
#define KQVM_NATIVE_ID_RANDOM_MIN 0x0801u
#define KQVM_NATIVE_ID_RANDOM_MAX 0x0802u
int kqvm_native_dispatch_random(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

/* Native map<K,V> runtime (src/native/map_natives.c, performance track
 * P5) -- part of the root core-runtime id block (0x05xx), never
 * optional: the compiler emits these for every `m[k]`/`m[k] = v`. */
#define KQVM_NATIVE_ID_ROOT_MAP_MIN 0x0510u
#define KQVM_NATIVE_ID_ROOT_MAP_MAX 0x0519u
int kqvm_native_dispatch_map(kqvm_cpu_t* cpu, uint32_t native_id);

#if KQVM_ENABLE_CONVERT
#define KQVM_NATIVE_ID_CONVERT_MIN 0x0601u
#define KQVM_NATIVE_ID_CONVERT_MAX 0x0608u
int kqvm_native_dispatch_convert(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_TEXT
#define KQVM_NATIVE_ID_TEXT_MIN 0x0701u
#define KQVM_NATIVE_ID_TEXT_MAX 0x0711u
int kqvm_native_dispatch_text(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_HASH
#define KQVM_NATIVE_ID_HASH_MIN 0x0B01u
#define KQVM_NATIVE_ID_HASH_MAX 0x0B08u
int kqvm_native_dispatch_hash(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_TIME
#define KQVM_NATIVE_ID_TIME_MIN 0x0402u
#define KQVM_NATIVE_ID_TIME_MAX 0x0407u
int kqvm_native_dispatch_time(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

/* The cause of a native's failure (cpu->os_error_kind, os_error_code), which the
 * standard library adds to its exception's message through os_error (0x0908). */
void kqvm_native_os_error_clear(kqvm_cpu_t* cpu);
/* Before a system call whose failure gives the cause, on the thread that makes it: clears
 * the CPU's cause and the thread's last error (errno, GetLastError). */
void kqvm_native_os_error_begin(kqvm_cpu_t* cpu);
/* A cause the native knows itself (a path too long for its buffer): a PAL_OSERR_* kind. */
void kqvm_native_os_error_set(kqvm_cpu_t* cpu, int kind);
/* After a failed system call, on the thread that made it: the thread's last error. */
void kqvm_native_os_error_capture(kqvm_cpu_t* cpu);
/* "no such file or directory (ENOENT)", "system error 1234", or "" for no cause: the same
 * text on every system, from this table and not from strerror. */
void kqvm_native_os_error_describe(int kind, int code, char* out, size_t cap);

#if KQVM_ENABLE_OS
#define KQVM_NATIVE_ID_OS_MIN 0x0901u
#define KQVM_NATIVE_ID_OS_MAX 0x0908u
int kqvm_native_dispatch_os(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_SYS
#define KQVM_NATIVE_ID_SYS_MIN 0x0410u
#define KQVM_NATIVE_ID_SYS_MAX 0x041Bu
int kqvm_native_dispatch_sys(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_SIGNAL
#define KQVM_NATIVE_ID_SIGNAL_MIN 0x1101u
#define KQVM_NATIVE_ID_SIGNAL_MAX 0x1105u
int kqvm_native_dispatch_signal(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_RTTI
#define KQVM_NATIVE_ID_RTTI_MIN 0x0C01u
#define KQVM_NATIVE_ID_RTTI_MAX 0x0C1Cu
int kqvm_native_dispatch_rtti(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_DYNLIB
/* `lang.dynlib` (src/native/dynlib_natives.c). */
#define KQVM_NATIVE_ID_DYNLIB_MIN 0x1201u
#define KQVM_NATIVE_ID_DYNLIB_MAX 0x120Bu
int kqvm_native_dispatch_dynlib(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_REFLECT
/* `lang.reflect` (src/native/reflect_natives.c). */
#define KQVM_NATIVE_ID_REFLECT_MIN 0x1501u
#define KQVM_NATIVE_ID_REFLECT_MAX 0x1512u
int kqvm_native_dispatch_reflect(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

/* `log`'s host: whether one takes the entries, and the hand-off of one */
#define KQVM_NATIVE_ID_LOG_MIN 0x1C01u
#define KQVM_NATIVE_ID_LOG_MAX 0x1C02u
int kqvm_native_dispatch_log(kqvm_cpu_t* cpu, uint32_t native_id);

/* `resources`'s host: whether one serves the package resources, and its three answers */
#define KQVM_NATIVE_ID_RESOURCE_MIN 0x1E01u
#define KQVM_NATIVE_ID_RESOURCE_MAX 0x1E04u
int kqvm_native_dispatch_resource(kqvm_cpu_t* cpu, uint32_t native_id);

/* `lang.vm`: what a program reads of the VM it runs in (src/native/vm_natives.c) */
#define KQVM_NATIVE_ID_VM_MIN 0x1F01u
#define KQVM_NATIVE_ID_VM_MAX 0x1F04u
int kqvm_native_dispatch_vm(kqvm_cpu_t* cpu, uint32_t native_id);

/* `metrics`: the counters, gauges and histograms of the process, and its health
 * (src/native/metrics_natives.c) */
#define KQVM_NATIVE_ID_METRICS_MIN 0x2001u
#define KQVM_NATIVE_ID_METRICS_MAX 0x200Au
int kqvm_native_dispatch_metrics(kqvm_cpu_t* cpu, uint32_t native_id);
/* For the natives that read a resource themselves (`datetime`'s tzdata.dat): whether a host is
 * attached, and up to `length` bytes of a file of a package from `offset` -- the count, -1
 * without a host or on an error. */
int kqvm_resource_host_is_attached(void);
int64_t kqvm_resource_host_read_range(const char* package, const char* rel, int64_t offset, void* buf, int64_t length);

#if KQVM_ENABLE_SERIALIZE
#define KQVM_NATIVE_ID_SERIALIZE_MIN 0x1600u
#define KQVM_NATIVE_ID_SERIALIZE_MAX 0x1610u
int kqvm_native_dispatch_serialize(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_FS
/* Covers all 26 `fs` ids (fs.kq: FS_EXISTS 0x0A01 .. FS_IS_PRIVATE 0x0A1E),
 * all wired -- this band also CONTAINS `fs.watch`'s own 4 ids (0x0A13-
 * 0x0A16, KQVM_ENABLE_FS_WATCH below): kqvm_native_dispatch_fs's own
 * switch (fs_natives.c) delegates those 4 cases to
 * kqvm_native_dispatch_fs_watch (fs_watch_natives.c) rather than
 * needing a second, narrower MIN/MAX range check in cpu.c's own
 * dispatch -- the two id bands are nested, not disjoint, so a second
 * top-level module-range entry would never be reached.
 */
#define KQVM_NATIVE_ID_FS_MIN 0x0A01u
#define KQVM_NATIVE_ID_FS_MAX 0x0A1Eu
int kqvm_native_dispatch_fs(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_FS_WATCH
/* fs.watch (4 ids, 0x0A13-0x0A16) -- dispatched from WITHIN
 * kqvm_native_dispatch_fs's own switch (fs_natives.c), not from cpu.c's
 * top-level module-range dispatch -- see the KQVM_ENABLE_FS comment
 * above for why. No MIN/MAX pair needed here for that reason.
 */
int kqvm_native_dispatch_fs_watch(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_PROCESS
#define KQVM_NATIVE_ID_PROCESS_MIN 0x1001u
#define KQVM_NATIVE_ID_PROCESS_MAX 0x1017u
int kqvm_native_dispatch_process(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_UNICODE
#define KQVM_NATIVE_ID_UNICODE_MIN 0x1B01u
#define KQVM_NATIVE_ID_UNICODE_MAX 0x1B0Eu
int kqvm_native_dispatch_unicode(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_TERM
#define KQVM_NATIVE_ID_TERM_MIN 0x1901u
#define KQVM_NATIVE_ID_TERM_MAX 0x1907u
int kqvm_native_dispatch_term(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_COMPRESS
#define KQVM_NATIVE_ID_COMPRESS_MIN 0x1401u
#define KQVM_NATIVE_ID_COMPRESS_MAX 0x140Cu
int kqvm_native_dispatch_compress(kqvm_cpu_t* cpu, uint32_t native_id);
/* The inflaters' table (0x1409-0x140C, inflate by pieces): its lock, and every
 * inflater left freed at exit. */
void kqvm_compress_module_init(void);
void kqvm_compress_module_destroy(void);
#endif

#if KQVM_ENABLE_GC
/* `lang.gc` (8 ids, 0x0D01-0x0D08) -- a thin facade over this VM's own
 * generational collector (gc.h): each native calls the matching
 * kqvm_gc_* function -- see gc_natives.c's own top-of-file comment.
 * Stateless (reads/writes
 * cpu->mem->gc directly), no module init/destroy needed.
 */
#define KQVM_NATIVE_ID_GC_MIN 0x0D01u
#define KQVM_NATIVE_ID_GC_MAX 0x0D09u
int kqvm_native_dispatch_gc(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_TZ
/* `datetime`/`tz` (4 ids, 0x1801-0x1804: tz_load, tz_offset_at,
 * tz_data_status, tz_local_name) -- named-timezone support (TZif parsing:
 * the system's tzdata, or the shipped tzdata.dat where there is none,
 * include/kqvm/tz_data.h). Stateless
 * per-call design (each call opens/parses the zone file fresh), no
 * module init/destroy needed.
 */
#define KQVM_NATIVE_ID_TZ_MIN 0x1801u
#define KQVM_NATIVE_ID_TZ_MAX 0x1804u
int kqvm_native_dispatch_tz(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_REGEX
/* `regex` (8 ids, 0x1301-0x1308, Tier 2) --
 * pattern compilation and matching over PCRE2. Holds a process-global,
 * mutex-protected table of compiled patterns keyed by an int64 handle,
 * the same shape as `hash`'s own streaming-state table; hence the
 * module init/destroy pair, unlike the stateless Tier 1 modules above.
 *
 * A compiled pattern is IMMUTABLE once built, so the table's mutex only
 * guards insertion/removal -- matching reads a slot concurrently from
 * any actor's worker thread without locking, and PCRE2's own match data
 * is allocated per call rather than shared.
 */
#define KQVM_NATIVE_ID_REGEX_MIN 0x1301u
#define KQVM_NATIVE_ID_REGEX_MAX 0x1308u
int kqvm_native_dispatch_regex(kqvm_cpu_t* cpu, uint32_t native_id);
void kqvm_regex_module_init(void);
void kqvm_regex_module_destroy(void);
#endif

#if !KQVM_ENABLE_CRYPTO && KQVM_ENABLE_CRYPTO_LITE
/* KQVM_ENABLE_CRYPTO_LITE (crypto_lite_natives.c): whether it answers `native_id`, and its
 * dispatch. */
int kqvm_native_crypto_lite_known(uint32_t native_id);
int kqvm_native_dispatch_crypto_lite(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_CRYPTO
/* `crypto` core (12 ids, 0x0F01-0x0F0C, Tier 2) --
 * SHA-2/SHA-3/BLAKE3/SHA-1 digests, HMAC, CSPRNG, constant-time compare.
 * OpenSSL 3.x for everything except BLAKE3, which OpenSSL does not have at
 * all and which comes from the vendored portable reference implementation
 * (third_party/blake3).
 *
 * Holds a process-global, mutex-protected table of streaming hasher states
 * (CRYPTO_HASH_INIT/UPDATE/FINISH), hence the init/destroy pair. Unlike the
 * regex table, a slot's state is MUTATED by update, so the mutex covers the
 * whole call rather than just the table's shape.
 */
#define KQVM_NATIVE_ID_CRYPTO_MIN 0x0F01u
#define KQVM_NATIVE_ID_CRYPTO_MAX 0x0F0Du
int kqvm_native_dispatch_crypto(kqvm_cpu_t* cpu, uint32_t native_id);
void kqvm_crypto_module_init(void);
void kqvm_crypto_module_destroy(void);
/* Random bytes for the `crypto` natives: OpenSSL's generator, or under `kqvm --deterministic`
 * the run's seed (determinism.h). 1 on success, as RAND_bytes. */
int kqvm_crypto_rand_bytes(uint8_t* out, size_t n);
/* Under `kqvm --deterministic`: OpenSSL's generators drawn from the run's seed (crypto_natives.c).
 * 0 when OpenSSL refuses. */
int kqvm_crypto_deterministic_install(void);

/* `crypto.kdf` (0x0F20-0x0F23), `crypto.cipher` (0x0F30-0x0F31) and
 * `crypto.sign` (0x0F40-0x0F46) -- the three modules layered on the core
 * one, all OpenSSL, all STATELESS (no handle table, hence no init/destroy
 * of their own). One dispatch range covers the three id blocks and the
 * switch rejects the gaps between them.
 */
#define KQVM_NATIVE_ID_CRYPTO_ADV_MIN 0x0F20u
#define KQVM_NATIVE_ID_CRYPTO_ADV_MAX 0x0F46u
int kqvm_native_dispatch_crypto_adv(kqvm_cpu_t* cpu, uint32_t native_id);

/* `crypto.pkey` (0x0F50-0x0F58) and `crypto.x509` (0x0F60-0x0F63) --
 * asymmetric keys carried as DER and certificate introspection. Stateless
 * like the rest of crypto; one dispatch range over both id blocks.
 */
#define KQVM_NATIVE_ID_CRYPTO_PKEY_MIN 0x0F50u
#define KQVM_NATIVE_ID_CRYPTO_PKEY_MAX 0x0F6Au
int kqvm_native_dispatch_crypto_pkey(kqvm_cpu_t* cpu, uint32_t native_id);

/* The `key=value` certificate description `crypto.x509.parse` returns, over
 * DER or PEM input. `net.tls`'s TLS_GET_PEER_CERT wants the same eight lines
 * minus the trailing `version`/`is_ca` pair, so it calls this with
 * `include_version` clear rather than growing a second formatter that could
 * drift. Returns the length written, or 0 (and an empty `out`) if the input
 * would not parse or the result did not fit. */
size_t kqvm_crypto_x509_describe(const uint8_t* der, uint32_t der_len, char* out,
                                 size_t out_cap, int include_version);
#endif

#if KQVM_ENABLE_NET
/* `net.socket` (17 ids: 0x0E01 plus 0x0E10-0x0E1F, Tier 2)
 * -- TCP and UDP over BSD sockets, DNS resolution, and the small
 * per-socket state the Koloq API reads back separately (whether the last
 * receive failed rather than hit EOF, and the sender of the last datagram).
 *
 * Holds a process-global, mutex-protected handle table, hence the
 * init/destroy pair -- destroy also closes every socket still open.
 *
 * Eight go through kqvm_cpu_blocking_start (accept, connect, send, recv,
 * peek, sendto, recvfrom, resolve): they wait for an
 * unbounded, externally-controlled time, and an actor parked in one of
 * them would stall every other actor queued on the same worker thread.
 * The ids are NOT contiguous, so the dispatch range covers 0x0E01-0x0E2A
 * and the switch rejects the gap.
 */
#define KQVM_NATIVE_ID_NET_MIN 0x0E01u
#define KQVM_NATIVE_ID_NET_MAX 0x0E2Au
int kqvm_native_dispatch_net(kqvm_cpu_t* cpu, uint32_t native_id);
void kqvm_net_module_init(void);
void kqvm_net_module_destroy(void);

/* The two entry points `net.tls` reaches through, because TLS_WRAP_SOCKET is
 * handed net.socket's OWN opaque handle rather than a descriptor -- the one
 * deliberate cross-module dependency between natives, and the same one the
 * reference takes. `kqvm_net_socket_fd` reads the live socket
 * (PAL_SOCKET_INVALID if the handle is unknown or already closed) -- a
 * pal_socket_t, which is a pointer-sized SOCKET on Windows and
 * would be truncated by an `int`; `kqvm_net_socket_drop` empties a slot whose
 * socket the TLS layer has itself closed, so this module does not close it a
 * second time onto whatever descriptor the process reuses next. */
pal_socket_t kqvm_net_socket_fd(int64_t handle);
void kqvm_net_socket_drop(int64_t handle);
/* Whether the socket is non-blocking now (set_blocking(false)): its TLS session's calls then run
 * in the actor's thread and do not wait. */
int kqvm_net_socket_nonblocking(int64_t handle);
/* The socket's time limit for a call that waits (set_timeout), in milliseconds; 0: none. */
int64_t kqvm_net_socket_timeout_ms(int64_t handle);
/* A TLS session owns its socket (gc.h, finalisers): one owner more, one fewer (the socket closed at the last). */
void kqvm_net_socket_retain(int64_t handle);
void kqvm_net_socket_release(int64_t handle);
#endif

#if KQVM_ENABLE_NET
/* `net.link` (21 ids, 0x1D01-0x1D15): the links to other nodes a node holds (link.h), given
 * their two connections by `adopt` and `adopt_local`; the actors of the node bound to their
 * identities (`bind`), and references to actors by theirs (`remote`). Only in a node (`kqvm --host
 * --node`, or a program that made itself a participant, `participate`), and in the natives that
 * touch the whole process (native_mask.h). */
#define KQVM_NATIVE_ID_LINK_MIN 0x1D01u
#define KQVM_NATIVE_ID_LINK_MAX 0x1D15u
int kqvm_native_dispatch_link(kqvm_cpu_t* cpu, uint32_t native_id);
#endif

#if KQVM_ENABLE_NET && KQVM_ENABLE_NET_TLS && KQVM_ENABLE_CRYPTO
/* `net.tls` (27 ids, 0x1A01-0x1A1B, Tier 2) -- TLS 1.2
 * and 1.3 contexts, socket wrapping, handshake, encrypted I/O, peer
 * certificate introspection. Built directly on OpenSSL (libssl and
 * libcrypto).
 *
 * Two process-global mutex-protected handle tables (contexts and sessions),
 * hence the init/destroy pair -- destroy tears down every session and
 * context still live. It does NOT close the underlying sockets: those belong
 * to net.socket's table, which closes its own at shutdown.
 *
 * Four of them go through kqvm_cpu_blocking_start (handshake, send,
 * recv, shutdown) for the same reason as net.socket's seven: they wait on
 * the peer for an unbounded time and would otherwise stall every actor
 * queued behind them on the worker thread. Over a non-blocking socket they
 * run in the actor's thread instead and do not wait.
 */
#define KQVM_NATIVE_ID_TLS_MIN 0x1A01u
#define KQVM_NATIVE_ID_TLS_MAX 0x1A1Bu
int kqvm_native_dispatch_tls(kqvm_cpu_t* cpu, uint32_t native_id);
void kqvm_tls_module_init(void);
void kqvm_tls_module_destroy(void);
/* A handshaken session taken out of the table for a link (net.link): its SSL and its socket; 0
 * when the handle names no live handshaken session. */
int kqvm_tls_session_take(int64_t handle, void** out_ssl, pal_socket_t* out_fd);
#endif

#if KQVM_ENABLE_FFI
/* `lang.ffi` (15 ids, 0x1701-0x170F, Tier 2) -- load a native
 * shared library, resolve a symbol, call it with marshalled arguments.
 * dlopen/dlsym to load and resolve, plus libffi to build the call for
 * any C signature.
 *
 * Holds a process-global, mutex-protected library handle table, hence the
 * init/destroy pair -- destroy dlcloses everything still open.
 *
 * The id range is contiguous except 0x1707, retired when struct/array
 * marshalling landed; the dispatch switch rejects it like any other gap.
 */
#define KQVM_NATIVE_ID_FFI_MIN 0x1701u
#define KQVM_NATIVE_ID_FFI_MAX 0x170Fu
int kqvm_native_dispatch_ffi(kqvm_cpu_t* cpu, uint32_t native_id);
void kqvm_ffi_module_init(void);
void kqvm_ffi_module_destroy(void);
#endif

/* StringBuilder.append (0x0710) with its arguments as values, the builder's byte array and the
 * string: the VM's direct path (text_natives.c). 1 when appended, 0 on a fault. */
#if KQVM_ENABLE_TEXT
int kqvm_text_buf_append_values(struct kqvm_cpu* cpu, kqvm_val_t buf_v, kqvm_val_t s);
#endif

/* The capture stress (kqvm_capstress, Actor Mesh 19.7 rule 1): `actor`'s state captured, dropped
 * and made again from its image, in place -- the actor at rest, its worker's; its mailbox, timers
 * and id kept. 1 done; 0 when the image cannot hold the state (`why`), nothing changed; -1 when
 * it failed after the state was dropped (`why`). */
struct kqvm_actor;
int kqvm_image_roundtrip_actor(struct kqvm_actor* actor, char* why, size_t why_size);
/* The same for an actor parked on a call wait, held by its worker: its state and its frames written
 * as an image in progress, dropped, and made again from it in place; it still waits for its own
 * reply, and goes on past its wait when that comes. 1 made again, 0 not captured (`why`), -1
 * captured but not made again (`why`). */
int kqvm_image_roundtrip_waiting(struct kqvm_actor* actor, char* why, size_t why_size);

/* `actor`'s state made again from the image `bundle` (len bytes) over its fresh instance, in its
 * own heap -- the actor at rest, its worker's; its mailbox, timers and id kept. 1 done; 0 with
 * `why` when it could not, the instance then partly filled. */
int kqvm_image_restore_actor(struct kqvm_actor* actor, const uint8_t* bundle, size_t len, char* why, size_t why_size);

/* The values of a link's frame (Actor Mesh A.9): `n` values written as an image writes them --
 * the records they reach (a count, then each record), then each value's shape and value -- into
 * `*out` (pal_alloc, the caller frees it); 0 with `why` when a value has no writing. Nothing is
 * allocated in `cpu`'s heap. */
int kqvm_frame_values_write(struct kqvm_cpu* cpu, const kqvm_val_t* vals, uint32_t n, uint8_t** out, size_t* out_len,
                           char* why, size_t why_size);
/* The `n` values of `bytes`, come by the link `link` (0: none), made again in `cpu`'s heap, into
 * `vals` -- an actor reference made the actor bound to its identity here, or a proxy that goes
 * by `link` (remote.h), each of the type `declared` gives it when its bytes name none (a tuple, an
 * array of a fixed size; NULL: none declared); 0 with `why` (the values none) when they cannot be read: a record whose
 * hash is not its bytes', a type this program has not, bytes left after the values, the heap
 * exhausted. Called with the collections suspended
 * (`cpu->gc_suspended` raised): the values are held by nothing until the caller stores them. */
int kqvm_frame_values_read(struct kqvm_cpu* cpu, uint64_t link, const uint8_t* bytes, size_t len, uint32_t n,
                          const kqvm_type_id_t* declared, kqvm_val_t* vals,
                          char* why, size_t why_size);

/* The actor `id` named in its process, `local:<process>:<id>` (image.md 4), into `out`: its length, 0
 * when `cap` is too small. */
int kqvm_actor_local_name(uint64_t id, char* out, size_t cap);

/* A long native's test of its message's deadline (Actor Mesh 7.4 rule 5 bis), every few thousand steps
 * of its loop: 1 when the message ran past the longest its class lets it run -- the native then
 * returns 0 at once, the actor faulted as the watchdog faults it (cpu.deadline_exceeded); 0
 * otherwise, at the cost of one byte read. */
int kqvm_native_past_deadline(kqvm_cpu_t* cpu);

#endif /* KQVM_NATIVE_H */
