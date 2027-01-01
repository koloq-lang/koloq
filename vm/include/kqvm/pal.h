/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_PAL_H
#define KQVM_PAL_H

/* Platform Abstraction Layer interface. Every platform-specific operation
 * the interpreter/runtime needs is declared here: pal_posix.c and
 * pal_win32.c implement it.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h> /* FILE, for pal_fopen and pal_fs_mkstemp */

/* ---- Memory management --------------------------------------------------
 */
void* pal_alloc(size_t size);
/* Zero-filled allocation whose pages are only materialized when first
 * touched (calloc on POSIX): the VM's heap+stack arena is allocated this
 * way so a `--heap-size 1G` run does not spend ~1 s memset'ing a gigabyte
 * it will mostly never use (such a memset would be the whole run time of
 * a short program). */
void* pal_alloc_zeroed(size_t size);
void* pal_alloc_aligned(size_t size, size_t alignment);
void  pal_free(void* ptr);
/* Releases a block from pal_alloc_aligned, and only such a block.
 * POSIX frees both kinds with free(), but Win32's _aligned_malloc memory must
 * go to _aligned_free -- handing it to free() corrupts the heap. */
void  pal_free_aligned(void* ptr);

/* The VM's arena -- a program's globals, heap and stack, or an actor's heap
 * and stack: RESERVED address space whose pages are COMMITTED as the arena
 * grows. memory.c commits the stack and the globals up front, and
 * the heap one chunk at a time as its high-water mark rises.
 *
 * POSIX: pal_mem_reserve is an anonymous mmap -- lazily zeroed, and the
 * system over-commits, so untouched pages cost nothing -- and pal_mem_commit
 * has nothing to do. Windows has no over-commit: committed memory is charged
 * against RAM + page file at once. With the whole arena committed up front,
 * every actor's `--heap-size 256M` was charged in full, and 200 actors
 * needed 51 GB of commit on a 19 GB machine (ACTOR_SPAWN failed where macOS
 * ran). There pal_mem_reserve is VirtualAlloc(MEM_RESERVE) and pal_mem_commit
 * commits a range -- zero-filled, materialized on first touch. A page that was
 * never committed faults on access: loud, never silently wrong. */
void* pal_mem_reserve(size_t size);
/* Commits [base + offset, base + offset + size). 1, or 0 when the system is
 * out of commit (Windows). Committing an already committed range is a no-op. */
int   pal_mem_commit(void* base, size_t offset, size_t size);
/* Releases an arena from pal_mem_reserve (`size` as reserved). NULL is a no-op. */
void  pal_mem_release(void* base, size_t size);
/* Gives back to the system the whole pages inside [base + offset,
 * base + offset + size) of a committed range of an arena: they read as zero
 * afterwards, and cost nothing until written again. The bytes of the range
 * outside those pages are left as they are. Returns the bytes given back.
 * Without it, a heap's free blocks and the tail a compaction empties keep
 * their touched pages resident (memory.c, compact.c). */
size_t pal_mem_discard(void* base, size_t offset, size_t size);
/* Seals [base + offset, base + offset + size) of a committed range read-only (`writable` 0), or
 * opens it for writing again (1): whole pages, `offset` and `size` multiples of
 * pal_mem_page_size(). 1, or 0 when the system refuses. A write to a sealed page faults. */
int   pal_mem_protect(void* base, size_t offset, size_t size, int writable);
/* Names a sealed range in the fault it causes: a write into [start, start + size) makes the process
 * write `message` (and the address) on its standard error and end with exit code 70, where it
 * would have died of a bare SIGSEGV or SIGBUS (an access violation under Windows). Any other
 * fault goes on to the handler that was there before (a sanitizer's, or the default). One range
 * per process; 1, or 0 when the system refuses the handler. */
int   pal_mem_guard_region(const void* start, size_t size, const char* message);
/* The system's page size: the unit pal_mem_protect works in. */
size_t pal_mem_page_size(void);

/* ---- High-resolution time ------------------------------------------------
 */
uint64_t pal_time_monotonic_ns(void);
uint64_t pal_time_wall_ms(void);
void     pal_sleep_ms(uint32_t ms);

/* Wall-clock nanoseconds since the Unix epoch -- `time` module's own
 * `sys_time` needs nanosecond resolution, unlike pal_time_wall_ms
 * above (millisecond, used elsewhere for coarser timestamps).
 */
uint64_t pal_time_wall_ns(void);

/* Local UTC offset in nanoseconds, positive east of UTC, DST-aware --
 * `time` module's own `sys_utc_offset`.
 */
int64_t pal_time_utc_offset_ns(void);

/* ---- OS signals (`os.signal` module) ---------------------------------
 * Every raw platform primitive `signal`'s own delivery mechanism needs,
 * kept entirely behind PAL so the async-signal-safety-critical bits (the
 * actual signal handler) never appear in engine code at all: a REAL OS
 * signal handler can only safely do a fixed, tiny set of operations (no
 * locks, no heap, no calling back into the interpreter) -- PAL owns that
 * handler internally and hands the engine a self-pipe to read from in
 * ordinary thread context instead. At most ONE self-pipe exists per
 * process (this codebase has exactly one `os.signal` module instance), so
 * these are process-global, not parameterized by a handle.
 */

/* Opens the self-pipe. Call once, before any pal_signal_install. Returns
 * 0/1.
 */
int pal_signal_pipe_open(void);

/* Blocks until a signal this module installed actually fires (writing
 * the host's own OS signal number into `*out_os_signum`, returns 1) or
 * the pipe is closed by pal_signal_pipe_close (returns 0) -- retries
 * internally on EINTR.
 */
int pal_signal_pipe_read(uint8_t* out_os_signum);

/* Closes the WRITE end only -- unblocks a pal_signal_pipe_read call
 * already in progress (a `read()` on a pipe whose last writer just
 * closed returns 0, EOF) without touching the read end's own fd
 * variable, which that in-progress call is still using. Call this
 * FIRST, then join whatever thread was calling pal_signal_pipe_read,
 * THEN call pal_signal_pipe_close (below) -- calling that first instead
 * races the reader thread's own read() against this thread's close()
 * on the SAME read-fd variable, a genuine data race even though the
 * underlying fds themselves would probably still behave correctly (TSan
 * does not consider "probably fine" -- and rightly so, since this exact
 * ordering is what makes it always safe, not just usually).
 */
void pal_signal_pipe_shutdown_write(void);

/* Closes the read end. Call ONLY after the thread that was calling
 * pal_signal_pipe_read has already been joined (see
 * pal_signal_pipe_shutdown_write's own doc comment for why the ordering
 * matters).
 */
void pal_signal_pipe_close(void);

/* Maps a Koloq `Signal` enum value (os/signal/signal.kq's own stable numbering --
 * SIGHUP=1, SIGINT=2, ...)
 * to this HOST's own real OS signal number, via the host's OWN named
 * <signal.h> constants -- never assumed to equal `koloq_signal_value`
 * numerically, even though the two happen to agree on POSIX (portability:
 * another host may number them differently). Returns -1 if this
 * platform doesn't define that signal at all.
 */
int pal_signal_os_number(int32_t koloq_signal_value);

/* Installs PAL's OWN internal dispatch handler (writes `os_signum` to the
 * self-pipe -- the only thing this module's real signal handler ever
 * does) for `os_signum`. The self-pipe must already be open. Returns 0/1.
 */
int pal_signal_install(int os_signum);

/* Same, unless `os_signum` is ignored now (an ignored SIGINT is the shell's
 * choice for a background job: kept). Returns 1 when installed. Windows: 0,
 * never installed (the case it serves -- flushing a program redirected to
 * a file before SIGINT/SIGTERM ends it -- is handled on POSIX only). */
int pal_signal_install_unless_ignored(int os_signum);

/* Restores `os_signum`'s default OS disposition (undoes install/ignore). */
int pal_signal_restore_default(int os_signum);

/* Sets `os_signum` to be ignored at the OS level (no handler at all). */
int pal_signal_set_ignore(int os_signum);

/* Sends `os_signum` to the current process (POSIX raise(3)/equivalent). */
int pal_signal_raise_self(int os_signum);

/* ---- Platform identity -----------------------------------------------
 */
/* Canonical platform name ("linux"/"darwin"/"windows") -- `os` module's
 * own `os_platform`. A static string, never freed by the
 * caller.
 */
const char* pal_platform_name(void);

/* ---- System metrics / identity (`sys` module) ---------------------
 * Every function below returns -1 (numbers) or writes 0 bytes (strings)
 * when the value genuinely can't be determined on this platform --
 * the "natives never raise; an unavailable value is -1/''" convention
 * every native module follows (the pure-Koloq `sys` module turns
 * that into a real `SysException`, not this layer).
 */
int32_t pal_sys_cpu_count(void);
int64_t pal_sys_total_memory(void);
int64_t pal_sys_available_memory(void);
int64_t pal_sys_page_size(void);

/* Filesystem usage (bytes) for the filesystem holding `path`. Returns 1
 * and fills all three outputs on success, 0 (outputs untouched) if
 * `path` can't be statted.
 */
int pal_sys_disk_usage(const char* path, int64_t* out_total, int64_t* out_free, int64_t* out_used);

/* Each writes into `buf` (caller-owned, `buf_cap` bytes) and returns the
 * byte count written (0 if unavailable) -- never NUL-terminates on its
 * own (the caller already knows the length), matching every other raw-
 * bytes PAL/native convention in this codebase.
 */
size_t pal_sys_user_name(char* buf, size_t buf_cap);
size_t pal_sys_home_dir(char* buf, size_t buf_cap);
size_t pal_sys_hostname(char* buf, size_t buf_cap);
/* The key Windows names the system's time zone by (`Romance Standard Time`), UTF-8; 0 on a
 * system that names it otherwise (POSIX: `TZ`, /etc/localtime, which `datetime` reads). */
size_t pal_tz_windows_key(char* buf, size_t buf_cap);

int64_t pal_sys_user_id(void);
int64_t pal_sys_process_id(void);

/* The machine's load and network counters. Unlike the functions above, each
 * says why it failed: it returns 1 on success, 0 with a NUL-terminated message
 * in `err` (`err_cap` bytes, the system's own reason where there is one), and
 * the `sys` natives raise that message as a `SysException`. */

/* The load average over 1, 5 and 15 minutes into out[0..2]. Linux reads
 * /proc/loadavg, macOS getloadavg(); Windows has no load average and fails. */
int pal_sys_load_average(double out[3], char* err, size_t err_cap);

/* The CPU time spent since boot, summed over every CPU, in milliseconds:
 * out[0] user (nice included), out[1] system (interrupts included), out[2]
 * idle (I/O wait included). */
int pal_sys_cpu_times(int64_t out[3], char* err, size_t err_cap);

/* One network interface's counters, cumulated since boot or since the
 * interface came up. `name` is UTF-8, NUL-terminated. */
typedef struct pal_net_counters {
    char name[256];
    int loopback;
    int64_t bytes_received;
    int64_t bytes_sent;
    int64_t packets_received;
    int64_t packets_sent;
} pal_net_counters_t;

/* Every interface in one reading: *out is an array of *out_count rows that the
 * caller frees with pal_free (NULL when there is none). Linux reads
 * /proc/net/dev, macOS sysctl NET_RT_IFLIST2 (64-bit counters), Windows
 * GetIfTable2 (filter interfaces left out). */
int pal_sys_net_counters(pal_net_counters_t** out, uint32_t* out_count, char* err, size_t err_cap);

/* ---- Console & I/O --------------------------------------------------------
 */
/* Puts stdin/stdout/stderr in the mode the VM expects: bytes in, bytes out,
 * nothing rewritten. Call once, first thing in main(). A no-op on POSIX,
 * where that is already how stdio behaves. On Windows the CRT opens them in
 * TEXT mode, which writes every 0x0A as 0x0D 0x0A, drops 0x0D on read and
 * stops reading at 0x1A -- corrupting any binary a program writes to a
 * redirected stdout, and making the same .kqx emit different bytes per OS.
 * So: binary mode, with no newline translation, the same bytes on
 * every OS. */
void pal_console_init(void);

/* Puts the process in the state the VM expects. Call once, first thing in
 * main(), with pal_console_init. POSIX: SIGPIPE ignored, as CPython does at
 * startup -- a write to a closed socket or pipe then fails with EPIPE, which
 * the natives raise as an exception, where the default action killed the VM
 * with its stdout unflushed. Linux: transparent huge pages refused
 * for the process (PR_SET_THP_DISABLE) -- glibc's malloc served each thread's
 * arena in 2 MB pages, 14 MB of an empty program's 20 MB resident. Both are
 * undone in a child process before it runs (pal_process_spawn), as CPython's
 * subprocess does for SIGPIPE. A no-op on Windows. */
void pal_runtime_init(void);

/* The program's arguments in UTF-8, the encoding of every VM string: `argv`
 * itself on POSIX. On Windows the CRT hands main() its arguments in the ANSI
 * code page -- "—" arrives as one byte 0x97, "é" as 0xE9, which the VM then
 * misreads as UTF-8 -- so the command line is read again as UTF-16
 * (GetCommandLineW, CommandLineToArgvW) and converted; `*argc` follows. Never
 * fails: on any error it returns `argv` unchanged. Call first thing in main()
 * (before anything reads argv). */
char** pal_main_args(int* argc, char** argv);

void pal_print(const char* str);
void pal_print_err(const char* str);

/* Length-aware, NOT NUL-terminator-dependent stdout/stderr writes (the
 * `io` native module -- `io.print`/`println`/`eprint`/`eprintln`): a Koloq
 * STRING's own raw bytes are never NUL-terminated and may legitimately
 * contain an embedded NUL, so `pal_print`/`pal_print_err` above (`fputs`,
 * which stops at the first NUL) are the wrong primitive for a native to
 * write a Koloq string's own content through -- these two use `fwrite`
 * instead, writing exactly `len` bytes regardless of content.
 */
void pal_write_stdout(const uint8_t* data, size_t len);
void pal_write_stderr(const uint8_t* data, size_t len);

/* Flushes the stdout stream (`io.flush`). stderr is unbuffered by PAL
 * convention already (matches every existing `pal_print_err` call site,
 * none of which ever needed a separate flush) -- no stderr counterpart.
 */
void pal_flush_stdout(void);
/* The end of a run that would exit with `code`: standard output flushed. When a write of the
 * output was refused for want of room (ENOSPC, EDQUOT, EFBIG), says so on standard error and
 * gives 1 in place of 0; else `code`. */
int pal_console_close(int code);

/* A buffered write nobody is left to hear about failed with the errno `err` (a file never
 * closed): pal_console_close counts it as a refused write of the output, under the same
 * causes. */
void pal_output_lost(int err);

/* Reads an entire file into a newly pal_alloc'd buffer (caller frees it
 * with pal_free). Returns 1 on success (out_data and out_size are set),
 * 0 on failure (open/read error; both out-params left untouched). This is
 * VM-loader infrastructure (reading a .kqx off disk to run it), not the
 * `fs`/`io` native catalog -- those are gated behind
 * KQVM_ENABLE_FS/KQVM_ENABLE_IO.
 */
int pal_read_file(const char* path, uint8_t** out_data, size_t* out_size);

/* 1 if `path` names an existing filesystem entry (file or directory), 0
 * otherwise -- what the dynamic-library search
 * (kqvm_dynlib_find, dynlib.c) probes each candidate
 * `.kqd` path with. Loader infrastructure, like pal_read_file.
 */
int pal_path_exists(const char* path);

/* 1 if `path` is absolute for this platform (a leading '/' on POSIX) --
 * used by the same search.
 */
int pal_path_is_absolute(const char* path);

/* `rel` resolved against the directory `dir`, as os.path.join(dir, rel) does,
 * into `out` (1, or 0 when it does not fit). POSIX: `rel` when absolute, else
 * dir + "/" + rel. Windows (ntpath.join): `rel` when absolute; a ROOTED `rel`
 * ("\x", "/x": no drive) keeps `dir`'s drive or UNC share -- the case a plain
 * concatenation gets wrong ("C:\cwd\/x"); a `rel` with its own drive wins;
 * otherwise dir + "\" + rel, without doubling a separator `dir` ends with. */
int pal_path_join(const char* dir, const char* rel, char* out, size_t cap);

/* The part of `path` after its last separator (`/`, and `\` too on Windows),
 * or `path` itself when it has none -- a pointer INTO `path`. */
const char* pal_path_basename(const char* path);

/* The current working directory, UTF-8 and NUL-terminated, into `buf`. 1 on
 * success, 0 when it does not fit or cannot be read. */
int pal_cwd(char* buf, size_t cap);

/* ---- Environment variables ---------------------------------------------------
 * For `os`. Names and values are UTF-8, as everywhere in the VM. On
 * POSIX these are getenv/setenv/environ. On Windows the narrow CRT environment
 * is in the ANSI code page (a value holding C:\Users\Jérôme would come back
 * mangled) and setenv/environ do not exist at all, so the Win32 PAL goes
 * through the wide (UTF-16) environment -- which also keeps the narrow one
 * that the VM's other getenv calls read, and the OS block that a child
 * process inherits, up to date.
 */
/* A malloc'd copy of `name`'s value (free it with pal_free), or NULL when the
 * variable is not set. */
char* pal_env_get(const char* name);

/* Sets `name` to `value`, replacing any previous value. 1 on success, 0
 * otherwise. ONE platform difference, inherent to Windows: there an EMPTY
 * value removes the variable, where POSIX keeps it set to "". */
int pal_env_set(const char* name, const char* value);

/* Removes `name` from the environment (unsetenv). 1 on success, including
 * when it was not set. */
int pal_env_unset(const char* name);

/* The running executable's path, absolute, with every symbolic link resolved, in
 * UTF-8 (free it with pal_free), or NULL when the system does not say. Read from
 * the system (_NSGetExecutablePath, /proc/self/exe, GetModuleFileNameW), never
 * from argv[0], which names the link or the PATH entry the process was started by. */
char* pal_exe_path(void);

/* Calls `fn` once per variable NAME (not NUL-terminated: `len` bytes), in the
 * platform's own order. Windows' hidden per-drive entries ("=C:") are
 * skipped: they are not variables a program set. */
void pal_env_for_each_name(void (*fn)(const char* name, size_t len, void* ctx), void* ctx);

/* ---- File metadata and directory listing -------------------------------------
 * For `fs.watch` and `fs`. POSIX: stat/lstat and
 * opendir/readdir. Windows: the W APIs (UTF-8 paths converted), FILETIME
 * converted to the Unix epoch, and a reparse point counted as a symlink only
 * when its tag is IO_REPARSE_TAG_SYMLINK -- a junction is not
 * one.
 */
enum {
    PAL_FILE_TYPE_FILE = 0,
    PAL_FILE_TYPE_DIRECTORY = 1,
    PAL_FILE_TYPE_SYMLINK = 2,
    PAL_FILE_TYPE_OTHER = 3
};

typedef struct {
    int type;          /* PAL_FILE_TYPE_* */
    int64_t size;      /* bytes */
    int64_t mtime_ns;  /* last modification, nanoseconds since the Unix epoch */
} pal_file_info_t;

/* Fills `out` for `path`. With `follow_symlinks` the link's target is
 * described (stat), without it the link itself (lstat). 1 on success, 0 when
 * the path cannot be examined (`out` untouched). */
int pal_file_info(const char* path, int follow_symlinks, pal_file_info_t* out);

/* An open directory listing. Entry names are UTF-8; "." and ".." are never
 * returned. */
typedef struct pal_dir pal_dir_t;
pal_dir_t* pal_dir_open(const char* path);   /* NULL if it cannot be listed */
const char* pal_dir_next(pal_dir_t* dir);     /* NULL at the end; valid until the next call */
void pal_dir_close(pal_dir_t* dir);           /* NULL is ignored */

/* ---- Filesystem operations ---------------------------------------------------------
 * For `fs` and `io.file`. UTF-8 paths everywhere (the W APIs on
 * Windows). Each keeps the platform's own semantics, including where
 * a call behaves differently on Windows. 1 on success, 0 on failure, unless
 * stated otherwise.
 */
/* fopen with a UTF-8 path (_wfopen on Windows, where fopen reads the path in
 * the ANSI code page). */
FILE* pal_fopen(const char* path, const char* mode);

/* `path` opened for reading and writing, created when it does not exist, never truncated:
 * open(O_RDWR | O_CREAT, 0666) then a binary stream "r+b"; on Windows CreateFileW with
 * GENERIC_READ | GENERIC_WRITE and OPEN_ALWAYS. NULL with errno set on failure. */
FILE* pal_fopen_read_write(const char* path);

/* os.mkdir, or os.makedirs(exist_ok=True) when `parents`. */
int pal_fs_mkdir(const char* path, int parents);

/* pal_fs_mkdir with the permissions `mode` (masked by the umask) given to every
 * directory it creates, the parents included -- a private directory (0700) is
 * private all the way down. True when `path` is a directory at the end. Windows
 * ignores `mode`: a user's profile directories are private already. */
int pal_fs_mkdir_mode(const char* path, int parents, int mode);

/* os.replace: rename, replacing `dst` if it exists -- atomically on POSIX
 * (rename), with MOVEFILE_REPLACE_EXISTING on Windows. */
/* shutil.copymode: give `dst` the permission bits of `src` (POSIX: mode & 07777;
 * Windows: the read-only attribute). 1 on success. */
int pal_fs_copy_mode(const char* src, const char* dst);
int pal_fs_replace(const char* src, const char* dst);
/* 1 when `path` is a regular file (symlinks followed) the current user may
 * execute -- shutil.which's test: access(X_OK) under POSIX; under Windows, which
 * has no execute bit, an extension listed in PATHEXT. */
int pal_fs_is_executable(const char* path);
/* The permission bits of `path` (st_mode & 07777, symbolic links followed), -1 when it
 * cannot be read; and chmod. Windows has no such bits: the read-only attribute, read as
 * 0444 or 0666 (plus 0111 for a directory), set from the owner's write bit (0200). */
int pal_fs_mode(const char* path);
int pal_fs_set_mode(const char* path, int mode);
/* 1 when `path` (symbolic links followed) is for the current user alone, 0 when it is
 * not, -1 when it cannot be read. POSIX: owned by the effective user and mode & 077 is 0
 * (macOS extended ACLs are not read). Windows: owned by the user, SYSTEM or the
 * Administrators group, and every ACE that allows access names one of them, CREATOR OWNER
 * or OWNER RIGHTS (inherit-only ACEs included); a NULL DACL is not private. Another user's
 * private file cannot be read: -1. */
int pal_fs_is_private(const char* path);

/* os.rmdir (empty directory), or shutil.rmtree when `recursive` -- which
 * removes a symbolic link or a Windows junction met inside the tree as a
 * LINK, never descending into what it points to. */
int pal_fs_rmdir(const char* path, int recursive);

/* os.remove: a file, or a symbolic link to a file. */
int pal_fs_remove(const char* path);

/* os.rename. POSIX replaces an existing `dst`; on Windows os.rename -- and
 * therefore this -- fails instead. */
int pal_fs_rename(const char* src, const char* dst);

int pal_fs_chdir(const char* path);

/* os.symlink(target, link). On Windows the link is created as a DIRECTORY
 * link when `target` names an existing directory (os.symlink would need
 * target_is_directory=True, without which the link cannot be followed), and
 * unprivileged creation is requested (Developer Mode); otherwise it needs
 * the symbolic-link privilege. */
int pal_fs_symlink(const char* target, const char* link);

/* os.readlink: the link's own target text, NUL-terminated, into `buf`. */
int pal_fs_readlink(const char* link, char* buf, size_t cap);

/* The platform's temporary directory once TMPDIR / TEMP / TMP are unset:
 * "/tmp", or GetTempPathW on Windows (without its trailing separator). */
int pal_fs_default_temp_dir(char* buf, size_t cap);

/* tempfile.mkstemp / mkdtemp: a NEW file (opened "w+b", private to the user)
 * or directory (mode 0700 on POSIX) named dir + separator + prefix + random +
 * suffix. The name is written to `out_path`. NULL / 0 on failure. */
FILE* pal_fs_mkstemp(const char* dir, const char* prefix, const char* suffix, char* out_path, size_t cap);
int pal_fs_mkdtemp(const char* dir, const char* prefix, const char* suffix, char* out_path, size_t cap);

/* An advisory whole-file lock on `path` (created if missing): flock on POSIX,
 * LockFileEx on Windows. Two locks taken through two separate opens contend
 * even inside one process, on both. Returns 1 (lock in *out), 0 on error, -1
 * when `blocking` is false and the lock is held elsewhere. */
/* Positional I/O on an open file, by its descriptor, without moving the file's position:
 * `pal_file_read_at` reads up to `len` bytes at `offset` (fewer at the end of the file) and
 * gives how many, -1 on an error; `pal_file_write_at` writes all `len` bytes at `offset`,
 * across partial writes, and gives 1, or 0 when it could not write them all. The caller
 * flushes the stdio buffer of `f` first. */
long long pal_file_read_at(FILE* f, uint64_t offset, void* buf, size_t len);
int pal_file_write_at(FILE* f, uint64_t offset, const void* buf, size_t len);
/* Makes durable what was written to `f` (its stdio buffer flushed first by the caller): 1, or
 * 0 on an error. On macOS, down to the disk's own cache (F_FULLFSYNC). */
int pal_file_sync(FILE* f);
/* Makes durable the entries of the directory `path` -- a file created or renamed in it: 1,
 * or 0 on an error (not a directory). Windows has no such call: 1 for a directory, with
 * nothing done. */
int pal_dir_sync(const char* path);

typedef struct pal_file_lock pal_file_lock_t;
int pal_fs_lock(const char* path, int exclusive, int blocking, pal_file_lock_t** out);
void pal_fs_unlock(pal_file_lock_t* lock);

/* The separator between the directories of a path LIST, such as
 * KOLOQ_LIB_DIR or PATH: ':' on POSIX, ';' on Windows (os.pathsep) -- where
 * ':' already follows every drive letter. */
char pal_path_list_separator(void);

/* The separator used to JOIN a path, as the `path` module writes it:
 * "\\" on Windows, "/" elsewhere. (Both are accepted when reading a path on
 * Windows -- see pal_path_has_separator.) */
const char* pal_path_separator(void);

/* ---- File descriptors, pipes and redirection -----------------------------------
 * For the DAP server (kqvm-dbg), which keeps the protocol on private
 * copies of stdin/stdout and runs the program with stdin from the null device
 * and stdout/stderr into pipes it relays. POSIX: read/write/dup/dup2/pipe/
 * poll on descriptors. Windows: the CRT's own descriptor layer (_read, _dup2,
 * _pipe...; _dup2 onto 0-2 also moves the Win32 standard handle) -- except
 * poll, which has no counterpart for an anonymous pipe. The pipes a child writes to
 * (pal_process_spawn) are therefore named pipes read with overlapped I/O, and a wait
 * for them blocks on an event (a zero-byte read, which ends once data is there or the
 * writer is gone); any other pipe -- the DAP server's own -- is a scan of
 * PeekNamedPipe every 5 ms. Every descriptor these open is in binary mode.
 */
/* Reads up to `len` bytes: the count, 0 at end of file, -1 on error. An
 * interrupted call is retried. */
long pal_fd_read(int fd, void* buf, size_t len);

/* Writes all `len` bytes, retrying partial and interrupted writes. 1/0. */
int pal_fd_write_all(int fd, const void* data, size_t len);

void pal_fd_close(int fd);

/* A copy of `fd` that child processes do not inherit; -1 on failure. */
int pal_fd_dup_private(int fd);

/* Makes `fd` not inherited by child processes. 1/0. */
int pal_fd_set_private(int fd);

/* A pipe: fds[0] the read end, fds[1] the write end. 1/0. */
int pal_fd_pipe(int fds[2]);

/* Makes `to` refer to what `from` refers to (dup2). 1/0. */
int pal_fd_redirect(int from, int to);

/* Opens the null device ("/dev/null", "NUL") for reading or writing; -1. */
int pal_fd_open_null(int writable);

/* Creates `path` (UTF-8), or empties it, for writing; not inherited by child processes. The
 * descriptor, -1 on failure. */
int pal_fd_create(const char* path);

/* Blocks until at least one of the `n` descriptors is readable -- data, end of
 * file or error all count, as POLLIN|POLLHUP|POLLERR -- and sets readable[k]
 * to 1 or 0 for each. Returns how many are readable, -1 on failure. */
int pal_fd_wait_readable(const int* fds, int n, int* readable);

/* 1 if a read on `fd` would return at once (data, end of file or error)
 * within `timeout_ms` (0: just ask). For `process`'s pipe_ready. */
int pal_fd_ready(int fd, int64_t timeout_ms);

/* ---- Child processes -------------------------------------------------------------
 * For `process`. POSIX: fork + execvp (PATH searched; an exec
 * failure made synchronous by a CLOEXEC error pipe), waitpid, kill. Windows:
 * CreateProcessW, whose failures are synchronous already; the command line is
 * quoted by the MS C runtime's argument rules, the shell is `%COMSPEC% /c "..."`
 * (the usual Windows form), and the child inherits ONLY its
 * three standard handles (PROC_THREAD_ATTRIBUTE_HANDLE_LIST) -- not, say, the
 * pipes of another child, which would then never see end of file.
 */
enum { PAL_STDIO_INHERIT = 0, PAL_STDIO_PIPE = 1, PAL_STDIO_NULL = 2 };

typedef struct {
    const char* program;        /* a program name (PATH searched) or path; with `shell`, the command line */
    const char* const* args;    /* arguments after the program */
    int arg_count;
    const char* const* env;     /* "KEY=VALUE" entries; env_count == 0 inherits this process's environment */
    int env_count;
    const char* cwd;            /* NULL or "" keeps this process's directory */
    int shell;                  /* run `program` through the platform shell (/bin/sh -c, cmd /c) */
    int stdio[3];               /* PAL_STDIO_* for the child's stdin, stdout, stderr */
    int new_group;              /* POSIX: its own process group even when its stdin is a terminal
                                 * (it is stopped by SIGTTIN if it reads it); Windows: always */
} pal_spawn_spec_t;

typedef struct pal_process pal_process_t;

/* Starts the child. For each PAL_STDIO_PIPE stream, parent_fds[i] receives
 * this process's end (write end for stdin, read end for stdout/stderr), in
 * binary mode and not inherited by later children; -1 otherwise. NULL when
 * the child could not be started (program not found, bad cwd...). */
pal_process_t* pal_process_spawn(const pal_spawn_spec_t* spec, int parent_fds[3]);

/* Exit status convention, both calls: the exit code when the child exited,
 * minus the signal number when a signal ended it (POSIX). On Windows a code
 * that does not fit an int32 -- an NTSTATUS crash code such as 0xC0000005 --
 * is reported as INT32_MAX, never as a negative "signal". */
int pal_process_wait(pal_process_t* p, int32_t* out_code);  /* blocks; 1/0 */
int pal_process_poll(pal_process_t* p, int32_t* out_code);  /* 1 ended, 0 running, -1 error */

/* Forcibly ends the child and what it started in its group: SIGKILL to its process
 * group on POSIX (its own group, unless its stdin is a terminal), TerminateJobObject of
 * its own job on Windows (TerminateProcess of the child alone when it could not
 * join a job), so a command a shell started dies with it. A process a child VM started
 * with pal_process_spawn has a group, or a job, of its own: it goes on. 1/0. */
int pal_process_kill(pal_process_t* p);

/* Sends `os_signum` (from pal_signal_os_number). Windows has no signals for
 * another process: SIGTERM reaches a child VM through an event its parent made at
 * spawn, and ends any other child as Popen.send_signal does there (exit code 1);
 * SIGINT is a CTRL_BREAK_EVENT; anything else fails. 1/0. */
int pal_process_signal(pal_process_t* p, int os_signum);

/* Asks the child and what it started to end: SIGTERM to its process group on POSIX
 * (to the child alone when it shares this process's group, its stdin being a terminal);
 * on Windows SIGTERM to a child VM (as pal_process_signal), what it started being ended
 * with its job when the grace runs out, and any other child and its job at once, as
 * pal_process_kill. 1 when sent or when nothing is left to stop, 0 on failure (errno). */
int pal_process_terminate(pal_process_t* p);

/* 1 while a process of the child's group still runs (POSIX, its own group: the child, even
 * reaped, counts no more, what it started does; else the child until it is reaped), of its
 * job on Windows while the child runs, else the child. pal_process_terminate's grace polls it. */
int pal_process_group_alive(pal_process_t* p);

int64_t pal_process_id(const pal_process_t* p);

/* The signal the VM itself ended the child with, where the exit status cannot tell it
 * (Windows, whose stop is an exit code like any other): 9 after pal_process_kill, 15 after
 * pal_process_signal(SIGTERM) or pal_process_terminate, once the child has ended by it; 0
 * when it ended by itself, and always 0 on POSIX, whose status carries the signal. */
int pal_process_end_signal(const pal_process_t* p);

/* Releases the record; does not stop the child. NULL is ignored. */
void pal_process_free(pal_process_t* p);

/* ---- Pseudo-terminals -----------------------------------------------------------
 * For `process`: a child whose three standard streams are a terminal this process holds
 * the other side of -- what a full-screen program needs to run. POSIX: posix_openpt, and
 * the child leads a session of its own with the terminal as its controlling terminal
 * (setsid, TIOCSCTTY), hence a process group of its own. Windows: a pseudo-console
 * (CreatePseudoConsole, Windows 10 1809), looked up when first asked for.
 *
 * The terminal's output ends once the child has ended and what it wrote has been read:
 * the same on every system, where the systems differ (Linux ends it when the last process
 * holding the terminal closes it, macOS drops what is unread then, a pseudo-console never
 * ends it by itself). What the child left running is cut off from then on.
 *
 * One thread may read (pal_pty_read, pal_pty_ready) while another writes, resizes or hangs
 * up: a hang-up ends the calls under way within a few tens of milliseconds, and the system's
 * handles are closed once the last of them has returned. */
typedef struct pal_pty pal_pty_t;

/* Whether this system has pseudo-terminals. */
int pal_pty_available(void);

/* Starts `spec`'s program on a new pseudo-terminal of `cols` x `rows`; spec->stdio and
 * spec->new_group are not read. The child's record, and the terminal in *out_pty; NULL when
 * it could not be started (errno / the system's last error says why). */
pal_process_t* pal_pty_spawn(const pal_spawn_spec_t* spec, int cols, int rows, pal_pty_t** out_pty);

/* Reads what the child wrote: waits for it, then the bytes read (> 0); 0 at the end of the
 * terminal's output or once hung up. */
long pal_pty_read(pal_pty_t* t, void* buf, size_t len);

/* Whether pal_pty_read returns at once (bytes are waiting, or the output has ended), after
 * waiting `timeout_ms` at most. */
int pal_pty_ready(pal_pty_t* t, int64_t timeout_ms);

/* Reads what the child wrote and nobody has read yet, waiting `timeout_ms` at most (one
 * slice) for it, and keeps it: the next pal_pty_read gives it first, in order. For a wait on
 * the child: a child whose output nobody reads goes on -- past the terminal's buffer it
 * waits for room on every system, and macOS ends it only once its terminal was emptied.
 * Nothing is kept once hung up. Never fails: what it cannot keep stays on the terminal. */
void pal_pty_keep(pal_pty_t* t, int64_t timeout_ms);

/* Writes all of `data` as the terminal's input, waiting for room. 1, or 0 when it could not
 * all be written: hung up, or the child ended without reading it (errno). */
int pal_pty_write_all(pal_pty_t* t, const void* data, size_t len);

/* Changes the terminal's size; the child is told (SIGWINCH on POSIX). 1/0. */
int pal_pty_resize(pal_pty_t* t, int cols, int rows);

/* Hangs the terminal up: its session gets SIGHUP on POSIX, the processes attached to the
 * pseudo-console are ended on Windows. Reads then return 0, writes and resizes fail. */
void pal_pty_hangup(pal_pty_t* t);

/* Hangs up if not done, and releases the record. To be called before pal_process_free of
 * its child, with no call under way. NULL is ignored. */
void pal_pty_free(pal_pty_t* t);

/* ---- Terminal ------------------------------------------------------------------
 * For `term`. On POSIX these are isatty, ioctl(TIOCGWINSZ), termios
 * and select. On Windows the console
 * is a different object altogether (a console mode, not a line discipline),
 * so the Win32 PAL implements these on the console API
 * instead.
 */
/* 1 if file descriptor `fd` (0, 1 or 2) is an interactive terminal. On
 * Windows: an actual console -- unlike the CRT's _isatty, which also says yes
 * for the NUL device. */
int pal_term_is_atty(int fd);

/* The visible size of the terminal on stdout, in character cells. 1 and both
 * outputs set when known, 0 (outputs untouched) otherwise. */
int pal_term_size(int32_t* out_cols, int32_t* out_rows);

/* 1 if text written to stdout is decoded as UTF-8. POSIX: LANG or LC_ALL names
 * a UTF-8 locale. Windows: stdout is not a console (the VM writes UTF-8
 * bytes), or the console's output code page is UTF-8 -- pal_console_init sets
 * it so. */
int pal_term_is_utf8(void);

/* Raw mode on stdin: no line buffering, no echo, no signal keys; keystrokes
 * arrive as bytes, cursor and function keys as ANSI escape sequences (on
 * Windows that takes ENABLE_VIRTUAL_TERMINAL_INPUT). On POSIX the CR-to-NL
 * translation stays as it was, so that input left unread is whole lines for
 * the next reader in cooked mode. Returns the previous
 * state to hand back to pal_term_raw_exit, or NULL when stdin is not a
 * terminal or the mode cannot be changed. */
typedef struct pal_term_mode pal_term_mode_t;
pal_term_mode_t* pal_term_raw_enter(void);

/* Restores the state `saved` recorded and releases it. 1 on success. Input not
 * read yet stays for the next read, unless `discard` is set; entering raw mode
 * never discards it. */
int pal_term_raw_exit(pal_term_mode_t* saved, int discard);

/* The smallest `cap` pal_term_read takes, so what reading one key asks for: one
 * byte, and on Windows one character with room for a surrogate pair. */
size_t pal_term_read_min(void);

/* Reads what stdin has, at most `cap` bytes, waiting at most `timeout_ms`
 * (negative: no limit). Returns the byte count, 0 on timeout, -1 at end of
 * input or on error. Never blocks past the timeout -- on Windows that means
 * skipping the console events that carry no byte (focus, mouse, key release),
 * which wake a wait without anything to read. */
long pal_term_read(char* buf, size_t cap, int64_t timeout_ms);

/* ---- Dynamic library loading -----------------------------------------------
 * Used by `lang.ffi` to call into native shared libraries.
 *
 * In the PAL rather than as `#ifdef _WIN32` scattered through the native
 * catalog: one codebase, never two implementations. `dlopen`/`dlsym`/`dlclose` map to
 * `LoadLibraryA`/`GetProcAddress`/`FreeLibrary`; the platform's own library
 * SPELLINGS and path-separator rules are here too, because they are exactly
 * the kind of knowledge that made ffi_natives.c unportable.
 */
/* An opaque loaded-library handle. NULL is "not loaded"; no other value is
 * interpreted by callers. */
typedef void* pal_dynlib_t;

/* Opens the shared library at `path` EXACTLY as given, resolving symbols
 * lazily and keeping them local to this handle (POSIX RTLD_LAZY|RTLD_LOCAL;
 * the Win32 default). NULL on failure, with no error reported: the caller
 * tries several spellings and only the last failure would matter. */
pal_dynlib_t pal_dynlib_open(const char* path);

/* The address of `name` in `lib`, or NULL. Clears any stale platform error
 * before looking up, so a NULL return means "absent" and not "a previous
 * call failed". */
void* pal_dynlib_symbol(pal_dynlib_t lib, const char* name);

/* Releases `lib`. A NULL handle is ignored. */
void pal_dynlib_close(pal_dynlib_t lib);

/* The platform's usual spellings for a library named LOGICALLY, as printf
 * patterns taking the logical name once (e.g. "lib%s.so", "%s.dll"). Returns
 * the count and sets `*out` to a static array of that many patterns, ordered
 * most-specific first. A caller tries them in order until one opens.
 */
size_t pal_dynlib_name_patterns(const char* const** out);

/* Opens a library named LOGICALLY under the name the system installed it as,
 * for when none of pal_dynlib_name_patterns opened. Linux installs a library
 * as its versioned soname only (libm.so.6, libsqlite3.so.0): the bare
 * lib<name>.so comes with the -dev package, and for libm it is a linker
 * script dlopen refuses. So the directories the dynamic linker searches
 * (LD_LIBRARY_PATH, /etc/ld.so.conf, the system ones) are scanned for
 * lib<name>.so.<N>, the same file ldconfig's cache (ldconfig -p)
 * lists. NULL when nothing opens, and always on
 * the other platforms, whose patterns already cover what they install. */
pal_dynlib_t pal_dynlib_open_installed(const char* name);

/* 1 if `path` contains a path separator, meaning the caller must take it as a
 * filename rather than a logical library name. `/` everywhere, and `\\` too on
 * Windows -- which is the whole reason this is not a `strchr` at the call
 * site. */
int pal_path_has_separator(const char* path);

/* ---- Process ----------------------------------------------------------------
 */
/* Ends the process immediately with `code`: no `atexit` handler runs and no
 * stdio buffer is flushed, so the caller flushes what it needs first.
 *
 * Both platforms spell it `_exit`, but POSIX declares it in <unistd.h> and
 * Windows in <stdlib.h> -- so a module calling it directly either keeps a POSIX
 * header it no longer wants, or compiles on Windows and fails on macOS with
 * "call to undeclared function". Which is exactly how this was found: the DAP
 * server was ported behind the PAL, its <unistd.h> removed, and the call stayed
 * -- MSVC accepted it through <stdlib.h>, clang did not. The difference is the
 * include, not the semantics, and that is enough to belong here. */
void pal_process_exit_now(int code);

/* Makes `f` flush at every end of line, even on a pipe -- what a debugger
 * relaying the program's output needs (the DAP server). POSIX: _IOLBF. The
 * Microsoft CRT has no line buffering (_IOLBF means full buffering there) and
 * rejects a 0 size as an invalid parameter, which ends the process: Windows
 * makes `f` unbuffered instead. */
void pal_stdio_line_buffered(FILE* f);

/* 1 when `f` writes into a pipe or a socket: another process reads it as it comes
 * (a terminal is line-buffered by the C library already, a file is read later). */
int pal_stdio_is_stream(FILE* f);

/* ---- Sockets ----------------------------------------------------------------
 * The handle type and its close; the rest of the family is further below.
 */
/* A socket handle. `int` on POSIX, where it is a file descriptor.
 *
 * On Windows a socket is a `SOCKET`, i.e. a pointer-sized `UINT_PTR` -- so
 * the Win32 branch widens this typedef, and a module that stored a socket
 * in a plain `int` would truncate it there. `kqvm_net_socket_fd()`
 * (net_natives.c) and `tls_natives.c`'s session slots hold `pal_socket_t`
 * for that reason: an `int` would silently truncate the first Windows
 * socket above 2^31.
 *
 * The Win32 branch is `uintptr_t`, the same width as `SOCKET`, spelled without
 * <winsock2.h> so that this header never drags Winsock into its includers. */
#if defined(_WIN32)
typedef uintptr_t pal_socket_t;
#else
typedef int pal_socket_t;
#endif

/* Receive and send timeouts, in milliseconds; 0 or less means "block
 * indefinitely". 1 if both were set, 0 otherwise.
 *
 * A single millisecond count rather than the platform's own shape on purpose:
 * POSIX takes a `struct timeval` for SO_RCVTIMEO while Windows takes a plain
 * `DWORD` of milliseconds, and that difference is exactly the kind that
 * compiles cleanly and then behaves differently. */
int pal_socket_set_timeout_ms(pal_socket_t sock, int64_t timeout_ms);

/* Closes `sock`. POSIX closes a descriptor; Windows needs `closesocket` and
 * NOT `close`, which is the other difference that compiles cleanly. */
void pal_socket_close(pal_socket_t sock);

/* The rest of the socket family (what net_natives.c needs). Addresses
 * cross this layer as TEXT plus a port -- an IP literal, or a filesystem
 * path for a Unix socket -- so that no caller needs the platform's sockaddr
 * headers. Families and types are net.kq's own ordinals.
 * Every call returns its failure softly (-1 / 0 / PAL_SOCKET_INVALID). */
#define PAL_SOCKET_INVALID ((pal_socket_t)-1)
enum { PAL_NET_INET = 0, PAL_NET_INET6 = 1, PAL_NET_UNIX = 2 };
enum { PAL_NET_STREAM = 0, PAL_NET_DGRAM = 1 };

/* Once per process, before any other socket call: WSAStartup on Windows,
 * nothing on POSIX. 1/0. */
int pal_net_init(void);

pal_socket_t pal_socket_open(int family, int type);

/* On POSIX, SO_REUSEADDR is set first: otherwise a
 * restarted server cannot rebind a port whose last connection is in
 * TIME_WAIT. NOT on Windows, where TIME_WAIT does not block that rebind and
 * where SO_REUSEADDR would instead let ANOTHER program bind the same port. */
int pal_socket_bind(pal_socket_t sock, int family, const char* addr, uint16_t port);
int pal_socket_listen(pal_socket_t sock, int backlog);
pal_socket_t pal_socket_accept(pal_socket_t sock);
int pal_socket_connect(pal_socket_t sock, int family, const char* addr, uint16_t port);
/* After a connect on a non-blocking socket that failed with PAL_OSERR_EINPROGRESS and then
 * became writable: 1 connected, or 0 with the connection's own cause (pal_os_error_take). */
int pal_socket_connect_finish(pal_socket_t sock);

/* Byte counts, 0 for end of stream (receive), -1 on failure. */
long pal_socket_send(pal_socket_t sock, const void* data, size_t len);
long pal_socket_recv(pal_socket_t sock, void* buf, size_t cap);
/* As pal_socket_recv, the bytes left waiting (MSG_PEEK): the next receive gives them again.
 * A datagram longer than `cap` gives its first `cap` bytes on every system. */
long pal_socket_peek(pal_socket_t sock, void* buf, size_t cap);
long pal_socket_sendto(pal_socket_t sock, int family, const char* addr, uint16_t port, const void* data,
                       size_t len);
/* Also writes the sender as text (at most `from_cap` bytes, NUL included)
 * and its port. */
long pal_socket_recvfrom(pal_socket_t sock, void* buf, size_t cap, char* from, size_t from_cap,
                         uint16_t* from_port);

/* setsockopt with an int value; `level` and `option` are the platform's own
 * numbers, as the caller gives them. 1/0. */
int pal_socket_set_option(pal_socket_t sock, int level, int option, int value);

/* The local port `sock` is bound to (getsockname) -- e.g. the one the system
 * picked for a bind to port 0. 1/0. */
int pal_socket_local_port(pal_socket_t sock, uint16_t* out_port);

/* The address of the peer `sock` is connected to (getpeername): its IP as text into `out`
 * (`cap` bytes; IPv6 without brackets or zone), its port into `out_port`. 1/0. */
int pal_socket_peer_addr(pal_socket_t sock, char* out, size_t cap, uint16_t* out_port);

/* The family of `sock`, as PAL_NET_*; -1 when it is not a socket of a family known here. */
int pal_socket_family(pal_socket_t sock);

/* Who is at the other end of a connected local socket, as the kernel says (SO_PEERCRED, getpeereid,
 * SIO_AF_UNIX_GETPEERPID and the process's token), never what the peer sends: the user (a number on
 * POSIX, a SID on Windows, as text) and the process. 1, or 0 with the cause (pal_os_error_take) --
 * also when the user does not fit in `user_cap` bytes: never cut short. */
int pal_socket_peer_identity(pal_socket_t sock, char* user, size_t user_cap, int64_t* out_pid);

/* Whether the processes this one starts get `sock` (1), or not (0, the default). */
int pal_socket_set_inheritable(pal_socket_t sock, int inheritable);

/* `sock` as a text a child is given (the descriptor's number, the handle's value), and back:
 * PAL_SOCKET_INVALID when the text names no socket of this process. */
int pal_socket_handle_text(pal_socket_t sock, char* out, size_t cap);
pal_socket_t pal_socket_from_text(const char* text);

/* Passes `sock` to the process at the other end of the connected local socket `over` (it stays
 * open here), and receives one: SCM_RIGHTS on POSIX, WSADuplicateSocket on Windows. 1 / the
 * socket, or 0 / PAL_SOCKET_INVALID with the cause. The one received is not inherited by the
 * processes this one starts. */
int pal_socket_send_socket(pal_socket_t over, pal_socket_t sock);
pal_socket_t pal_socket_recv_socket(pal_socket_t over);
int pal_socket_set_blocking(pal_socket_t sock, int blocking);

/* Waits until `sock` can be read (`for_write` 0) or written (1), `timeout_ms` at most (less than 0:
 * no limit). 1 ready (or at its end, or failed: the next call says which), 0 the time is up, -1 a
 * failure of the wait itself. */
int pal_socket_wait(pal_socket_t sock, int for_write, int64_t timeout_ms);

/* Both directions of `sock` shut (shutdown): a thread reading it wakes with the end of the stream;
 * the descriptor stays open until pal_socket_close. */
void pal_socket_shutdown(pal_socket_t sock);

/* A poller: one wait for many sockets, "ready to read" or "ready to write" (epoll on Linux,
 * kqueue on macOS and the BSDs). pal_poller_open returns NULL where the system has none (or
 * where this layer does not implement it yet): the caller then keeps one thread per blocking
 * call.
 *
 * Registrations are one-shot: pal_poller_add arms `sock` for the directions of `interest`
 * (replacing what was armed), and the first event reported for it disarms it; the caller arms
 * it again for what it still awaits. A socket is therefore never reported to two waits at
 * once. An event may be spurious -- the other direction still armed on kqueue, a peer that
 * changed its mind -- so the caller retries its non-blocking call and re-arms when it would
 * still block.
 *
 * add, remove and wake may be called from any thread while another one is in
 * pal_poller_wait; only one thread waits on a given poller. */
typedef struct pal_poller pal_poller_t;

enum {
    PAL_POLL_READ = 1u << 0,    /* interest and event: readable, or a connection to accept */
    PAL_POLL_WRITE = 1u << 1,   /* interest and event: writable, or a connect that ended */
    PAL_POLL_HUP = 1u << 2,     /* event only: the peer closed its end */
    PAL_POLL_ERROR = 1u << 3    /* event only: the socket holds an error (the next call says it) */
};

typedef struct {
    void* token;                /* what pal_poller_add was given for this socket */
    uint32_t events;            /* PAL_POLL_* */
} pal_poll_event_t;

pal_poller_t* pal_poller_open(void);

/* Arms `sock` once for `interest` (PAL_POLL_READ, PAL_POLL_WRITE or both), reported with
 * `token`. 1, or 0 with the cause in errno. */
int pal_poller_add(pal_poller_t* poller, pal_socket_t sock, uint32_t interest, void* token);

/* Forgets `sock`, armed or not. Called before the socket is closed. 1, or 0. */
int pal_poller_remove(pal_poller_t* poller, pal_socket_t sock);

/* Waits `timeout_ms` at most (less than 0: no limit) for armed sockets to become ready, and
 * writes up to `cap` events into `out`. The number written; 0 when the time is up or a
 * pal_poller_wake ended the wait; -1 on a failure of the wait itself. */
int pal_poller_wait(pal_poller_t* poller, pal_poll_event_t* out, int cap, int64_t timeout_ms);

/* Ends the pal_poller_wait in progress, or the next one if none is. Several wakes before a
 * wait end only that one. */
void pal_poller_wake(pal_poller_t* poller);

/* Releases the poller; no thread may be waiting on it. NULL is accepted. */
void pal_poller_close(pal_poller_t* poller);

/* `n` bytes from the system's random source (getentropy, getrandom, BCryptGenRandom). 1, or 0. */
int pal_random_bytes(void* out, size_t n);

/* Resolves `host` (getaddrinfo, any family) and calls `fn` once per address,
 * as text, in the resolver's order -- duplicates included (one entry per
 * socket type), the caller filters. 1 if the name resolved, 0 otherwise. */
int pal_net_resolve(const char* host, void (*fn)(const char* addr, void* ctx), void* ctx);

/* ---- Network address formatting --------------------------------------------
 * Used by `crypto.x509` to render an X.509 SAN `iPAddress` entry, and
 * by nothing else -- which is why it is here rather than in a socket family:
 * it is pure byte-to-text formatting with no socket involved, and on Windows
 * `inet_ntop` lives in ws2_32 and would drag Winsock initialisation into a
 * certificate parser that has no business starting a network stack.
 */
/* Writes the 16 raw bytes of an IPv6 address into `out` in the canonical
 * RFC 5952 text form (lower case, longest zero run compressed to "::").
 * `out_cap` must be at least 46. 1 on success, 0 if it does not fit or the
 * platform refuses. */
int pal_format_ipv6(const unsigned char addr[16], char* out, size_t out_cap);

/* ---- Threads & concurrency -------------------------------------------------
 * Used by the desktop/cloud work-stealing scheduler. A microcontroller
 * build with a cooperative scheduler instead may leave these
 * unimplemented.
 */
/* An opaque identity for the CALLING thread, comparable for equality and
 * stable for that thread's lifetime. Needed by `lang.ffi`, whose callback
 * trampoline re-enters one CPU's own registers and must refuse to do so from
 * any thread other than the one that registered it -- a check that has to be
 * made at invocation time, from inside the native call, where no kqvm_thread_t
 * handle is available. Not a handle and not a pointer: only `==` is defined
 * on it. */
uintptr_t pal_thread_self_id(void);

typedef struct pal_thread pal_thread_t;
pal_thread_t* pal_thread_create(void (*entry)(void* arg), void* arg);
void          pal_thread_join(pal_thread_t* thread);

/* Spawns a fully self-managing background thread running `entry(arg)` --
 * unlike pal_thread_create/pal_thread_join (which the caller always
 * pairs explicitly), NOTHING joins this one: its own OS thread resources
 * are released the moment `entry` returns. Used by the generic
 * "blocking native call" mechanism (cpu.h's own kqvm_cpu_blocking_start,
 * the blocking-region design), where the number of concurrent
 * blocking calls in flight is unbounded and unpredictable -- unlike
 * kqvm_timer_manager_t/kqvm_signal_manager_t's own SINGLE, persistent,
 * explicitly-joined background thread each. Returns 1 on success, 0 on
 * failure (the thread never started -- caller must free `arg` itself).
 */
int pal_thread_create_detached(void (*entry)(void* arg), void* arg);

/* Number of logical CPUs available to this process -- the natural
 * default worker-pool size for `kqvm_scheduler_t` (vm/dev 15.10), one worker
 * per logical CPU. Always
 * returns at least 1 (never 0), so a caller can use the result directly
 * as a worker count without its own extra clamping.
 */
size_t pal_hardware_concurrency(void);

/* A plain (non-recursive) mutex -- every lock this VM takes is scoped to
 * a single critical section with no nested re-acquisition by the same
 * thread (the concurrent scheduler is deliberately designed to never
 * need reentrancy: a worker never calls back into its own lock while
 * holding it).
 */
typedef struct pal_mutex pal_mutex_t;
pal_mutex_t* pal_mutex_create(void);
void         pal_mutex_destroy(pal_mutex_t* mutex);
void         pal_mutex_lock(pal_mutex_t* mutex);
void         pal_mutex_unlock(pal_mutex_t* mutex);

/* A condition variable, always used together with a pal_mutex_t the
 * caller already holds (the standard wait/signal-under-lock pattern) --
 * the primitive the scheduler and its worker pool sleep on until work
 * arrives.
 */
typedef struct pal_cond pal_cond_t;
pal_cond_t* pal_cond_create(void);
void        pal_cond_destroy(pal_cond_t* cond);
void        pal_cond_wait(pal_cond_t* cond, pal_mutex_t* mutex);
void        pal_cond_signal(pal_cond_t* cond);
void        pal_cond_broadcast(pal_cond_t* cond);

/* Bounded wait: blocks until signalled/broadcast OR `deadline_ns` (an
 * ABSOLUTE deadline on the SAME clock as pal_time_monotonic_ns, not the
 * wall clock -- every other deadline in this codebase is monotonic-clock,
 * so callers hand this the same kind of value uniformly) passes,
 * whichever first. The POSIX implementation converts internally (macOS's
 * pthread has no monotonic-condvar-clock option at all, see its own
 * comment, pal_posix.c) -- callers never need to know or care which clock
 * the wait actually blocks on underneath. Returns 1 if woken by a signal/
 * broadcast, 0 on timeout -- like pal_cond_wait, spurious wakeups are
 * possible (POSIX condvar semantics), so callers must still re-check
 * their own wait condition in a loop rather than trust the return value
 * alone. Needed by the actor timer manager (vm/dev 15.15) to sleep until
 * either a new/cancelled timer changes the heap or the current soonest
 * deadline arrives.
 */
int pal_cond_timedwait(pal_cond_t* cond, pal_mutex_t* mutex, uint64_t deadline_ns);

/* ---- The cause of a failed system call ---------------------------------------
 * A portable kind, named after its POSIX error: the same on every system, so that a message
 * that says it (os_error, rt_natives.c) does not depend on the machine. PAL_OSERR_NONE when
 * the thread has no error; PAL_OSERR_OTHER for one the table does not know, with the
 * system's own code in `code`.
 */
enum {
    PAL_OSERR_NONE = 0,
    PAL_OSERR_ENOENT,
    PAL_OSERR_EACCES,
    PAL_OSERR_EPERM,
    PAL_OSERR_EEXIST,
    PAL_OSERR_ENOTDIR,
    PAL_OSERR_EISDIR,
    PAL_OSERR_ENOTEMPTY,
    PAL_OSERR_ENOSPC,
    PAL_OSERR_EDQUOT,
    PAL_OSERR_EROFS,
    PAL_OSERR_EMFILE,
    PAL_OSERR_ENFILE,
    PAL_OSERR_ENAMETOOLONG,
    PAL_OSERR_ELOOP,
    PAL_OSERR_EXDEV,
    PAL_OSERR_EBUSY,
    PAL_OSERR_ETXTBSY,
    PAL_OSERR_EFBIG,
    PAL_OSERR_EINVAL,
    PAL_OSERR_EBADF,
    PAL_OSERR_EIO,
    PAL_OSERR_ENOMEM,
    PAL_OSERR_ENODEV,
    PAL_OSERR_ENXIO,
    PAL_OSERR_EPIPE,
    PAL_OSERR_EAGAIN,
    PAL_OSERR_EINTR,
    PAL_OSERR_ECONNREFUSED,
    PAL_OSERR_ECONNRESET,
    PAL_OSERR_ECONNABORTED,
    PAL_OSERR_ETIMEDOUT,
    PAL_OSERR_EHOSTUNREACH,
    PAL_OSERR_ENETUNREACH,
    PAL_OSERR_ENETDOWN,
    PAL_OSERR_EADDRINUSE,
    PAL_OSERR_EADDRNOTAVAIL,
    PAL_OSERR_ENOTCONN,
    PAL_OSERR_EISCONN,
    PAL_OSERR_EAFNOSUPPORT,
    PAL_OSERR_EPROTONOSUPPORT,
    PAL_OSERR_EOPNOTSUPP,
    PAL_OSERR_EMSGSIZE,
    PAL_OSERR_ENOTSOCK,
    PAL_OSERR_EINPROGRESS,
    PAL_OSERR_EALREADY,
    PAL_OSERR_ENOEXEC,
    PAL_OSERR_E2BIG,
    PAL_OSERR_ESRCH,
    PAL_OSERR_ECHILD,
    PAL_OSERR_OTHER
};
typedef struct pal_os_error {
    int kind;
    int code; /* the system's own number: errno, or GetLastError on Windows */
} pal_os_error_t;

/* Forgets the calling thread's last error (errno, and GetLastError on Windows): called just
 * before the system call whose failure pal_os_error_take then reads. */
void pal_os_error_clear(void);

/* The calling thread's last error, as a portable kind: errno on POSIX; on Windows the
 * Win32 or Winsock error when there is one, else errno (the C library's calls). Read it at
 * once, on the thread that made the failing call: errno belongs to the thread. */
pal_os_error_t pal_os_error_take(void);

#endif /* KQVM_PAL_H */
