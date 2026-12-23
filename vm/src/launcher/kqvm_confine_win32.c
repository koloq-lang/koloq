/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* kqvm-confine.exe -- starts `kqvm` confined, on Windows (doc/tools/spec/kqvm-confine.md).
 *
 *     kqvm-confine [--memory <size>] [--cpu <cores>] [--files <n>]
 *                 [--read <dir>]... [--temp <dir>] [--channel <socket>]
 *                 [--user <account>] [--check]
 *                 -- <kqvm> [kqvm's options] <program.kqx> [arguments]
 *
 * Windows has no exec: kqvm-confine creates `kqvm.exe` suspended, inside the confinement, checks
 * that it took, lets it run, waits for its end and gives back its exit status. Ctrl+C reaches
 * kqvm on the same console; kqvm-confine ignores it and waits. What it cannot apply it refuses
 * (KQVM-E401 to KQVM-E405, status 125), and it never starts kqvm without its confinement.
 *
 *   - A job object, which kqvm is created in: one process only (no child), killed when
 *     kqvm-confine ends whichever way, even before kqvm runs
 *     (`--memory`: the memory a process may commit; `--cpu`: a hard cap of processor time).
 *   - An AppContainer with no network capability: no network, the loopback included; no access
 *     to the user's files. Reading the `--read` trees and kqvm's own directory (kqvm.exe and its
 *     DLLs): each directory has a capability of its own, derived from its path, that an ACE on
 *     the directory grants; the container holds the capabilities of its launch's directories,
 *     and only those. A directory is named by its final path (junctions and links resolved,
 *     8.3 names made long), so that one directory has one capability. That ACE is set once
 *     and kept, so that a launch does not rewrite the security of a whole tree;
 *     `kqvm-confine --revoke <dir>` takes it back. Each kept grant has a record,
 *     %LOCALAPPDATA%\kqvm-confine\kept-<capability>.txt: its state, its path and the
 *     directory's file id. A grant stopped halfway is made again by the next launch; a grant
 *     whose directory was renamed or moved is found by its id and taken back. Writing the
 *     `--temp` tree, where TEMP, TMP and TMPDIR point: an ACE for the container's own SID,
 *     removed once kqvm has ended. The system's own directories (System32) are readable by
 *     every application container already.
 *   - The handles it passes on: the standard ones and the `--channel` socket, nothing else
 *     (PROC_THREAD_ATTRIBUTE_HANDLE_LIST).
 * The container's profile is deleted once kqvm has ended. Each launch writes the directory it
 * grants to its container to %LOCALAPPDATA%\kqvm-confine\<profile>.grants first: a launch that
 * finds the record of one whose process is gone (killed, the machine stopped) removes its ACEs
 * and its profile, so that none is left behind for long nor piles up.
 *
 * `--files` (Windows bounds no process's handles) and `--user` are refused (KQVM-E401).
 *
 * Standalone on purpose: no PAL, no VM code, only the system's own calls.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

#include "../../include/kqvm/begun_option.h"
#include <userenv.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CONFINE_REFUSED 125
#define CMD_MAX 32768 /* CreateProcess's own command-line limit, in characters */
#define MAX_READS 64
#define MAX_GRANTS (MAX_READS + 2)
#define MAX_CAPS (MAX_READS + 1)
#define PREFIX L"kqvm-confine-"
#define READ_RIGHTS (FILE_GENERIC_READ | FILE_GENERIC_EXECUTE)

/* ---- What this launch has made, undone on every way out ------------------------------------ */

static wchar_t g_profile[64];        /* the container's name, once made */
static PSID g_sid = NULL;            /* its SID */
static wchar_t g_record[MAX_PATH];   /* its .grants file, once written */
static wchar_t* g_granted[MAX_GRANTS];
static int g_granted_count = 0;
static SID_AND_ATTRIBUTES g_caps[MAX_CAPS]; /* the capabilities of the directories it reads */
static int g_cap_count = 0;
static wchar_t g_records[MAX_PATH];  /* %LOCALAPPDATA%\kqvm-confine, once made */

static DWORD set_ace(const wchar_t* path, PSID sid, DWORD mask, ACCESS_MODE mode) {
    PACL old_dacl = NULL, new_dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD r = GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old_dacl, NULL, &sd);
    if (r != ERROR_SUCCESS) {
        return r;
    }
    EXPLICIT_ACCESS_W ea;
    ZeroMemory(&ea, sizeof ea);
    ea.grfAccessPermissions = mask;
    ea.grfAccessMode = mode;
    ea.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    ea.Trustee.ptstrName = (LPWSTR)sid;
    r = SetEntriesInAclW(1, &ea, old_dacl, &new_dacl);
    if (r == ERROR_SUCCESS) {
        r = SetNamedSecurityInfoW((LPWSTR)path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, new_dacl, NULL);
    }
    LocalFree(new_dacl);
    LocalFree(sd);
    return r;
}

static void undo(void) {
    for (int i = 0; i < g_granted_count; i++) {
        (void)set_ace(g_granted[i], g_sid, 0, REVOKE_ACCESS);
    }
    g_granted_count = 0;
    if (g_sid != NULL) {
        FreeSid(g_sid);
        g_sid = NULL;
    }
    for (int i = 0; i < g_cap_count; i++) {
        LocalFree(g_caps[i].Sid);
    }
    g_cap_count = 0;
    if (g_profile[0] != L'\0') {
        (void)DeleteAppContainerProfile(g_profile);
        g_profile[0] = L'\0';
    }
    if (g_record[0] != L'\0') {
        (void)DeleteFileW(g_record);
        g_record[0] = L'\0';
    }
}

static void refuse(int code, const char* fmt, ...) {
    va_list ap;
    fprintf(stderr, "kqvm-confine: KQVM-E%d: ", code);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    undo();
    exit(CONFINE_REFUSED);
}

/* ---- The options ------------------------------------------------------------------------- */

typedef struct {
    const wchar_t* memory;
    const wchar_t* cpu;
    const wchar_t* files;
    const wchar_t* reads[MAX_READS];
    int read_count;
    const wchar_t* temp;
    const wchar_t* channel;
    const wchar_t* user;
    const wchar_t* revokes[MAX_READS];
    int revoke_count;
    int check;
    wchar_t** command; /* kqvm, then its arguments; NULL with --check alone */
    int command_count;
} confine_options_t;

/* The long options, `--check` included; all but it take a value. */
static const wchar_t* const LONG_OPTIONS[] = {
    L"--check", L"--memory", L"--cpu", L"--files", L"--read", L"--temp", L"--channel", L"--user", L"--revoke", NULL};

/* Whether `a` is one of the options that take a value. */
static int known_option(const wchar_t* a) {
    for (int i = 1; LONG_OPTIONS[i] != NULL; i++) {
        if (wcscmp(a, LONG_OPTIONS[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static void parse_options(int argc, wchar_t** argv, confine_options_t* o) {
    ZeroMemory(o, sizeof *o);
    int i = 1, dashes = 0;
    for (; i < argc; i++) {
        const wchar_t* a = argv[i];
        if (wcscmp(a, L"--") == 0) {
            i++;
            dashes = 1;
            break;
        }
        if (wcscmp(a, L"--check") == 0) {
            o->check = 1;
            continue;
        }
        if (wcsncmp(a, L"--", 2) != 0) {
            refuse(405, "`%ls` is not an option: the command comes after `--`", a);
        }
        if (!known_option(a)) {
            wchar_t begun[256];
            if (kqvm_begun_option_w(begun, sizeof begun / sizeof begun[0], a, LONG_OPTIONS) > 0) {
                refuse(405, "unknown option %ls: %ls", a, begun);
            }
            refuse(405, "unknown option %ls", a);
        }
        if (i + 1 >= argc) {
            refuse(405, "%ls needs a value", a);
        }
        const wchar_t* v = argv[++i];
        if (wcscmp(a, L"--memory") == 0) {
            o->memory = v;
        } else if (wcscmp(a, L"--cpu") == 0) {
            o->cpu = v;
        } else if (wcscmp(a, L"--files") == 0) {
            o->files = v;
        } else if (wcscmp(a, L"--read") == 0) {
            if (o->read_count == MAX_READS) {
                refuse(405, "more than 64 --read");
            }
            o->reads[o->read_count++] = v;
        } else if (wcscmp(a, L"--temp") == 0) {
            if (o->temp != NULL) {
                refuse(405, "--temp is given once");
            }
            o->temp = v;
        } else if (wcscmp(a, L"--channel") == 0) {
            o->channel = v;
        } else if (wcscmp(a, L"--user") == 0) {
            o->user = v;
        } else if (wcscmp(a, L"--revoke") == 0) {
            if (o->revoke_count == MAX_READS) {
                refuse(405, "more than 64 --revoke");
            }
            o->revokes[o->revoke_count++] = v;
        } else {
            refuse(405, "unknown option %ls", a);
        }
    }
    if (o->revoke_count > 0) {
        if (dashes || o->check || o->memory != NULL || o->cpu != NULL || o->files != NULL || o->read_count > 0 ||
            o->temp != NULL || o->channel != NULL || o->user != NULL) {
            refuse(405, "--revoke goes alone: it takes grants back and starts nothing");
        }
        return;
    }
    if (dashes) {
        if (i >= argc) {
            refuse(405, "no kqvm after `--`");
        }
        o->command = argv + i;
        o->command_count = argc - i;
    } else if (!o->check) {
        refuse(405, "`--` and the command to start are missing");
    }
}

/* "512M", "2G", "1048576": bytes; 0 when it is none. */
static unsigned long long parse_size(const wchar_t* v) {
    wchar_t* end = NULL;
    errno = 0;
    unsigned long long n = wcstoull(v, &end, 10);
    if (errno != 0 || end == v || v[0] == L'-') {
        return 0;
    }
    unsigned long long unit = 1;
    if (*end == L'K' || *end == L'k') unit = 1ULL << 10;
    else if (*end == L'M' || *end == L'm') unit = 1ULL << 20;
    else if (*end == L'G' || *end == L'g') unit = 1ULL << 30;
    else if (*end == L'T' || *end == L't') unit = 1ULL << 40;
    else if (*end != L'\0') return 0;
    if (unit != 1 && end[1] != L'\0') {
        return 0;
    }
    return n > ~0ULL / unit ? 0 : n * unit;
}

/* "0.5", "2": cores; 0 when it is none. */
static double parse_cores(const wchar_t* v) {
    wchar_t* end = NULL;
    errno = 0;
    double c = wcstod(v, &end);
    if (errno != 0 || end == v || *end != L'\0' || !(c >= 0.01) || c > 4096) {
        return 0;
    }
    return c;
}

/* A directory is handled by its final path in the system's form, "\\?\C:\dir" or
 * "\\?\UNC\server\share\dir", which takes every length; its plain form, "C:\dir" or
 * "\\server\share\dir", names its capability and is what a user is shown. */

/* `p`, a path in the system's form, made plain in place. */
static void plain_form(wchar_t* p) {
    if (wcsncmp(p, L"\\\\?\\UNC\\", 8) == 0) {
        memmove(p + 2, p + 8, (wcslen(p + 8) + 1) * sizeof(wchar_t));
    } else if (wcsncmp(p, L"\\\\?\\", 4) == 0 && p[4] != L'\0' && p[5] == L':') {
        memmove(p, p + 4, (wcslen(p + 4) + 1) * sizeof(wchar_t));
    }
    size_t len = wcslen(p);
    while (len > 3 && p[len - 1] == L'\\') {
        p[--len] = L'\0';
    }
    if (len == 3 && p[1] == L':' && p[2] == L'\\') {
        p[2] = L'\0';
    }
}

/* `p` (the system's form) as a user writes it: "C:\dir", "\\server\share\dir". Four buffers in
 * turn, so that one message may show a few. */
static const wchar_t* shown(const wchar_t* p) {
    if (wcsncmp(p, L"\\\\?\\", 4) == 0 && p[4] != L'\0' && p[5] == L':') {
        return p + 4;
    }
    if (wcsncmp(p, L"\\\\?\\UNC\\", 8) == 0) {
        static wchar_t buf[4][CMD_MAX];
        static int next = 0;
        wchar_t* out = buf[next];
        next = (next + 1) % 4;
        swprintf(out, CMD_MAX, L"\\\\%ls", p + 8);
        return out;
    }
    return p;
}

/* `p` (the system's form), its last backslashes taken off but a drive's own. */
static void trim_form(wchar_t* p) {
    size_t len = wcslen(p);
    while (len > 0 && p[len - 1] == L'\\' && !(len == 7 && p[5] == L':')) {
        p[--len] = L'\0';
    }
}

/* Whether `p` (the system's form or plain) is a drive's root: "C:", "\\server\share", a volume. */
static int drive_root(const wchar_t* p) {
    static wchar_t plain[CMD_MAX];
    if (wcslen(p) >= CMD_MAX) {
        return 0;
    }
    wcscpy_s(plain, CMD_MAX, p);
    plain_form(plain);
    if (plain[0] != L'\0' && plain[1] == L':') {
        return plain[2] == L'\0';
    }
    if (plain[0] == L'\\' && plain[1] == L'\\') {
        const wchar_t* rest = plain + 2;
        if (wcsncmp(rest, L"?\\", 2) == 0 || wcsncmp(rest, L".\\", 2) == 0) {
            return wcschr(rest + 2, L'\\') == NULL; /* \\?\Volume{...} */
        }
        const wchar_t* share = wcschr(rest, L'\\');
        return share == NULL || wcschr(share + 1, L'\\') == NULL;
    }
    return 0;
}

/* The final path of the directory open as `h`, in the system's form: junctions and symbolic
 * links resolved, 8.3 names made long, the case its names have on the disk. NULL, with the
 * error set, when it cannot be read. */
static wchar_t* final_of(HANDLE h) {
    wchar_t* out = (wchar_t*)malloc(CMD_MAX * sizeof(wchar_t));
    if (out == NULL) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    DWORD n = GetFinalPathNameByHandleW(h, out, CMD_MAX, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n == 0 || n >= CMD_MAX) {
        DWORD e = n == 0 ? GetLastError() : ERROR_FILENAME_EXCED_RANGE;
        free(out);
        SetLastError(e);
        return NULL;
    }
    trim_form(out);
    return out;
}

static HANDLE open_directory(const wchar_t* path, DWORD share) {
    return CreateFileW(path, FILE_READ_ATTRIBUTES, share, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

/* The final path of the directory `full`; NULL, with the error set, when it cannot be opened. */
static wchar_t* final_path(const wchar_t* full) {
    HANDLE h = open_directory(full, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    if (h == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    wchar_t* out = final_of(h);
    DWORD e = GetLastError();
    CloseHandle(h);
    SetLastError(e);
    return out;
}

/* `dir` as its final path, which must be a directory, and not a drive's root under any of its
 * names; refused (KQVM-E405) otherwise. Freed by no one: it lives as long as the process. */
static wchar_t* full_directory(const char* opt, const wchar_t* dir) {
    wchar_t* full = (wchar_t*)malloc(CMD_MAX * sizeof(wchar_t));
    DWORD n = full != NULL ? GetFullPathNameW(dir, CMD_MAX, full, NULL) : 0;
    DWORD attrs = n > 0 && n < CMD_MAX ? GetFileAttributesW(full) : INVALID_FILE_ATTRIBUTES;
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        refuse(405, "%s %ls: not a directory", opt, dir);
    }
    wchar_t* real = final_path(full);
    if (real == NULL) {
        refuse(403, "%s %ls: the directory cannot be opened (Windows error %lu)", opt, dir, GetLastError());
    }
    free(full);
    if (drive_root(real)) {
        refuse(405, "%s %ls: a drive's root is not a directory the confinement grants", opt, dir);
    }
    return real;
}

/* A directory's identity, which a rename keeps: its volume and its file id, 128 bits (ReFS
 * gives ids NTFS's 64 bits cannot hold). */
typedef struct {
    unsigned long long volume;
    unsigned char id[16];
} dir_id_t;

static int same_id(const dir_id_t* a, const dir_id_t* b) {
    return a->volume == b->volume && memcmp(a->id, b->id, 16) == 0;
}

/* The identity of the directory open as `h`; 0, with the error set, when it cannot be read. */
static int id_of(HANDLE h, dir_id_t* id) {
    FILE_ID_INFO info;
    if (GetFileInformationByHandleEx(h, FileIdInfo, &info, sizeof info)) {
        id->volume = info.VolumeSerialNumber;
        memcpy(id->id, info.FileId.Identifier, 16);
        return 1;
    }
    BY_HANDLE_FILE_INFORMATION old; /* a file system without FileIdInfo */
    if (!GetFileInformationByHandle(h, &old)) {
        return 0;
    }
    ZeroMemory(id, sizeof *id);
    id->volume = old.dwVolumeSerialNumber;
    unsigned long long index = ((unsigned long long)old.nFileIndexHigh << 32) | old.nFileIndexLow;
    memcpy(id->id, &index, sizeof index);
    return 1;
}

/* The identity of the directory at `path`; 0, with the error set, when it cannot be opened. */
static int directory_id(const wchar_t* path, dir_id_t* id) {
    HANDLE h = open_directory(path, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    int ok = id_of(h, id);
    DWORD e = GetLastError();
    CloseHandle(h);
    SetLastError(e);
    return ok;
}

/* The directory at `path` held open while it is granted, shared for reading and writing but not
 * for deleting: it can be neither renamed nor removed, nor its parents renamed, until the
 * handle is closed. Its identity in `id`. INVALID_HANDLE_VALUE, with the error set, otherwise. */
static HANDLE hold_directory(const wchar_t* path, dir_id_t* id) {
    /* FILE_LIST_DIRECTORY: a handle with no data access is left out of the sharing check, and
     * would not keep the directory itself from being renamed */
    HANDLE h = CreateFileW(path, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h != INVALID_HANDLE_VALUE && !id_of(h, id)) {
        DWORD e = GetLastError();
        CloseHandle(h);
        SetLastError(e);
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

/* Whether the directory held as `h` is still the one at `path`: its final path the same. */
static int held_at(HANDLE h, const wchar_t* path) {
    wchar_t* now = final_of(h);
    int same = now != NULL && _wcsicmp(now, path) == 0;
    free(now);
    return same;
}

/* Where the directory `id`, once at `was`, is now: its final path in `out`, 0 when it is gone.
 * Found by its id, which only a local NTFS or ReFS volume opens: on a share, or once moved to
 * another volume, a directory is not found again. */
static int directory_now(const wchar_t* was, const dir_id_t* id, wchar_t* out, DWORD cap) {
    wchar_t volume[MAX_PATH];
    if (!GetVolumePathNameW(was, volume, MAX_PATH)) {
        return 0;
    }
    HANDLE hv = open_directory(volume, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    if (hv == INVALID_HANDLE_VALUE) {
        return 0;
    }
    FILE_ID_DESCRIPTOR d;
    ZeroMemory(&d, sizeof d);
    d.dwSize = sizeof d;
    d.Type = ExtendedFileIdType;
    memcpy(d.ExtendedFileId.Identifier, id->id, 16);
    HANDLE h = OpenFileById(hv, &d, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                            FILE_FLAG_BACKUP_SEMANTICS);
    CloseHandle(hv);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    dir_id_t now;
    DWORD attrs = 0;
    FILE_BASIC_INFO basic;
    if (GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof basic)) {
        attrs = basic.FileAttributes;
    }
    int found = 0;
    if (id_of(h, &now) && same_id(&now, id) && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        wchar_t* path = final_of(h);
        if (path != NULL && wcslen(path) < cap) {
            wcscpy_s(out, cap, path);
            found = 1;
        }
        free(path);
    }
    CloseHandle(h);
    return found;
}

/* ---- The command line kqvm receives -------------------------------------------------------- */

static int append(wchar_t* buf, size_t* len, const wchar_t* s, size_t n) {
    if (*len + n + 1 > CMD_MAX) {
        return 0;
    }
    wmemcpy(buf + *len, s, n);
    *len += n;
    buf[*len] = L'\0';
    return 1;
}

/* `arg` quoted so that the C runtime's parsing (CommandLineToArgvW) gives it back as it was. */
static int append_arg(wchar_t* buf, size_t* len, const wchar_t* arg) {
    if (*len > 0 && !append(buf, len, L" ", 1)) {
        return 0;
    }
    if (arg[0] != L'\0' && wcspbrk(arg, L" \t\n\v\"") == NULL) {
        return append(buf, len, arg, wcslen(arg));
    }
    if (!append(buf, len, L"\"", 1)) {
        return 0;
    }
    for (const wchar_t* p = arg;; p++) {
        size_t slashes = 0;
        while (*p == L'\\') {
            p++;
            slashes++;
        }
        size_t times = *p == L'\0' ? slashes * 2 : *p == L'"' ? slashes * 2 + 1 : slashes;
        for (size_t k = 0; k < times; k++) {
            if (!append(buf, len, L"\\", 1)) {
                return 0;
            }
        }
        if (*p == L'\0') {
            break;
        }
        if (!append(buf, len, p, 1)) {
            return 0;
        }
    }
    return append(buf, len, L"\"", 1);
}

/* ---- What a launch leaves, and what the next one cleans ------------------------------------ */

static int record_directory(wchar_t* out, size_t cap) {
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH || swprintf(out, cap, L"%ls\\kqvm-confine", base) < 0) {
        return 0;
    }
    (void)CreateDirectoryW(out, NULL);
    DWORD attrs = GetFileAttributesW(out);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return 0;
    }
    wcscpy_s(g_records, MAX_PATH, out);
    return 1;
}

/* Whether the process `pid` that started at `created` (a FILETIME, as 64 bits) still runs. */
static int alive(DWORD pid, unsigned long long created) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h == NULL) {
        return GetLastError() == ERROR_ACCESS_DENIED; /* someone else's: not ours to clean */
    }
    FILETIME c, e, k, u;
    DWORD code = 0;
    int running = GetProcessTimes(h, &c, &e, &k, &u) && GetExitCodeProcess(h, &code) && code == STILL_ACTIVE &&
                  (((unsigned long long)c.dwHighDateTime << 32) | c.dwLowDateTime) == created;
    CloseHandle(h);
    return running;
}

/* The containers of launches whose kqvm-confine is gone: their ACEs removed, their profiles
 * deleted, their records too. */
static void clean_stale(const wchar_t* dir) {
    wchar_t pattern[MAX_PATH];
    swprintf(pattern, MAX_PATH, L"%ls\\" PREFIX L"*.grants", dir);
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        wchar_t name[64];
        unsigned long pid = 0;
        unsigned long long created = 0;
        if (swscanf(fd.cFileName, PREFIX L"%lu-%llx.grants", &pid, &created) != 2 ||
            swprintf(name, 64, PREFIX L"%lu-%llx", pid, created) < 0 || alive((DWORD)pid, created)) {
            continue;
        }
        wchar_t record[MAX_PATH];
        swprintf(record, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
        PSID sid = NULL;
        if (SUCCEEDED(DeriveAppContainerSidFromAppContainerName(name, &sid))) {
            FILE* f = _wfopen(record, L"r, ccs=UTF-8");
            wchar_t line[CMD_MAX];
            while (f != NULL && fgetws(line, CMD_MAX, f) != NULL) {
                line[wcscspn(line, L"\r\n")] = L'\0';
                if (line[0] != L'\0') {
                    (void)set_ace(line, sid, 0, REVOKE_ACCESS);
                }
            }
            if (f != NULL) {
                fclose(f);
            }
            FreeSid(sid);
        }
        (void)DeleteAppContainerProfile(name);
        (void)DeleteFileW(record);
    } while (FindNextFileW(find, &fd));
    FindClose(find);
}

/* `path` written to the record first, then granted `mask`: a launch stopped between the two
 * leaves a line the next one revokes for nothing. */
static void grant(FILE* record, const wchar_t* path, DWORD mask, const char* why) {
    if (fwprintf(record, L"%ls\n", path) < 0 || fflush(record) != 0) {
        refuse(403, "cannot record the directories it grants (%ls)", g_record);
    }
    dir_id_t id, after;
    HANDLE hold = hold_directory(path, &id);
    if (hold == INVALID_HANDLE_VALUE) {
        refuse(403, "%s %ls: the directory cannot be held while it is granted (Windows error %lu)", why, shown(path), GetLastError());
    }
    if (!held_at(hold, path)) {
        CloseHandle(hold);
        refuse(403, "%s %ls: another directory took its path before it was held", why, shown(path));
    }
    DWORD r = set_ace(path, g_sid, mask, GRANT_ACCESS);
    g_granted[g_granted_count++] = (wchar_t*)path; /* undone on any way out, even half made */
    int still = r == ERROR_SUCCESS && directory_id(path, &after) && same_id(&id, &after);
    CloseHandle(hold);
    if (r != ERROR_SUCCESS) {
        refuse(403, "%s %ls: the container cannot be given access (Windows error %lu)", why, shown(path), (unsigned long)r);
    }
    if (!still) {
        refuse(403, "%s %ls: another directory took its path while it was granted", why, shown(path));
    }
}

/* ---- The capability of a directory it reads ----------------------------------------------- */

typedef BOOL(WINAPI* derive_capability_fn)(LPCWSTR, PSID**, DWORD*, PSID**, DWORD*);

static derive_capability_fn derive_capability(void) {
    static derive_capability_fn derive = NULL;
    if (derive == NULL) {
        HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
        derive = kb != NULL ? (derive_capability_fn)(void (*)(void))GetProcAddress(kb, "DeriveCapabilitySidsFromName") : NULL;
    }
    return derive;
}

static DWORD g_derive_error = 0; /* the Windows error of the last refused derivation */

/* The capability SID of the directory `path` (a final path), in `cap`: derived from its plain
 * form, upper-cased so that one directory has one capability whatever the case it is written
 * in. Freed with LocalFree. 0 when derived; else 401 (this Windows cannot, before Windows 10
 * 1607), 405 (a path too long for a capability's name) or 403 (Windows refused). */
static int directory_capability(const wchar_t* path, PSID* cap) {
    derive_capability_fn derive = derive_capability();
    *cap = NULL;
    if (derive == NULL) {
        return 401;
    }
    static wchar_t plain[CMD_MAX];
    static wchar_t name[CMD_MAX + 32];
    if (wcslen(path) >= CMD_MAX) {
        return 405;
    }
    wcscpy_s(plain, CMD_MAX, path);
    plain_form(plain);
    /* a name is a UNICODE_STRING: 32,767 characters at most */
    if (wcslen(plain) + wcslen(L"kqvm-confine read ") > 32767) {
        return 405;
    }
    swprintf(name, CMD_MAX + 32, L"kqvm-confine read %ls", plain);
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, name, -1, name, CMD_MAX + 32, NULL, NULL, 0) == 0) {
        g_derive_error = GetLastError();
        return 403;
    }
    PSID* groups = NULL;
    PSID* caps = NULL;
    DWORD group_count = 0, cap_count = 0;
    if (!derive(name, &groups, &group_count, &caps, &cap_count) || cap_count < 1) {
        g_derive_error = GetLastError();
        return 403;
    }
    *cap = caps[0];
    for (DWORD i = 0; i < group_count; i++) {
        LocalFree(groups[i]);
    }
    for (DWORD i = 1; i < cap_count; i++) {
        LocalFree(caps[i]);
    }
    LocalFree(groups);
    LocalFree(caps);
    return 0;
}

/* The capability of `path`, or the refusal that says why there is none. */
static PSID capability_of(const char* why, const wchar_t* path) {
    PSID cap = NULL;
    int r = directory_capability(path, &cap);
    if (r == 401) {
        refuse(401, "%s %ls: this Windows cannot derive a directory's capability (Windows 10 1607 or later)", why, shown(path));
    } else if (r == 405) {
        refuse(405, "%s %ls: the path is too long to name a capability", why, shown(path));
    } else if (r != 0) {
        refuse(403, "%s %ls: Windows refused the directory's capability (Windows error %lu)", why, shown(path),
               (unsigned long)g_derive_error);
    }
    return cap;
}

/* Whether the DACL of `path` holds an ACE of its own (not inherited) for `sid` that its
 * contents inherit, with every right of `mask` (0: any ACE for `sid`, inherited or not).
 * -1 when the DACL cannot be read. */
static int has_ace(const wchar_t* path, PSID sid, DWORD mask) {
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd) != ERROR_SUCCESS) {
        return -1;
    }
    const BYTE inherit = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
    int found = 0;
    for (DWORD i = 0; dacl != NULL && i < dacl->AceCount && !found; i++) {
        ACE_HEADER* h = NULL;
        if (!GetAce(dacl, i, (void**)&h) || h->AceType != ACCESS_ALLOWED_ACE_TYPE) {
            continue;
        }
        ACCESS_ALLOWED_ACE* ace = (ACCESS_ALLOWED_ACE*)h;
        if (!EqualSid((PSID)&ace->SidStart, sid)) {
            continue;
        }
        found = mask == 0 || ((h->AceFlags & INHERITED_ACE) == 0 && (h->AceFlags & inherit) == inherit &&
                              (h->AceFlags & INHERIT_ONLY_ACE) == 0 && (ace->Mask & mask) == mask);
    }
    LocalFree(sd);
    return found;
}

/* ---- The record of a kept grant ------------------------------------------------------------ */

enum { KEPT_NONE, KEPT_GRANTING, KEPT_GRANTED };

typedef struct {
    int state;
    wchar_t path[CMD_MAX]; /* the system's form */
    dir_id_t id;
} kept_t;

/* The record's file of the capability `cap`, in `out`: 0 when it cannot be named. */
static int kept_file(PSID cap, wchar_t* out, size_t len) {
    wchar_t* text = NULL;
    if (g_records[0] == L'\0' || !ConvertSidToStringSidW(cap, &text)) {
        return 0;
    }
    int n = swprintf(out, len, L"%ls\\kept-%ls.txt", g_records, text);
    LocalFree(text);
    return n > 0;
}

/* The record in `file`: its state (KEPT_NONE when there is none, or it is torn). */
static int read_kept(const wchar_t* file, kept_t* k) {
    k->state = KEPT_NONE;
    FILE* f = _wfopen(file, L"r, ccs=UTF-8");
    if (f == NULL) {
        return KEPT_NONE;
    }
    wchar_t state[32], ids[96], hex[40];
    if (fgetws(state, 32, f) != NULL && fgetws(k->path, CMD_MAX, f) != NULL && fgetws(ids, 96, f) != NULL &&
        swscanf(ids, L"%llx %32[0-9a-f]", &k->id.volume, hex) == 2 && wcslen(hex) == 32) {
        for (int i = 0; i < 16; i++) {
            unsigned int b = 0;
            swscanf(hex + 2 * i, L"%2x", &b);
            k->id.id[i] = (unsigned char)b;
        }
        k->path[wcscspn(k->path, L"\r\n")] = L'\0';
        k->state = wcsncmp(state, L"granted\n", 8) == 0 ? KEPT_GRANTED : wcsncmp(state, L"granting\n", 9) == 0 ? KEPT_GRANTING : KEPT_NONE;
    }
    fclose(f);
    return k->state;
}

/* The record written whole or not at all: a file beside it, flushed to the disk, then put in
 * its place. */
static int write_kept(const wchar_t* file, const wchar_t* state, const wchar_t* path, const dir_id_t* id) {
    static wchar_t text[CMD_MAX + 128];
    static char utf8[(CMD_MAX + 128) * 3];
    wchar_t hex[33], tmp[MAX_PATH];
    for (int i = 0; i < 16; i++) {
        swprintf(hex + 2 * i, 3, L"%02x", id->id[i]);
    }
    if (swprintf(text, CMD_MAX + 128, L"%ls\n%ls\n%016llx %ls\n", state, path, id->volume, hex) < 0 ||
        swprintf(tmp, MAX_PATH, L"%ls.new", file) < 0) {
        return 0;
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, (int)sizeof utf8, NULL, NULL);
    if (n <= 1) {
        return 0;
    }
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    DWORD wrote = 0;
    int ok = WriteFile(h, utf8, (DWORD)(n - 1), &wrote, NULL) && wrote == (DWORD)(n - 1) && FlushFileBuffers(h);
    CloseHandle(h);
    ok = ok && MoveFileExW(tmp, file, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) {
        (void)DeleteFileW(tmp);
    }
    return ok;
}

/* The container is given reading `path`'s tree through the directory's capability: granted
 * by an ACE the first time, kept for the next launches. The record says "granting" while the
 * ACE spreads over the tree, "granted" once it has: a launch stopped halfway, or a grant that
 * failed inside the tree, leaves a grant the next launch makes again. (A file of the tree this
 * account cannot change is passed over by Windows, which says nothing: it stays unreadable from
 * the container.) A grant
 * kept for another directory once at that path, renamed or moved since, is taken back from it
 * first: its capability no longer names it. The directory is held open while it is granted, so
 * that the ACE goes on the directory whose identity is recorded. */
static void grant_kept(const wchar_t* path, const char* why) {
    PSID cap = capability_of(why, path);
    for (int i = 0; i < g_cap_count; i++) {
        if (EqualSid(g_caps[i].Sid, cap)) {
            LocalFree(cap); /* the same directory twice */
            return;
        }
    }
    g_caps[g_cap_count].Sid = cap; /* freed by undo() from here on */
    g_caps[g_cap_count].Attributes = SE_GROUP_ENABLED;
    g_cap_count++;
    dir_id_t id, after;
    wchar_t file[MAX_PATH];
    HANDLE hold = hold_directory(path, &id);
    if (hold == INVALID_HANDLE_VALUE) {
        refuse(403, "%s %ls: the directory cannot be held while it is granted (Windows error %lu)", why, shown(path), GetLastError());
    }
    if (!held_at(hold, path)) {
        CloseHandle(hold);
        refuse(403, "%s %ls: another directory took its path before it was held", why, shown(path));
    }
    if (!kept_file(cap, file, MAX_PATH)) {
        CloseHandle(hold);
        refuse(403, "%s %ls: no record of its kept grant can be named", why, shown(path));
    }
    static kept_t k;
    int state = read_kept(file, &k);
    int same = state != KEPT_NONE && same_id(&k.id, &id);
    /* the file rights themselves, not GENERIC_*: one ACE, which is what has_ace finds again */
    if (same && state == KEPT_GRANTED && has_ace(path, cap, READ_RIGHTS) == 1) {
        CloseHandle(hold);
        return;
    }
    if (state != KEPT_NONE && !same) {
        static wchar_t now[CMD_MAX];
        if (directory_now(k.path, &k.id, now, CMD_MAX)) {
            DWORD r = set_ace(now, cap, 0, REVOKE_ACCESS);
            if (r != ERROR_SUCCESS) {
                CloseHandle(hold);
                refuse(403, "%s %ls: its kept grant followed the directory to %ls and cannot be taken back (Windows error %lu)",
                       why, shown(path), shown(now), (unsigned long)r);
            }
            fprintf(stderr, "kqvm-confine: %ls: the grant kept for this path is taken back from %ls, renamed or moved since\n",
                    shown(path), shown(now));
        } else {
            /* removed, or out of reach of its id (a share, another volume): whether it still
             * holds the grant cannot be told, and its record is not written over */
            CloseHandle(hold);
            refuse(403,
                   "%s %ls: its kept grant was made for another directory at this path, which cannot be found (removed, or "
                   "moved where its id is not opened: a share, another volume); if it still exists, `kqvm-confine --revoke` "
                   "of where it is takes the grant back; then `kqvm-confine --revoke %ls` forgets that grant",
                   why, shown(path), shown(path));
        }
    }
    if (!write_kept(file, L"granting", path, &id)) {
        CloseHandle(hold);
        refuse(403, "%s %ls: cannot record its grant (%ls)", why, shown(path), file);
    }
    DWORD r = set_ace(path, cap, READ_RIGHTS, GRANT_ACCESS);
    if (r != ERROR_SUCCESS) {
        /* refused at the directory itself: nothing changed. Inside its tree: the directory and
         * part of the tree have it, and the record stays "granting" for the next launch */
        int inside = has_ace(path, cap, READ_RIGHTS) == 1;
        if (!inside && state == KEPT_NONE) {
            (void)DeleteFileW(file);
        }
        CloseHandle(hold);
        if (inside) {
            refuse(403,
                   "%s %ls: Windows failed after the directory itself had the ACE (Windows error %lu): its tree may have it "
                   "in part; the record says \"granting\", and the next launch makes the grant again",
                   why, shown(path), (unsigned long)r);
        }
        refuse(403, "%s %ls: the container cannot be given access (Windows error %lu)", why, shown(path), (unsigned long)r);
    }
    if (!directory_id(path, &after) || !same_id(&id, &after)) {
        (void)set_ace(path, cap, 0, REVOKE_ACCESS);
        CloseHandle(hold);
        refuse(403, "%s %ls: another directory took its path while it was granted", why, shown(path));
    }
    CloseHandle(hold);
    if (!write_kept(file, L"granted", path, &id)) {
        refuse(403, "%s %ls: cannot record its grant (%ls)", why, shown(path), file);
    }
}

/* The capability `cap` taken back from `dir` and its tree, even when `dir` has lost its ACE:
 * what a revocation stopped halfway left on the tree goes too. */
static void revoke_one(const wchar_t* dir, PSID cap) {
    DWORD r = set_ace(dir, cap, 0, REVOKE_ACCESS);
    if (r != ERROR_SUCCESS) {
        refuse(403, "--revoke %ls: the grant cannot be taken back (Windows error %lu)", shown(dir), (unsigned long)r);
    }
}

/* Each record of a kept grant whose directory is `id` and whose capability is not `except`:
 * its grant taken back from `dir`, its record removed. How many. */
static int revoke_earlier_names(const dir_id_t* id, PSID except, const wchar_t* dir) {
    wchar_t pattern[MAX_PATH];
    swprintf(pattern, MAX_PATH, L"%ls\\kept-*.txt", g_records);
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return 0;
    }
    static kept_t k;
    int count = 0;
    do {
        wchar_t file[MAX_PATH], sid_text[256];
        PSID sid = NULL;
        swprintf(file, MAX_PATH, L"%ls\\%ls", g_records, fd.cFileName);
        if (swscanf(fd.cFileName, L"kept-%255[^.].txt", sid_text) == 1 && read_kept(file, &k) != KEPT_NONE &&
            same_id(&k.id, id) && ConvertStringSidToSidW(sid_text, &sid)) {
            if (!EqualSid(sid, except)) {
                revoke_one(dir, sid);
                (void)DeleteFileW(file);
                printf("kqvm-confine: %ls: revoked, granted as %ls\n", shown(dir), shown(k.path));
                count++;
            }
            LocalFree(sid);
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return count;
}

/* `full` (an absolute path, plain) in the system's form, in `out`. */
static void system_form(const wchar_t* full, wchar_t* out, size_t cap) {
    if (wcsncmp(full, L"\\\\?\\", 4) == 0) {
        swprintf(out, cap, L"%ls", full);
    } else if (full[0] == L'\\' && full[1] == L'\\') {
        swprintf(out, cap, L"\\\\?\\UNC\\%ls", full + 2);
    } else {
        swprintf(out, cap, L"\\\\?\\%ls", full);
    }
    trim_form(out);
}

/* --revoke: the ACE of each directory's capability removed, from the directory and its tree;
 * the grants kept for it under an earlier name too. A record of this path whose directory is
 * another one -- renamed or moved, a new one made at its name -- has its grant taken back from
 * where that directory went. A record goes once its tree is clean, so that a revocation stopped
 * halfway is done by the next. A directory that is no longer there forgets its record, and its
 * grant is taken back from where it went, if it was moved. */
static int revoke_all(const confine_options_t* o) {
    if (!record_directory(g_records, MAX_PATH)) {
        refuse(403, "no directory for the records of the kept grants (%%LOCALAPPDATA%%\\kqvm-confine)");
    }
    static kept_t k;
    static wchar_t now[CMD_MAX], full[CMD_MAX], sys[CMD_MAX + 8];
    for (int i = 0; i < o->revoke_count; i++) {
        DWORD n = GetFullPathNameW(o->revokes[i], CMD_MAX, full, NULL);
        DWORD attrs = n > 0 && n < CMD_MAX ? GetFileAttributesW(full) : INVALID_FILE_ATTRIBUTES;
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            if (n == 0 || n >= CMD_MAX) {
                refuse(405, "--revoke %ls: not a directory", o->revokes[i]);
            }
            system_form(full, sys, CMD_MAX + 8);
            PSID cap = capability_of("--revoke", sys);
            wchar_t file[MAX_PATH];
            if (!kept_file(cap, file, MAX_PATH) || read_kept(file, &k) == KEPT_NONE) {
                LocalFree(cap);
                refuse(405, "--revoke %ls: not a directory, nor one with a kept grant", o->revokes[i]);
            }
            if (directory_now(k.path, &k.id, now, CMD_MAX)) {
                revoke_one(now, cap);
                printf("kqvm-confine: %ls: revoked, from %ls where it went\n", shown(sys), shown(now));
            } else {
                printf("kqvm-confine: %ls: no longer there, and the directory granted there cannot be found (removed, or "
                       "moved to a share or another volume): its record forgotten; if that directory still exists, its ACE "
                       "stays until `--revoke` of where it is\n",
                       shown(sys));
            }
            (void)DeleteFileW(file);
            LocalFree(cap);
            continue;
        }
        wchar_t* dir = full_directory("--revoke", o->revokes[i]);
        PSID cap = capability_of("--revoke", dir);
        dir_id_t id;
        if (!directory_id(dir, &id)) {
            refuse(403, "--revoke %ls: the directory cannot be opened (Windows error %lu)", shown(dir), GetLastError());
        }
        wchar_t file[MAX_PATH];
        int recorded = kept_file(cap, file, MAX_PATH) && read_kept(file, &k) != KEPT_NONE;
        int elsewhere = recorded && !same_id(&k.id, &id);
        if (elsewhere) {
            /* the directory granted at this path is another one, gone from it */
            if (directory_now(k.path, &k.id, now, CMD_MAX)) {
                revoke_one(now, cap);
                printf("kqvm-confine: %ls: revoked from %ls, the directory granted at this path, moved since\n", shown(dir),
                       shown(now));
            } else {
                printf("kqvm-confine: %ls: the directory granted at this path cannot be found (removed, or moved to a share "
                       "or another volume): its record forgotten; if it still exists, its ACE stays until `--revoke` of where "
                       "it is\n",
                       shown(dir));
            }
        }
        int had = (recorded && !elsewhere) || has_ace(dir, cap, 0) == 1;
        revoke_one(dir, cap);
        if (recorded) {
            (void)DeleteFileW(file);
        }
        int earlier = revoke_earlier_names(&id, cap, dir);
        if (had) {
            printf("kqvm-confine: %ls: revoked\n", shown(dir));
        } else if (!elsewhere && earlier == 0) {
            printf("kqvm-confine: %ls: not granted\n", shown(dir));
        }
        LocalFree(cap);
    }
    return 0;
}

/* The kept grants, as --check lists them. */
static void print_kept(void) {
    if (!record_directory(g_records, MAX_PATH)) {
        return;
    }
    wchar_t pattern[MAX_PATH];
    swprintf(pattern, MAX_PATH, L"%ls\\kept-*.txt", g_records);
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return;
    }
    printf("  kept grants (`kqvm-confine --revoke <dir>` takes one back):\n");
    static kept_t k;
    static wchar_t now[CMD_MAX];
    do {
        wchar_t file[MAX_PATH];
        swprintf(file, MAX_PATH, L"%ls\\%ls", g_records, fd.cFileName);
        int state = read_kept(file, &k);
        if (state == KEPT_NONE) {
            continue;
        }
        dir_id_t id;
        int here = directory_id(k.path, &id) && same_id(&id, &k.id);
        const char* halfway = state == KEPT_GRANTING ? "stopped halfway; " : "";
        if (here) {
            printf("    %ls%s\n", shown(k.path), state == KEPT_GRANTING ? "  (stopped halfway: the next launch grants it again)" : "");
        } else if (directory_now(k.path, &k.id, now, CMD_MAX)) {
            printf("    %ls  (%snow %ls: renamed or moved; `--revoke` it there)\n", shown(k.path), halfway, shown(now));
        } else {
            printf("    %ls  (%sno longer there; `--revoke` forgets it)\n", shown(k.path), halfway);
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
}

/* ---- --check -------------------------------------------------------------------------------- */

static void print_check(const wchar_t* kqvm_dir, const wchar_t* const* reads, int read_count, const wchar_t* temp) {
    printf("kqvm-confine: Windows, a job object and an AppContainer with no network capability\n");
    printf("  --files      no: Windows bounds no process's handles (KQVM-E401)\n");
    printf("  --memory     yes: the memory the process may commit (the job's limit)\n");
    printf("  --cpu        yes: a hard cap of processor time (the job's rate)\n");
    if (derive_capability() != NULL) {
        printf("  --read       yes: read, the tree, through a capability of the directory's own,\n");
        printf("               granted once and kept (`kqvm-confine --revoke <dir>` takes it back)\n");
    } else {
        printf("  --read       no: this Windows cannot derive a directory's capability, nor start kqvm,\n");
        printf("               whose directory is read the same way (Windows 10 1607 or later; KQVM-E401)\n");
    }
    printf("  --temp       yes: read and write, the tree; TEMP, TMP and TMPDIR point to it\n");
    printf("  --channel    yes: the inherited socket only; no other socket can connect, no network\n");
    printf("  --user       no: not on Windows yet (KQVM-E401)\n");
    printf("  always       no child process (the job holds one), no network (no such capability),\n");
    printf("               no write outside --temp, no handle but 0, 1, 2 and --channel;\n");
    printf("               the system's directories every application container reads (System32)\n");
    printf("  opened by kqvm-confine itself:\n");
    if (kqvm_dir != NULL) {
        printf("    %-26s %ls  (kqvm and its DLLs, kept)\n", "read, the tree", shown(kqvm_dir));
    }
    for (int i = 0; i < read_count; i++) {
        printf("    %-26s %ls  (--read, kept)\n", "read, the tree", shown(reads[i]));
    }
    if (temp != NULL) {
        printf("    %-26s %ls  (--temp)\n", "read and write, the tree", shown(temp));
    }
    print_kept();
}

/* ---- The launch ----------------------------------------------------------------------------- */

static BOOL WINAPI ignore_ctrl(DWORD type) {
    (void)type;
    return TRUE; /* kqvm, on the same console, has it */
}

static int add_handle(HANDLE* list, int n, HANDLE h) {
    if (h == NULL || h == INVALID_HANDLE_VALUE) {
        return n;
    }
    for (int i = 0; i < n; i++) {
        if (list[i] == h) {
            return n;
        }
    }
    if (!SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
        return n; /* not a handle this process can pass on: the child does without it */
    }
    list[n] = h;
    return n + 1;
}

int wmain(int argc, wchar_t** argv) {
    confine_options_t o;
    parse_options(argc, argv, &o);
    if (o.revoke_count > 0) {
        return revoke_all(&o);
    }

    /* the paths first: a refusal of an option comes before any refusal of this system */
    wchar_t* kqvm_full = NULL;
    wchar_t* kqvm_dir = NULL;
    if (o.command != NULL) {
        if (wcspbrk(o.command[0], L"\\/") == NULL) {
            refuse(405, "%ls: give kqvm's path, not a name looked up on PATH", o.command[0]);
        }
        kqvm_full = (wchar_t*)malloc(CMD_MAX * sizeof(wchar_t));
        DWORD n = kqvm_full != NULL ? GetFullPathNameW(o.command[0], CMD_MAX, kqvm_full, NULL) : 0;
        DWORD kind = 0;
        DWORD attrs = n > 0 && n < CMD_MAX ? GetFileAttributesW(kqvm_full) : INVALID_FILE_ATTRIBUTES;
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 || !GetBinaryTypeW(kqvm_full, &kind)) {
            refuse(405, "%ls: not an executable file", o.command[0]);
        }
        kqvm_dir = _wcsdup(kqvm_full);
        wchar_t* slash = kqvm_dir != NULL ? wcsrchr(kqvm_dir, L'\\') : NULL;
        if (slash == NULL) {
            refuse(405, "%ls: not an executable file", o.command[0]);
        }
        *slash = L'\0';
        wchar_t* real = final_path(kqvm_dir);
        if (real == NULL) {
            refuse(403, "%ls: its directory cannot be opened (Windows error %lu)", o.command[0], GetLastError());
        }
        free(kqvm_dir);
        kqvm_dir = real;
        if (drive_root(kqvm_dir)) {
            refuse(405, "%ls: kqvm in a drive's root, which the confinement does not grant", o.command[0]);
        }
    }
    const wchar_t* reads[MAX_READS];
    for (int i = 0; i < o.read_count; i++) {
        reads[i] = full_directory("--read", o.reads[i]);
    }
    wchar_t* temp = o.temp != NULL ? full_directory("--temp", o.temp) : NULL;
    SOCKET channel = INVALID_SOCKET;
    if (o.channel != NULL) {
        wchar_t* end = NULL;
        unsigned long long v = wcstoull(o.channel, &end, 10);
        WSADATA wsa;
        int type = 0, len = (int)sizeof type;
        if (end == o.channel || *end != L'\0' || v == 0 || WSAStartup(MAKEWORD(2, 2), &wsa) != 0 ||
            getsockopt((SOCKET)v, SOL_SOCKET, SO_TYPE, (char*)&type, &len) != 0) {
            refuse(405, "--channel %ls: not an open socket", o.channel);
        }
        channel = (SOCKET)v;
    }
    if (o.check) {
        print_check(kqvm_dir, reads, o.read_count, temp);
        return 0;
    }
    unsigned long long memory = 0;
    double cores = 0;
    if (o.memory != NULL && (memory = parse_size(o.memory)) == 0) {
        refuse(405, "--memory takes a size (512M, 2G), not `%ls`", o.memory);
    }
    if (o.cpu != NULL && (cores = parse_cores(o.cpu)) == 0) {
        refuse(405, "--cpu takes a number of cores (0.5, 2), not `%ls`", o.cpu);
    }
    if (o.files != NULL) {
        refuse(401, "--files: Windows bounds no process's handles");
    }
    if (o.user != NULL) {
        refuse(401, "--user: not on Windows yet");
    }
    /* kqvm's directory and the --read ones are read through capabilities: without them, the
     * refusal comes before any job or container is made */
    if (derive_capability() == NULL) {
        refuse(401, "this Windows cannot derive a directory's capability, through which kqvm's directory and --read are read (Windows 10 1607 or later)");
    }

    /* the command line, whole, before anything is made */
    static wchar_t cmd[CMD_MAX];
    size_t cmd_len = 0;
    int ok = append_arg(cmd, &cmd_len, kqvm_full);
    for (int i = 1; ok && i < o.command_count; i++) {
        ok = append_arg(cmd, &cmd_len, o.command[i]);
    }
    if (!ok) {
        refuse(405, "the command line is longer than Windows takes");
    }

    /* the limits: a job that holds one process, killed with kqvm-confine */
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job == NULL) {
        refuse(403, "no job object (Windows error %lu)", GetLastError());
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
    ZeroMemory(&limits, sizeof limits);
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    if (memory > 0) {
        limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limits.ProcessMemoryLimit = (SIZE_T)memory;
    }
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
        refuse(402, "the system refused the job's limits (Windows error %lu)", GetLastError());
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION got;
    if (!QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &got, sizeof got, NULL) ||
        got.BasicLimitInformation.ActiveProcessLimit != 1 || (memory > 0 && got.ProcessMemoryLimit != (SIZE_T)memory)) {
        refuse(402, "the system did not keep the job's limits as asked");
    }
    if (cores > 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        double rate = cores / (double)si.dwNumberOfProcessors * 10000.0;
        JOBOBJECT_CPU_RATE_CONTROL_INFORMATION cpu;
        ZeroMemory(&cpu, sizeof cpu);
        cpu.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE | JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP;
        cpu.CpuRate = rate >= 10000.0 ? 10000 : rate < 1.0 ? 1 : (DWORD)(rate + 0.5);
        if (!SetInformationJobObject(job, JobObjectCpuRateControlInformation, &cpu, sizeof cpu)) {
            refuse(402, "--cpu %ls: the system refused the limit (Windows error %lu)", o.cpu, GetLastError());
        }
    }

    /* the container, after the launches of before are cleaned */
    wchar_t dir[MAX_PATH];
    if (!record_directory(dir, MAX_PATH)) {
        refuse(403, "no directory to record the directories it grants (%%LOCALAPPDATA%%\\kqvm-confine)");
    }
    clean_stale(dir);
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    swprintf(g_profile, 64, PREFIX L"%lu-%llx", GetCurrentProcessId(),
             ((unsigned long long)c.dwHighDateTime << 32) | c.dwLowDateTime);
    swprintf(g_record, MAX_PATH, L"%ls\\%ls.grants", dir, g_profile);
    FILE* record = _wfopen(g_record, L"w, ccs=UTF-8");
    if (record == NULL) {
        g_record[0] = L'\0';
        refuse(403, "cannot record the directories it grants (%ls\\%ls.grants)", dir, g_profile);
    }
    HRESULT hr = CreateAppContainerProfile(g_profile, g_profile, L"kqvm, confined by kqvm-confine", NULL, 0, &g_sid);
    if (FAILED(hr)) {
        wchar_t made[64];
        wcscpy_s(made, 64, g_profile);
        g_profile[0] = L'\0'; /* not this launch's: left alone */
        fclose(record);
        refuse(403, "the system refused the container %ls (0x%08lx)", made, (unsigned long)hr);
    }
    const DWORD WRITE = GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE | DELETE;
    grant_kept(kqvm_dir, "kqvm's directory");
    for (int i = 0; i < o.read_count; i++) {
        grant_kept(reads[i], "--read");
    }
    if (temp != NULL) {
        grant(record, temp, WRITE, "--temp");
    }
    fclose(record);
    if (temp != NULL) {
        static wchar_t temp_plain[CMD_MAX];
        wcscpy_s(temp_plain, CMD_MAX, temp);
        plain_form(temp_plain); /* the form programs expect, without "\\?\" */
        SetEnvironmentVariableW(L"TEMP", temp_plain);
        SetEnvironmentVariableW(L"TMP", temp_plain);
        SetEnvironmentVariableW(L"TMPDIR", temp_plain);
    }

    /* the handles it passes on, and the container */
    HANDLE handles[4];
    int handle_count = 0;
    handle_count = add_handle(handles, handle_count, GetStdHandle(STD_INPUT_HANDLE));
    handle_count = add_handle(handles, handle_count, GetStdHandle(STD_OUTPUT_HANDLE));
    handle_count = add_handle(handles, handle_count, GetStdHandle(STD_ERROR_HANDLE));
    if (channel != INVALID_SOCKET) {
        int before = handle_count;
        handle_count = add_handle(handles, handle_count, (HANDLE)channel);
        if (handle_count == before) {
            refuse(405, "--channel %ls: a socket this process cannot pass on", o.channel);
        }
    }
    SECURITY_CAPABILITIES caps;
    ZeroMemory(&caps, sizeof caps);
    caps.AppContainerSid = g_sid;
    caps.Capabilities = g_cap_count > 0 ? g_caps : NULL;
    caps.CapabilityCount = (DWORD)g_cap_count;
    SIZE_T attr_size = 0;
    (void)InitializeProcThreadAttributeList(NULL, 3, 0, &attr_size);
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attr_size);
    /* born in the job: were kqvm-confine killed before kqvm runs, the job's last handle goes with
     * it and kqvm too, where a process put in the job after its creation could be left behind,
     * suspended, in none */
    if (attrs == NULL || !InitializeProcThreadAttributeList(attrs, 3, 0, &attr_size) ||
        !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &caps, sizeof caps, NULL, NULL) ||
        !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof job, NULL, NULL) ||
        (handle_count > 0 &&
         !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, handle_count * sizeof(HANDLE), NULL, NULL))) {
        refuse(403, "the confinement cannot be described to the system (Windows error %lu)", GetLastError());
    }
    STARTUPINFOEXW si;
    ZeroMemory(&si, sizeof si);
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.StartupInfo.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.StartupInfo.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.lpAttributeList = attrs;

    SetConsoleCtrlHandler(ignore_ctrl, TRUE);
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(kqvm_full, cmd, NULL, NULL, handle_count > 0, CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                        NULL, NULL, &si.StartupInfo, &pi)) {
        refuse(403, "%ls could not be started under the confinement (Windows error %lu)", kqvm_full, GetLastError());
    }
    DeleteProcThreadAttributeList(attrs);
    free(attrs);

    /* checked, not trusted: an AppContainer's token, in the job, before it runs */
    DWORD is_container = 0, size = 0;
    BOOL in_job = FALSE;
    HANDLE token = NULL;
    int taken = IsProcessInJob(pi.hProcess, job, &in_job) && in_job &&
                OpenProcessToken(pi.hProcess, TOKEN_QUERY, &token) &&
                GetTokenInformation(token, TokenIsAppContainer, &is_container, sizeof is_container, &size) && is_container;
    if (token != NULL) {
        CloseHandle(token);
    }
    if (!taken) {
        TerminateProcess(pi.hProcess, CONFINE_REFUSED);
        WaitForSingleObject(pi.hProcess, INFINITE); /* ended before undo() takes the grants back */
        refuse(403, "the confinement did not take: kqvm is not in its container and its job");
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(job);
    undo();
    return (int)code;
}
