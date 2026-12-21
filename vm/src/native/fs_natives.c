/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `fs` (25 ids total, `0x0A01`-`0x0A1D`; `fs_lock` rests on the generic
 * blocking-native-call mechanism): every id is wired; `fs_chdir`'s
 * process-wide side effect is genuinely shared mutable state
 * (documented below, at that native).
 *
 * The contract: tests (`exists`/`is_file`/`is_dir`/
 * `is_symlink`) never fail -- they return false for a missing/
 * inaccessible path; actions return a bool success flag, turned into an
 * `FsException` by the pure-Koloq wrapper (`fs.kq`) on `false`. Every
 * one of these is a quick, bounded, single- or few-syscall operation
 * (`stat`/`mkdir`/`rmdir`/`rename`/`readlink`/...), not the unbounded-
 * block category (raw terminal input, a blocking socket accept) that
 * needs a blocking region -- EXCEPT `fs_lock`'s own `blocking=true` case,
 * which genuinely can wait indefinitely for another process to release
 * a lock, and which therefore runs on the generic blocking-native-call
 * mechanism (`kqvm_cpu_blocking_resume`/`_start`, cpu.h's own doc
 * comment, vm/dev 13.6).
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_FS
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_FS_EXISTS 0x0A01u
#define KQVM_NATIVE_ID_FS_METADATA 0x0A02u
#define KQVM_NATIVE_ID_FS_REMOVE 0x0A03u
#define KQVM_NATIVE_ID_FS_RENAME 0x0A04u
#define KQVM_NATIVE_ID_FS_COPY 0x0A05u
#define KQVM_NATIVE_ID_FS_MKDIR 0x0A06u
#define KQVM_NATIVE_ID_FS_RMDIR 0x0A07u
#define KQVM_NATIVE_ID_FS_LIST_DIR 0x0A08u
#define KQVM_NATIVE_ID_FS_SYMLINK 0x0A09u
#define KQVM_NATIVE_ID_FS_READ_LINK 0x0A0Au
#define KQVM_NATIVE_ID_FS_CWD 0x0A0Bu
#define KQVM_NATIVE_ID_FS_CHDIR 0x0A0Cu
#define KQVM_NATIVE_ID_FS_IS_FILE 0x0A0Du
#define KQVM_NATIVE_ID_FS_IS_DIR 0x0A0Eu
#define KQVM_NATIVE_ID_FS_IS_SYMLINK 0x0A0Fu
#define KQVM_NATIVE_ID_FS_TEMP_DIR 0x0A10u
#define KQVM_NATIVE_ID_FS_MKSTEMP 0x0A11u
#define KQVM_NATIVE_ID_FS_MKDTEMP 0x0A12u
#define KQVM_NATIVE_ID_FS_LOCK 0x0A17u
#define KQVM_NATIVE_ID_FS_UNLOCK 0x0A18u
#define KQVM_NATIVE_ID_FS_MKDIR_MODE 0x0A19u
#define KQVM_NATIVE_ID_FS_REPLACE 0x0A1Au
#define KQVM_NATIVE_ID_FS_IS_EXECUTABLE 0x0A1Bu
#define KQVM_NATIVE_ID_FS_MODE 0x0A1Cu
#define KQVM_NATIVE_ID_FS_SET_MODE 0x0A1Du
#define KQVM_NATIVE_ID_FS_PRIVATE 0x0A1Eu

/* fs.watch's own 4 ids (fs_watch_natives.c) -- fall INSIDE this file's
 * own 0x0A01-0x0A1A band, so kqvm_native_dispatch_fs's own switch below
 * delegates them directly rather than cpu.c needing a second, nested
 * MIN/MAX range check (see native.h's own comment on both bands).
 */
#define KQVM_NATIVE_ID_FS_WATCH_OPEN 0x0A13u
#define KQVM_NATIVE_ID_FS_WATCH_POLL 0x0A14u
#define KQVM_NATIVE_ID_FS_WATCH_CLOSE 0x0A15u
#define KQVM_NATIVE_ID_FS_WATCH_IS_OPEN 0x0A16u

/* Reads a STRING argument at stack delta `offset` into a fixed-size,
 * NUL-terminated C buffer -- 4096 bytes, PATH_MAX on every POSIX
 * target this VM builds for, which holds any path a program passes
 * in practice; a longer
 * path is truncated rather than faulting the whole VM over a native
 * whose own contract (fs.kq) is "false/FsException on failure" anyway.
 */
static int kqvm_fs_read_path(kqvm_cpu_t* cpu, size_t offset, char* buf, size_t buf_cap, size_t* out_delta) {
    kqvm_val_t v = kqvm_native_read_stack(cpu, offset, out_delta);
    if (v.tag != KQVM_TYPE_STRING) {
        return 0;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, v.as.u64, &len);
    if (bytes == NULL) {
        return 0;
    }
    size_t copy_len = ((size_t)len < buf_cap - 1) ? (size_t)len : buf_cap - 1;
    memcpy(buf, bytes, copy_len);
    buf[copy_len] = '\0';
    return 1;
}

/* Allocates `text` (NUL-terminated, `strlen` bytes) as a fresh STR_VALUE
 * and writes its reference into the reply slot at `delta` -- shared
 * tail for every string-returning native below (`list_dir`/`cwd`/
 * `metadata`/`read_link`/`temp_dir`/`mkstemp`/`mkdtemp`). An empty `text` is a valid,
 * deliberate result (never a sentinel meaning "call this again") for
 * every one of these -- each one's own pure-Koloq wrapper (`fs.kq`/
 * `fs/temp/temp.kq`) already treats an empty string as "failed" itself.
 */
static void kqvm_fs_write_string_result(kqvm_cpu_t* cpu, size_t delta, const char* text) {
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, text, strlen(text));
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
}

/* A PAL call whose failure (0) gives the cause os_error reads: the thread's last error is
 * cleared before it and taken right after it fails. */
static int kqvm_fs_caught(kqvm_cpu_t* cpu, int ok) {
    if (!ok) {
        kqvm_native_os_error_capture(cpu);
    }
    return ok;
}
#define KQVM_FS_CAUSE(cpu, call) (kqvm_native_os_error_begin(cpu), kqvm_fs_caught((cpu), (call)))

static int kqvm_native_fs_exists(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    pal_file_info_t info;
    int ok = pal_file_info(path, 1, &info);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(ok));
    return 1;
}

static int kqvm_native_fs_is_dir(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    pal_file_info_t info;
    int is_dir = pal_file_info(path, 1, &info) && info.type == PAL_FILE_TYPE_DIRECTORY;
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(is_dir));
    return 1;
}

static int kqvm_native_fs_mkdir(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t d1;
    kqvm_val_t all_parents_v = kqvm_native_read_stack(cpu, d0, &d1);
    /* os.makedirs(exist_ok=True) or os.mkdir -- pal_fs_mkdir knows each
     * platform's separators and roots. */
    int ok = KQVM_FS_CAUSE(cpu, pal_fs_mkdir(path, all_parents_v.as.i64 != 0));
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(ok));
    return 1;
}

/* fs_mkdir_mode(path: string, all_parents: bool, mode: int32) -> bool */
static int kqvm_native_fs_mkdir_mode(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t d1;
    kqvm_val_t all_parents_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t mode_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    int ok = KQVM_FS_CAUSE(cpu, pal_fs_mkdir_mode(path, all_parents_v.as.i64 != 0, (int)mode_v.as.i64));
    kqvm_native_write_stack(cpu, d0 + d1 + d2, kqvm_val_bool(ok));
    return 1;
}

static int kqvm_native_fs_rmdir(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t d1;
    kqvm_val_t recursive_v = kqvm_native_read_stack(cpu, d0, &d1);
    /* shutil.rmtree or os.rmdir. The recursive walk lives in the PAL because
     * it is platform knowledge: a Windows junction looks like a directory,
     * and descending into it would empty its TARGET. */
    int ok = KQVM_FS_CAUSE(cpu, pal_fs_rmdir(path, recursive_v.as.i64 != 0));
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(ok));
    return 1;
}

/* ---- Tests (never fail) -------------------------------------------------- */

static int kqvm_native_fs_is_file(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    pal_file_info_t info;
    int is_file = pal_file_info(path, 1, &info) && info.type == PAL_FILE_TYPE_FILE;
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(is_file));
    return 1;
}

static int kqvm_native_fs_is_symlink(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    pal_file_info_t info;
    int is_link = pal_file_info(path, 0, &info) && info.type == PAL_FILE_TYPE_SYMLINK;
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(is_link));
    return 1;
}

/* ---- File operations ------------------------------------------------------ */

static int kqvm_native_fs_remove(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(KQVM_FS_CAUSE(cpu, pal_fs_remove(path))));
    return 1;
}

static int kqvm_native_fs_rename(kqvm_cpu_t* cpu) {
    char src[4096], dst[4096];
    size_t d0, d1;
    if (!kqvm_fs_read_path(cpu, 0, src, sizeof(src), &d0) || !kqvm_fs_read_path(cpu, d0, dst, sizeof(dst), &d1)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(KQVM_FS_CAUSE(cpu, pal_fs_rename(src, dst))));
    return 1;
}

/* fs_is_executable(path: string) -> bool -- a regular file the user may run
 * (pal_fs_is_executable: shutil.which's test) */
static int kqvm_native_fs_is_executable(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(pal_fs_is_executable(path)));
    return 1;
}

/* fs_mode(path: string) -> int32 -- the permission bits, -1 when unreadable
 * (pal_fs_mode) */
static int kqvm_native_fs_mode(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_os_error_begin(cpu);
    int mode = pal_fs_mode(path);
    (void)kqvm_fs_caught(cpu, mode >= 0);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, mode));
    return 1;
}

/* fs_set_mode(path: string, mode: int32) -> bool -- chmod (pal_fs_set_mode) */
static int kqvm_native_fs_set_mode(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t d1;
    kqvm_val_t mode_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(KQVM_FS_CAUSE(cpu, pal_fs_set_mode(path, (int)mode_v.as.i64))));
    return 1;
}

/* fs_private(path: string) -> int32 -- 1 when the path is its user's alone, 0 when another
 * account may read or write it (or it is a symbolic link), -1 when it cannot be read
 * (pal_fs_is_private) */
static int kqvm_native_fs_private(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_os_error_begin(cpu);
    int r = pal_fs_is_private(path);
    (void)kqvm_fs_caught(cpu, r >= 0);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, r));
    return 1;
}

/* fs_replace(from: string, to: string) -> bool -- os.replace */
static int kqvm_native_fs_replace(kqvm_cpu_t* cpu) {
    char src[4096], dst[4096];
    size_t d0, d1;
    if (!kqvm_fs_read_path(cpu, 0, src, sizeof(src), &d0) || !kqvm_fs_read_path(cpu, d0, dst, sizeof(dst), &d1)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(KQVM_FS_CAUSE(cpu, pal_fs_replace(src, dst))));
    return 1;
}

/* Copies `src` to `dst` (overwriting), byte for byte, then its permission bits --
 * the contents and the mode bits only, like `cp` without `-p`: no dates,
 * no xattrs. An executable stays executable.
 */
static int kqvm_fs_copy_file(kqvm_cpu_t* cpu, const char* src, const char* dst) {
    kqvm_native_os_error_begin(cpu);
    FILE* in = pal_fopen(src, "rb");
    if (in == NULL) {
        kqvm_native_os_error_capture(cpu);
        return 0;
    }
    FILE* out = pal_fopen(dst, "wb");
    if (out == NULL) {
        kqvm_native_os_error_capture(cpu);
        fclose(in);
        return 0;
    }
    uint8_t buf[65536];
    size_t n;
    int ok = 1;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            kqvm_native_os_error_capture(cpu);
            ok = 0;
            break;
        }
    }
    if (ok && ferror(in)) {
        kqvm_native_os_error_capture(cpu);
        ok = 0;
    }
    fclose(in);
    if (fclose(out) != 0 && ok) {
        kqvm_native_os_error_capture(cpu);
        ok = 0;
    }
    return ok && KQVM_FS_CAUSE(cpu, pal_fs_copy_mode(src, dst));
}

static int kqvm_native_fs_copy(kqvm_cpu_t* cpu) {
    char src[4096], dst[4096];
    size_t d0, d1;
    if (!kqvm_fs_read_path(cpu, 0, src, sizeof(src), &d0) || !kqvm_fs_read_path(cpu, d0, dst, sizeof(dst), &d1)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(kqvm_fs_copy_file(cpu, src, dst)));
    return 1;
}

/* ---- Directory listing ----------------------------------------------------- */

static int kqvm_native_fs_list_dir(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_os_error_begin(cpu);
    pal_dir_t* dir = pal_dir_open(path);
    if (dir == NULL) {
        kqvm_native_os_error_capture(cpu);
        kqvm_fs_write_string_result(cpu, d0, "");
        return 1;
    }
    size_t cap = 4096;
    size_t len = 0;
    char* joined = (char*)malloc(cap);
    const char* name;
    while ((name = pal_dir_next(dir)) != NULL) { /* "." and ".." never come back */
        size_t name_len = strlen(name);
        size_t needed = len + (len > 0 ? 1 : 0) + name_len + 1;
        if (needed > cap) {
            while (cap < needed) {
                cap *= 2;
            }
            joined = (char*)realloc(joined, cap);
        }
        if (len > 0) {
            joined[len++] = '\n';
        }
        memcpy(joined + len, name, name_len);
        len += name_len;
        joined[len] = '\0';
    }
    pal_dir_close(dir);
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, kqvm_cpu_alloc_string_result(cpu, joined, len)));
    free(joined);
    return 1;
}

/* ---- Working directory ------------------------------------------------------ */

static int kqvm_native_fs_cwd(kqvm_cpu_t* cpu) {
    char buf[4096];
    kqvm_fs_write_string_result(cpu, 0, pal_cwd(buf, sizeof(buf)) ? buf : "");
    return 1;
}

/* `fs_chdir` changes THIS WHOLE PROCESS's own current directory
 * (`chdir(2)` has no per-thread scope on POSIX) -- genuinely global,
 * shared mutable state no different in kind from `random`'s own
 * process-wide generator (cpu.h's own module-global-state doc comment)
 * or the environment variables `os_setenv` already mutates process-
 * wide. Not wrapped in the blocking-call mechanism: a single `chdir()`
 * syscall is bounded exactly like every other action above, no
 * different from `fs_rename`.
 */
static int kqvm_native_fs_chdir(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(KQVM_FS_CAUSE(cpu, pal_fs_chdir(path))));
    return 1;
}

/* ---- Metadata --------------------------------------------------------------- */

/* FileType ordinals -- MUST match `enum FileType { FILE, DIRECTORY,
 * SYMLINK, OTHER }`'s own declaration order in fs.kq.
 */
#define KQVM_FS_FT_FILE 0
#define KQVM_FS_FT_DIRECTORY 1
#define KQVM_FS_FT_SYMLINK 2
#define KQVM_FS_FT_OTHER 3

/* fs_metadata(path) -> "<file_type>|<size>|<modified_ns>|<utc_offset_ns>",
 * empty on failure -- packed rather than a struct on the native side,
 * parsed back in pure Koloq (fs.kq's own `metadata`). `lstat` (not
 * `stat`): does NOT follow the final symlink, so a link itself reports
 * SYMLINK rather than whatever it points at.
 */
static int kqvm_native_fs_metadata(kqvm_cpu_t* cpu) {
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    pal_file_info_t info;
    if (!KQVM_FS_CAUSE(cpu, pal_file_info(path, 0, &info))) {
        kqvm_fs_write_string_result(cpu, d0, "");
        return 1;
    }
    /* PAL_FILE_TYPE_* and FileType share their ordinals. */
    int file_type = info.type;
    int64_t utc_offset_ns = pal_time_utc_offset_ns();
    char packed[128];
    snprintf(packed, sizeof(packed), "%d|%lld|%lld|%lld", file_type, (long long)info.size,
              (long long)info.mtime_ns, (long long)utc_offset_ns);
    kqvm_fs_write_string_result(cpu, d0, packed);
    return 1;
}

/* ---- Symbolic links ---------------------------------------------------------- */

static int kqvm_native_fs_symlink(kqvm_cpu_t* cpu) {
    char target[4096], link[4096];
    size_t d0, d1;
    if (!kqvm_fs_read_path(cpu, 0, target, sizeof(target), &d0) ||
        !kqvm_fs_read_path(cpu, d0, link, sizeof(link), &d1)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(KQVM_FS_CAUSE(cpu, pal_fs_symlink(target, link))));
    return 1;
}

static int kqvm_native_fs_read_link(kqvm_cpu_t* cpu) {
    char link[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, link, sizeof(link), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    char target[4096];
    kqvm_fs_write_string_result(cpu, d0, KQVM_FS_CAUSE(cpu, pal_fs_readlink(link, target, sizeof(target))) ? target : "");
    return 1;
}

/* ---- Temporary files & directories -------------------------------------------
 * The name generation and the exclusive creation are platform knowledge
 * (mkstemps / mkdtemp on POSIX, an O_EXCL create or CreateDirectoryW over
 * OS-random names on Windows) and live in the PAL; what is
 * left here is the argument handling.
 */

/* fs_temp_dir's answer: TMPDIR, TEMP, TMP, then pal_fs_default_temp_dir.
 * With `dir` non-empty, `dir` itself. With `use_env` false the variables are
 * skipped: mkstemp / mkdtemp with no directory have always gone straight to
 * the platform default ("/tmp"), NOT to TMPDIR, even
 * when it is set: only fs_temp_dir reads the variables. */
static void kqvm_fs_resolve_temp_dir_raw(const char* dir, int use_env, char* out, size_t cap);

/* The directory without its trailing separators (TMPDIR is "/var/folders/.../T/" under macOS),
 * so that a name joined to it has one separator; a root ("/", "C:\") keeps its own. */
static void kqvm_fs_resolve_temp_dir(const char* dir, int use_env, char* out, size_t cap) {
    kqvm_fs_resolve_temp_dir_raw(dir, use_env, out, cap);
    size_t n = strlen(out);
    size_t keep = (n >= 3 && out[1] == ':') ? 3u : 1u;
    while (n > keep && (out[n - 1] == '/' || out[n - 1] == '\\')) {
        out[--n] = '\0';
    }
}

static void kqvm_fs_resolve_temp_dir_raw(const char* dir, int use_env, char* out, size_t cap) {
    if (dir[0] != '\0') {
        snprintf(out, cap, "%s", dir);
        return;
    }
    static const char* const vars[] = {"TMPDIR", "TEMP", "TMP"};
    size_t var_count = use_env ? sizeof(vars) / sizeof(vars[0]) : 0;
    for (size_t i = 0; i < var_count; i++) {
        char* v = pal_env_get(vars[i]);
        int usable = (v != NULL && v[0] != '\0');
        if (usable) {
            snprintf(out, cap, "%s", v);
        }
        pal_free(v);
        if (usable) {
            return;
        }
    }
    if (!pal_fs_default_temp_dir(out, cap)) {
        snprintf(out, cap, ".");
    }
}

static int kqvm_native_fs_temp_dir(kqvm_cpu_t* cpu) {
    char d[4096];
    kqvm_fs_resolve_temp_dir("", 1, d, sizeof(d));
    kqvm_fs_write_string_result(cpu, 0, d);
    return 1;
}

static int kqvm_native_fs_mkstemp(kqvm_cpu_t* cpu) {
    char dir[4096], prefix[256], suffix[256];
    size_t d0, d1, d2;
    if (!kqvm_fs_read_path(cpu, 0, dir, sizeof(dir), &d0) || !kqvm_fs_read_path(cpu, d0, prefix, sizeof(prefix), &d1) ||
        !kqvm_fs_read_path(cpu, d0 + d1, suffix, sizeof(suffix), &d2)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t delta = d0 + d1 + d2;
    char target_dir[4096];
    kqvm_fs_resolve_temp_dir(dir, 0, target_dir, sizeof(target_dir));

    char path[4096];
    kqvm_native_os_error_begin(cpu);
    FILE* fh = pal_fs_mkstemp(target_dir, prefix, suffix, path, sizeof(path)); /* "w+b", like io.file */
    if (fh == NULL) {
        kqvm_native_os_error_capture(cpu);
        kqvm_fs_write_string_result(cpu, delta, "");
        return 1;
    }
    int64_t handle = kqvm_io_register_open_file(fh);
    char result[4096 + 32];
    snprintf(result, sizeof(result), "%lld|%s", (long long)handle, path);
    kqvm_fs_write_string_result(cpu, delta, result);
    return 1;
}

static int kqvm_native_fs_mkdtemp(kqvm_cpu_t* cpu) {
    char dir[4096], prefix[256], suffix[256];
    size_t d0, d1, d2;
    if (!kqvm_fs_read_path(cpu, 0, dir, sizeof(dir), &d0) || !kqvm_fs_read_path(cpu, d0, prefix, sizeof(prefix), &d1) ||
        !kqvm_fs_read_path(cpu, d0 + d1, suffix, sizeof(suffix), &d2)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t delta = d0 + d1 + d2;
    char target_dir[4096];
    kqvm_fs_resolve_temp_dir(dir, 0, target_dir, sizeof(target_dir));

    char path[4096];
    kqvm_fs_write_string_result(cpu, delta,
                               KQVM_FS_CAUSE(cpu, pal_fs_mkdtemp(target_dir, prefix, suffix, path, sizeof(path))) ? path : "");
    return 1;
}

/* ---- File locks --------------------------------------------------------------
 * Advisory whole-file locks through the PAL (pal_fs_lock: flock(2) on POSIX,
 * per open file description; LockFileEx on Windows, per handle) -- either
 * way two separate opens of the same path, even from the same process,
 * contend exactly like two processes would, which is what lets `locks.kq`'s
 * own conformance program exercise real contention within a single process.
 * `g_kqvm_fs_locks`: handle -> held lock, mutex-guarded (the table only --
 * the OS lock itself is what serializes contending lockers, across
 * processes, not just within this one).
 */
static pal_mutex_t* g_kqvm_fs_locks_mutex = NULL;
static pal_file_lock_t** g_kqvm_fs_locks = NULL;
static size_t g_kqvm_fs_lock_count = 0;
static size_t g_kqvm_fs_lock_cap = 0;

void kqvm_fs_module_init(void) {
    if (g_kqvm_fs_locks_mutex == NULL) {
        g_kqvm_fs_locks_mutex = pal_mutex_create();
    }
}

void kqvm_fs_module_destroy(void) {
    for (size_t i = 0; i < g_kqvm_fs_lock_count; i++) {
        pal_fs_unlock(g_kqvm_fs_locks[i]); /* NULL (already unlocked) is ignored */
    }
    free(g_kqvm_fs_locks);
    g_kqvm_fs_locks = NULL;
    g_kqvm_fs_lock_count = 0;
    g_kqvm_fs_lock_cap = 0;
    pal_mutex_destroy(g_kqvm_fs_locks_mutex);
    g_kqvm_fs_locks_mutex = NULL;
}

/* Caller must hold g_kqvm_fs_locks_mutex. 1-based dense handle, never
 * reclaimed (an unlocked slot is set to NULL) -- same design point as
 * io_natives.c's own file-handle table.
 */
static int64_t kqvm_fs_lock_table_add_locked(pal_file_lock_t* lock) {
    if (g_kqvm_fs_lock_count == g_kqvm_fs_lock_cap) {
        size_t new_cap = (g_kqvm_fs_lock_cap == 0) ? 8 : g_kqvm_fs_lock_cap * 2;
        g_kqvm_fs_locks = (pal_file_lock_t**)realloc(g_kqvm_fs_locks, new_cap * sizeof(pal_file_lock_t*));
        g_kqvm_fs_lock_cap = new_cap;
    }
    g_kqvm_fs_locks[g_kqvm_fs_lock_count] = lock;
    g_kqvm_fs_lock_count++;
    return (int64_t)g_kqvm_fs_lock_count;
}

/* The native's three-way result from pal_fs_lock's: a handle (>= 1), -1 for
 * a real error, -2 when a non-blocking request found the lock held --
 * ordinary control flow (`fs.try_lock`'s own documented contract), never a
 * VM fault. */
static int64_t kqvm_fs_take_lock(const char* path, int exclusive, int blocking) {
    pal_file_lock_t* lock = NULL;
    int rc = pal_fs_lock(path, exclusive, blocking, &lock);
    if (rc == 0) {
        return -1;
    }
    if (rc < 0) {
        return -2;
    }
    pal_mutex_lock(g_kqvm_fs_locks_mutex);
    int64_t handle = kqvm_fs_lock_table_add_locked(lock);
    pal_mutex_unlock(g_kqvm_fs_locks_mutex);
    return handle;
}

typedef struct {
    char path[4096];
    int exclusive;
} kqvm_fs_lock_ctx_t;

/* A BLOCKING request, on a background thread (kqvm_cpu_blocking_start): the
 * lock call genuinely parks until another holder releases it. */
static kqvm_val_t kqvm_fs_lock_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    kqvm_fs_lock_ctx_t* ctx = (kqvm_fs_lock_ctx_t*)raw_ctx;
    *out_faulted = 0;
    (void)cpu;
    int64_t result = kqvm_fs_take_lock(ctx->path, ctx->exclusive, 1);
    pal_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_INT64, result);
}

static int kqvm_native_fs_lock(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_FS_LOCK)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    char path[4096];
    size_t d0;
    if (!kqvm_fs_read_path(cpu, 0, path, sizeof(path), &d0)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t d1, d2;
    kqvm_val_t exclusive_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t blocking_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;
    int exclusive = (exclusive_v.as.i64 != 0);

    if (blocking_v.as.i64 == 0) {
        /* Non-blocking: resolved synchronously right here -- bounded exactly
         * like every other fs action, no thread needed. */
        kqvm_native_os_error_begin(cpu);
        int64_t handle = kqvm_fs_take_lock(path, exclusive, 0);
        if (handle == -1) {
            kqvm_native_os_error_capture(cpu);
        }
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, handle));
        return 1;
    }

    kqvm_fs_lock_ctx_t* ctx = (kqvm_fs_lock_ctx_t*)pal_alloc(sizeof(kqvm_fs_lock_ctx_t));
    if (ctx == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    memcpy(ctx->path, path, sizeof(ctx->path));
    ctx->exclusive = exclusive;
    /* Blocking: genuinely may wait for another process -- the whole reason
     * this native needed kqvm_cpu_blocking_start to exist first. */
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_FS_LOCK, 1, delta, kqvm_fs_lock_work, ctx);
}

static int kqvm_native_fs_unlock(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    int64_t handle = handle_v.as.i64;

    pal_mutex_lock(g_kqvm_fs_locks_mutex);
    pal_file_lock_t* lock = NULL;
    if (handle >= 1 && handle <= (int64_t)g_kqvm_fs_lock_count) {
        lock = g_kqvm_fs_locks[handle - 1];
        g_kqvm_fs_locks[handle - 1] = NULL;
    }
    pal_mutex_unlock(g_kqvm_fs_locks_mutex);

    if (lock == NULL) {
        kqvm_native_write_stack(cpu, d0, kqvm_val_bool(0));
        return 1;
    }
    pal_fs_unlock(lock);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(1));
    return 1;
}

int kqvm_native_dispatch_fs(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_FS_EXISTS: return kqvm_native_fs_exists(cpu);
        case KQVM_NATIVE_ID_FS_METADATA: return kqvm_native_fs_metadata(cpu);
        case KQVM_NATIVE_ID_FS_REMOVE: return kqvm_native_fs_remove(cpu);
        case KQVM_NATIVE_ID_FS_RENAME: return kqvm_native_fs_rename(cpu);
        case KQVM_NATIVE_ID_FS_COPY: return kqvm_native_fs_copy(cpu);
        case KQVM_NATIVE_ID_FS_MKDIR: return kqvm_native_fs_mkdir(cpu);
        case KQVM_NATIVE_ID_FS_RMDIR: return kqvm_native_fs_rmdir(cpu);
        case KQVM_NATIVE_ID_FS_LIST_DIR: return kqvm_native_fs_list_dir(cpu);
        case KQVM_NATIVE_ID_FS_SYMLINK: return kqvm_native_fs_symlink(cpu);
        case KQVM_NATIVE_ID_FS_READ_LINK: return kqvm_native_fs_read_link(cpu);
        case KQVM_NATIVE_ID_FS_CWD: return kqvm_native_fs_cwd(cpu);
        case KQVM_NATIVE_ID_FS_CHDIR: return kqvm_native_fs_chdir(cpu);
        case KQVM_NATIVE_ID_FS_IS_FILE: return kqvm_native_fs_is_file(cpu);
        case KQVM_NATIVE_ID_FS_IS_DIR: return kqvm_native_fs_is_dir(cpu);
        case KQVM_NATIVE_ID_FS_IS_SYMLINK: return kqvm_native_fs_is_symlink(cpu);
        case KQVM_NATIVE_ID_FS_TEMP_DIR: return kqvm_native_fs_temp_dir(cpu);
        case KQVM_NATIVE_ID_FS_MKSTEMP: return kqvm_native_fs_mkstemp(cpu);
        case KQVM_NATIVE_ID_FS_MKDTEMP: return kqvm_native_fs_mkdtemp(cpu);
        case KQVM_NATIVE_ID_FS_LOCK: return kqvm_native_fs_lock(cpu);
        case KQVM_NATIVE_ID_FS_UNLOCK: return kqvm_native_fs_unlock(cpu);
        case KQVM_NATIVE_ID_FS_MKDIR_MODE: return kqvm_native_fs_mkdir_mode(cpu);
        case KQVM_NATIVE_ID_FS_REPLACE: return kqvm_native_fs_replace(cpu);
        case KQVM_NATIVE_ID_FS_IS_EXECUTABLE: return kqvm_native_fs_is_executable(cpu);
        case KQVM_NATIVE_ID_FS_MODE: return kqvm_native_fs_mode(cpu);
        case KQVM_NATIVE_ID_FS_SET_MODE: return kqvm_native_fs_set_mode(cpu);
        case KQVM_NATIVE_ID_FS_PRIVATE: return kqvm_native_fs_private(cpu);
#if KQVM_ENABLE_FS_WATCH
        case KQVM_NATIVE_ID_FS_WATCH_OPEN:
        case KQVM_NATIVE_ID_FS_WATCH_POLL:
        case KQVM_NATIVE_ID_FS_WATCH_CLOSE:
        case KQVM_NATIVE_ID_FS_WATCH_IS_OPEN:
            return kqvm_native_dispatch_fs_watch(cpu, native_id);
#endif
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_FS */
