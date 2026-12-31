/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* koloq-launcher.exe -- the Windows launcher ("trampoline") for the tools that
 * run ON the VM, and for the applications `kqapp install` installs.
 *
 * Why it exists. Each native tool installs as `<bin>/kqx/<tool>.kqx` plus a launcher
 * `<bin>/<tool>` that runs the VM on it; `koloq-dap` is one too (kqvm-dbg as a DAP
 * server, spawned by `koloq-dbg --vm c99`). macOS and Linux build koloq_launcher_posix.c,
 * which reads the same `.launch` files. On Windows a script is not a program: CreateProcess
 * -- hence subprocess, the VM's own `process` module, cmd and PowerShell --
 * only finds and runs a `.exe`. A `.bat` or `.cmd` would not be found without its
 * extension either, and brings its own traps: cmd reads its command line again, so
 * an argument with `&`, `|` or `%` given by a caller that does not quote it (PowerShell)
 * runs a command or names a variable.
 *
 * What it does. This one executable is COPIED under each tool's name
 * (`kqdis.exe`, `kqa.exe`, ..., `koloq-dap.exe`). At run time it reads
 * its own name, then `<name>.launch` beside it -- a few `key=value` lines the
 * build writes -- and runs:
 *
 *     <vm> [--heap-size <heap>] [<vm_args>] ["<kqx>" --] <the caller's args>
 *
 *   vm       the VM's file name without `.exe`, looked for beside the
 *            launcher first, then on PATH. Required.
 *   heap     the default heap; KOLOQ_<NAME>_HEAP_SIZE overrides it (NAME
 *            upper-cased, '-' -> '_'), as on POSIX.
 *   vm_args  extra VM arguments, inserted verbatim (`--dap-server`).
 *   kqx      the program, relative to the launcher's directory. When set it
 *            must exist, and is followed by `--`: everything after the program
 *            is the program's.
 *
 * An application. `kqapp install` copies it as `<root>/bin/<program>.exe`, beside a
 * `<program>.launch` (kqtc.pkg.install.exe_launch; `kqapp` spec 3.4, 3.5) whose
 * `vm_from_path=1` turns on these keys -- without it they are ignored, and a tool's
 * launch is as above:
 *
 *   vm_from_path=1      the VM is the PATH's only (`kqapp` spec 3.1 rule 1); none:
 *                       `<program>: no kqvm on PATH: ...`, status 127
 *   vm_path=<file>      with vm_from_path=1: the VM is this one, the kqvm.exe of the
 *                       Runtime installed with the application (3.1 rule 1), whatever
 *                       the PATH holds; missing: `<program>: its Koloq Runtime is missing
 *                       (<file>): ...`, status 127
 *   app=<name version>  what the messages name
 *   abi=<identity>      the program's ABI identity, as `kqvm --abi` prints it: another
 *                       runtime's (`--version` for a VM without `--abi`) runs it only when
 *                       `kqvm --accepts-abi <identity>` says so; else `built for ...: kqapp
 *                       update <name>`, status 1, before anything else -- the POSIX
 *                       launcher's check
 *   built_for=<identity> the identity that message shows (the package's, with its prefix)
 *   unset=NAME          removed from the environment
 *   env=NAME=VALUE      set (the installation's values win over the caller's)
 *   secret=NAME=REF     when NAME is not set: from `env:OTHER`; `file:PATH` (the file, one
 *                       final line ending taken off; `~/` is %USERPROFILE%), refused when it is
 *                       readable by others (nl_open_to_others); `command:CMD`
 *                       (its standard output, one final line ending taken off, run by
 *                       `cmd /d /s /c` alone, its standard input closed). A failure names
 *                       the variable and the form only, never a value, and ends with 1.
 *   default=NAME=VALUE  when NAME is not set
 *   require=NAME=TEXT   NAME must be set: `needs NAME (TEXT): set it`
 *   type=NAME=KIND      int, bool, float, url, path: a value that does not fit is refused
 *   kqx=<path>          absolute; the caller's arguments follow it with no `--`
 * Every check is made, every failure written, then the status is 1. The order is the
 * POSIX launcher's: unset, env, secrets, defaults, then the checks.
 *
 * The caller's arguments are passed through as the RAW tail of the command
 * line, never re-parsed and re-quoted, so the VM's CRT sees exactly what
 * this process received. The exit code is the VM's. Ctrl-C reaches the VM
 * (same console); the launcher itself ignores it and waits, and the VM is in
 * a kill-on-close job, so killing the launcher kills the VM too -- a test
 * harness timing out a tool must not leave the VM running.
 *
 * A service. `--service <name> "<log>" <restart>`, started so by the Windows service manager,
 * makes the launcher that service (see "A Windows service" below).
 *
 * Standalone on purpose: no PAL, no VM code, only kernel32 and advapi32 (a file's security).
 * Built on Windows only.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <fcntl.h>
#include <stdint.h>
#include <io.h>

#define NL_MAX 32768 /* CreateProcess's own command-line limit, in characters */
#define NL_MAX_ENTRIES 1024

static wchar_t g_name[MAX_PATH];

static void nl_error(const wchar_t* fmt, const wchar_t* a, const wchar_t* b) {
    fwprintf(stderr, L"%ls: ", g_name);
    fwprintf(stderr, fmt, a, b);
    fwprintf(stderr, L"\n");
}

/* Appends `s` to `buf` (capacity NL_MAX). 0 when it does not fit. */
static int nl_append(wchar_t* buf, size_t* len, const wchar_t* s) {
    size_t n = wcslen(s);
    if (*len + n + 1 > NL_MAX) {
        return 0;
    }
    wmemcpy(buf + *len, s, n);
    *len += n;
    buf[*len] = L'\0';
    return 1;
}

/* Appends `s` as one quoted argument. Paths and heap sizes cannot contain a
 * double quote, so plain quoting is exact (a trailing backslash would be the
 * one trap: doubled so the closing quote stays a quote). */
static int nl_append_quoted(wchar_t* buf, size_t* len, const wchar_t* s) {
    if (wcschr(s, L'"') != NULL) {
        return 0;
    }
    size_t n = wcslen(s);
    int ok = nl_append(buf, len, L"\"") && nl_append(buf, len, s);
    if (ok && n > 0 && s[n - 1] == L'\\') {
        ok = nl_append(buf, len, L"\\");
    }
    return ok && nl_append(buf, len, L"\"");
}

/* The command line after argv[0], untouched. argv[0] follows the CRT's own
 * rule: up to the next quote when it starts with one, else up to the first
 * blank -- no escapes inside it. */
static const wchar_t* nl_raw_tail(void) {
    const wchar_t* p = GetCommandLineW();
    if (*p == L'"') {
        p++;
        while (*p != L'\0' && *p != L'"') {
            p++;
        }
        if (*p == L'"') {
            p++;
        }
    } else {
        while (*p != L'\0' && *p != L' ' && *p != L'\t') {
            p++;
        }
    }
    while (*p == L' ' || *p == L'\t') {
        p++;
    }
    return p;
}

/* Reads `key=value` lines of the UTF-8 `.launch` file. Unknown keys and
 * blank or '#' lines are ignored. An application's keys are kept, in their
 * order, for nl_apply. */
typedef struct {
    wchar_t vm[MAX_PATH];
    wchar_t heap[64];
    wchar_t vm_args[NL_MAX];
    wchar_t kqx[NL_MAX];
    wchar_t app[512];
    wchar_t abi[256];
    wchar_t built_for[256];
    int vm_from_path;
    wchar_t vm_path[MAX_PATH]; /* an application's own Runtime: its kqvm.exe, absolute */
    wchar_t* entries[NL_MAX_ENTRIES]; /* "key=value" of unset, env, secret, default, require, type */
    int entry_count;
} nl_config_t;

static void nl_trim(wchar_t* s) {
    size_t n = wcslen(s);
    while (n > 0 && (s[n - 1] == L'\r' || s[n - 1] == L'\n' || s[n - 1] == L' ' || s[n - 1] == L'\t')) {
        s[--n] = L'\0';
    }
}

static int nl_is_entry(const wchar_t* key) {
    static const wchar_t* const keys[] = {L"unset", L"env", L"secret", L"default", L"require", L"type"};
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        if (wcscmp(key, keys[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static int nl_read_config(const wchar_t* path, nl_config_t* cfg) {
    FILE* f = _wfopen(path, L"rb");
    if (f == NULL) {
        return 0;
    }
    static char line[NL_MAX * 3];
    static wchar_t w[NL_MAX];
    while (fgets(line, sizeof(line), f) != NULL) {
        if (MultiByteToWideChar(CP_UTF8, 0, line, -1, w, NL_MAX) == 0) {
            continue;
        }
        nl_trim(w);
        if (w[0] == L'\0' || w[0] == L'#') {
            continue;
        }
        wchar_t* eq = wcschr(w, L'=');
        if (eq == NULL) {
            continue;
        }
        *eq = L'\0';
        const wchar_t* value = eq + 1;
        wchar_t* dst = NULL;
        size_t cap = 0;
        if (wcscmp(w, L"vm") == 0) {
            dst = cfg->vm;
            cap = MAX_PATH;
        } else if (wcscmp(w, L"heap") == 0) {
            dst = cfg->heap;
            cap = 64;
        } else if (wcscmp(w, L"vm_args") == 0) {
            dst = cfg->vm_args;
            cap = NL_MAX;
        } else if (wcscmp(w, L"kqx") == 0) {
            dst = cfg->kqx;
            cap = NL_MAX;
        } else if (wcscmp(w, L"app") == 0) {
            dst = cfg->app;
            cap = 512;
        } else if (wcscmp(w, L"abi") == 0) {
            dst = cfg->abi;
            cap = 256;
        } else if (wcscmp(w, L"built_for") == 0) {
            dst = cfg->built_for;
            cap = 256;
        } else if (wcscmp(w, L"vm_from_path") == 0) {
            cfg->vm_from_path = wcscmp(value, L"1") == 0;
        } else if (wcscmp(w, L"vm_path") == 0) {
            dst = cfg->vm_path;
            cap = MAX_PATH;
        } else if (nl_is_entry(w) && cfg->entry_count < NL_MAX_ENTRIES) {
            *eq = L'=';
            cfg->entries[cfg->entry_count++] = _wcsdup(w);
        }
        if (dst != NULL && wcslen(value) < cap) {
            wcscpy_s(dst, cap, value);
        }
    }
    fclose(f);
    return 1;
}

/* ---- An application's environment -------------------------------------------------------- */

static int nl_defined(const wchar_t* name) {
    SetLastError(ERROR_SUCCESS);
    return GetEnvironmentVariableW(name, NULL, 0) > 0 || GetLastError() != ERROR_ENVVAR_NOT_FOUND;
}

/* `bytes` (UTF-8, else the console's code page) as the value of `name`, one final line
 * ending (LF or CRLF) taken off. 0 when it is empty. */
static int nl_set_from_bytes(const wchar_t* name, char* bytes, size_t len) {
    if (len > 0 && bytes[len - 1] == '\n') {
        len--;
        if (len > 0 && bytes[len - 1] == '\r') {
            len--;
        }
    }
    if (len == 0) {
        return 0;
    }
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, (int)len, NULL, 0);
    UINT cp = n > 0 ? CP_UTF8 : GetConsoleOutputCP();
    if (n <= 0) {
        n = MultiByteToWideChar(cp, 0, bytes, (int)len, NULL, 0);
    }
    wchar_t* value = (wchar_t*)malloc(((size_t)n + 1) * sizeof(wchar_t));
    if (n <= 0 || value == NULL) {
        free(value);
        return 0;
    }
    MultiByteToWideChar(cp, 0, bytes, (int)len, value, n);
    value[n] = L'\0';
    SetEnvironmentVariableW(name, value);
    SecureZeroMemory(value, (size_t)n * sizeof(wchar_t));
    free(value);
    return 1;
}

static char* nl_read_file(const wchar_t* path, size_t* len) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    LARGE_INTEGER size;
    char* bytes = NULL;
    DWORD got = 0;
    if (GetFileSizeEx(f, &size) && size.QuadPart < (1 << 20)) {
        bytes = (char*)malloc((size_t)size.QuadPart + 1);
        if (bytes != NULL && !ReadFile(f, bytes, (DWORD)size.QuadPart, &got, NULL)) {
            free(bytes);
            bytes = NULL;
        }
    }
    CloseHandle(f);
    *len = got;
    return bytes;
}

/* `command` run by `cmd /d /s /c`, alone (never with the caller's arguments), its standard
 * input closed, its standard error the launcher's: its standard output, and its status. */
static char* nl_run_command(const wchar_t* command, size_t* len, DWORD* status) {
    *len = 0;
    *status = 1;
    wchar_t sys[MAX_PATH], cmd_exe[MAX_PATH];
    static wchar_t line[NL_MAX];
    if (GetSystemDirectoryW(sys, MAX_PATH) == 0 || swprintf(cmd_exe, MAX_PATH, L"%ls\\cmd.exe", sys) < 0 ||
        swprintf(line, NL_MAX, L"cmd.exe /d /s /c \"%ls\"", command) < 0) {
        return NULL;
    }
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE out_r, out_w;
    HANDLE in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    if (in == INVALID_HANDLE_VALUE || !CreatePipe(&out_r, &out_w, &sa, 0)) {
        return NULL;
    }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = out_w;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi = {0};
    BOOL started = CreateProcessW(cmd_exe, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    CloseHandle(out_w);
    CloseHandle(in);
    if (!started) {
        CloseHandle(out_r);
        return NULL;
    }
    size_t cap = 4096, n = 0;
    char* bytes = (char*)malloc(cap);
    DWORD got = 0;
    while (bytes != NULL && ReadFile(out_r, bytes + n, (DWORD)(cap - n), &got, NULL) && got > 0) {
        n += got;
        if (n == cap) {
            char* more = cap < (1 << 20) ? (char*)realloc(bytes, cap * 2) : NULL;
            if (more == NULL) {
                break;
            }
            bytes = more;
            cap *= 2;
        }
    }
    CloseHandle(out_r);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, status);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    *len = n;
    return bytes;
}

/* Whether the file at `path` can be read by others than its owner: no DACL (every right to
 * everyone), or an allow entry that gives the reading of its data to Everyone, Users or
 * Authenticated Users -- the Windows reading of the POSIX launcher's "readable by others". 0
 * when its security cannot be read: reading the file then says what is wrong. */
static int nl_open_to_others(const wchar_t* path) {
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd) !=
        ERROR_SUCCESS) {
        return 0;
    }
    int open = dacl == NULL;
    static const WELL_KNOWN_SID_TYPE others[] = {WinWorldSid, WinBuiltinUsersSid, WinAuthenticatedUserSid};
    BYTE sids[3][SECURITY_MAX_SID_SIZE];
    for (int k = 0; k < 3; k++) {
        DWORD size = SECURITY_MAX_SID_SIZE;
        if (!CreateWellKnownSid(others[k], NULL, sids[k], &size)) {
            sids[k][0] = 0; /* never equal to a real SID's revision */
        }
    }
    for (DWORD i = 0; !open && dacl != NULL && i < dacl->AceCount; i++) {
        ACE_HEADER* ace = NULL;
        if (!GetAce(dacl, i, (LPVOID*)&ace) || ace->AceType != ACCESS_ALLOWED_ACE_TYPE ||
            (ace->AceFlags & INHERIT_ONLY_ACE) != 0) {
            continue;
        }
        ACCESS_ALLOWED_ACE* allow = (ACCESS_ALLOWED_ACE*)ace;
        if ((allow->Mask & (FILE_READ_DATA | GENERIC_READ | GENERIC_ALL)) == 0) {
            continue;
        }
        for (int k = 0; k < 3 && !open; k++) {
            open = sids[k][0] != 0 && EqualSid((PSID)&allow->SidStart, (PSID)sids[k]);
        }
    }
    LocalFree(sd);
    return open;
}

static int nl_secret_missing(const wchar_t* app, const wchar_t* name, const wchar_t* why) {
    fwprintf(stderr, L"%ls: %ls (secret) not found: not in the environment, and %ls\n", app, name, why);
    return 0;
}

/* The secret `name` from its reference, when the environment does not have it. 0 on a
 * failure, written. */
static int nl_secret(const wchar_t* app, const wchar_t* name, const wchar_t* reference) {
    if (nl_defined(name)) {
        return 1;
    }
    const wchar_t* colon = wcschr(reference, L':');
    if (colon == NULL) {
        return nl_secret_missing(app, name, L"its reference is not one");
    }
    const wchar_t* rest = colon + 1;
    size_t form = (size_t)(colon - reference);
    size_t len = 0;
    if (form == 3 && wcsncmp(reference, L"env", 3) == 0) {
        static wchar_t value[NL_MAX];
        DWORD n = GetEnvironmentVariableW(rest, value, NL_MAX);
        if (n == 0 || n >= NL_MAX) {
            return nl_secret_missing(app, name, L"the variable of its reference is not set");
        }
        SetEnvironmentVariableW(name, value);
        SecureZeroMemory(value, n * sizeof(wchar_t));
        return 1;
    }
    if (form == 4 && wcsncmp(reference, L"file", 4) == 0) {
        static wchar_t path[NL_MAX];
        wchar_t home[MAX_PATH];
        if ((rest[0] == L'~' && (rest[1] == L'/' || rest[1] == L'\\'))) {
            DWORD h = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
            if (h == 0 || h >= MAX_PATH || swprintf(path, NL_MAX, L"%ls\\%ls", home, rest + 2) < 0) {
                return nl_secret_missing(app, name, L"the file of its reference cannot be read");
            }
        } else {
            wcscpy_s(path, NL_MAX, rest);
        }
        if (nl_open_to_others(path)) {
            return nl_secret_missing(app, name,
                                     L"the file of its reference is readable by others (it must be readable by its "
                                     L"owner only, as with icacls <file> /inheritance:r /grant:r %USERNAME%:R)");
        }
        char* bytes = nl_read_file(path, &len);
        int ok = bytes != NULL;
        if (ok) {
            (void)nl_set_from_bytes(name, bytes, len);
            SecureZeroMemory(bytes, len);
            free(bytes);
        }
        return ok ? 1 : nl_secret_missing(app, name, L"the file of its reference cannot be read");
    }
    if (form == 7 && wcsncmp(reference, L"command", 7) == 0) {
        DWORD status = 1;
        char* bytes = nl_run_command(rest, &len, &status);
        if (bytes == NULL || status != 0) {
            free(bytes);
            wchar_t why[96];
            swprintf(why, 96, L"the command of its reference failed (status %lu)", (unsigned long)status);
            return nl_secret_missing(app, name, why);
        }
        int ok = nl_set_from_bytes(name, bytes, len);
        SecureZeroMemory(bytes, len);
        free(bytes);
        return ok ? 1 : nl_secret_missing(app, name, L"the command of its reference gave nothing");
    }
    return nl_secret_missing(app, name, L"its reference is not one");
}

/* Whether `v` fits `kind`, as the POSIX launcher's patterns read it. */
static int nl_fits(const wchar_t* v, const wchar_t* kind) {
    if (wcscmp(kind, L"int") == 0) {
        if (v[0] == L'\0') {
            return 0;
        }
        for (const wchar_t* p = v; *p != L'\0'; p++) {
            int sign = *p == L'+' || *p == L'-';
            if (!(iswdigit(*p) || sign) || (sign && p != v)) {
                return 0;
            }
        }
        return 1;
    }
    if (wcscmp(kind, L"bool") == 0) {
        return _wcsicmp(v, L"true") == 0 || _wcsicmp(v, L"false") == 0;
    }
    if (wcscmp(kind, L"float") == 0) {
        return v[0] != L'\0' && wcsspn(v, L"0123456789.eE+-") == wcslen(v);
    }
    if (wcscmp(kind, L"url") == 0) {
        const wchar_t* s = wcsstr(v, L"://");
        return s != NULL && s > v && s[3] != L'\0';
    }
    if (wcscmp(kind, L"path") == 0) {
        return v[0] != L'\0';
    }
    return 1;
}

/* The application's environment, in the order of its lines; the checks last, all of them.
 * 0 when the program must not start (its messages written). */
static int nl_apply(const nl_config_t* cfg) {
    const wchar_t* app = cfg->app[0] != L'\0' ? cfg->app : g_name;
    for (int pass = 0; pass < 2; pass++) {
        int failed = 0;
        for (int i = 0; i < cfg->entry_count; i++) {
            static wchar_t entry[NL_MAX];
            wcscpy_s(entry, NL_MAX, cfg->entries[i]);
            wchar_t* key = entry;
            wchar_t* name = wcschr(entry, L'=');
            *name++ = L'\0';
            wchar_t* value = wcschr(name, L'=');
            if (value != NULL) {
                *value++ = L'\0';
            }
            int check = wcscmp(key, L"require") == 0 || wcscmp(key, L"type") == 0;
            if (check != (pass == 1)) {
                continue;
            }
            if (wcscmp(key, L"unset") == 0) {
                SetEnvironmentVariableW(name, NULL);
            } else if (value == NULL) {
                continue;
            } else if (wcscmp(key, L"env") == 0) {
                SetEnvironmentVariableW(name, value);
            } else if (wcscmp(key, L"secret") == 0) {
                if (!nl_secret(app, name, value)) {
                    return 0;
                }
            } else if (wcscmp(key, L"default") == 0) {
                if (!nl_defined(name)) {
                    SetEnvironmentVariableW(name, value);
                }
            } else if (wcscmp(key, L"require") == 0) {
                if (!nl_defined(name)) {
                    fwprintf(stderr, L"%ls: needs %ls (%ls): set it\n", app, name, value);
                    failed = 1;
                }
            } else if (wcscmp(key, L"type") == 0 && nl_defined(name)) {
                static wchar_t got[NL_MAX];
                DWORD n = GetEnvironmentVariableW(name, got, NL_MAX);
                if (n < NL_MAX && !nl_fits(got, value)) {
                    fwprintf(stderr, L"%ls: %ls is not %ls %ls\n", app, name, wcscmp(value, L"int") == 0 ? L"an" : L"a", value);
                    failed = 1;
                }
            }
        }
        if (failed) {
            return 0;
        }
    }
    return 1;
}

static BOOL WINAPI nl_ignore_ctrl(DWORD type) {
    (void)type;
    return TRUE; /* the VM, on the same console, handles it */
}

/* Runs `"<vm>" <args>`, its standard input and error NUL: its status, and the first line of its
 * standard output in `line` (capacity `cap`, "" when there is none). 1 when it cannot start. */
static DWORD nl_vm_answer(const wchar_t* vm, const wchar_t* args, wchar_t* line, size_t cap) {
    line[0] = L'\0';
    static wchar_t cmd[NL_MAX];
    if (swprintf(cmd, NL_MAX, L"\"%ls\" %ls", vm, args) < 0) {
        return 1;
    }
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE out_r, out_w;
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, 0, NULL);
    if (nul == INVALID_HANDLE_VALUE) {
        return 1;
    }
    if (!CreatePipe(&out_r, &out_w, &sa, 0)) {
        CloseHandle(nul);
        return 1;
    }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = out_w;
    si.hStdError = nul;
    PROCESS_INFORMATION pi = {0};
    BOOL started = CreateProcessW(vm, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    CloseHandle(out_w);
    CloseHandle(nul);
    if (!started) {
        CloseHandle(out_r);
        return 1;
    }
    char bytes[1024];
    size_t n = 0;
    DWORD got = 0;
    while (n < sizeof bytes - 1 && ReadFile(out_r, bytes + n, (DWORD)(sizeof bytes - 1 - n), &got, NULL) && got > 0) {
        n += got;
    }
    CloseHandle(out_r);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD status = 1;
    GetExitCodeProcess(pi.hProcess, &status);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    bytes[n] = '\0';
    char* end = strpbrk(bytes, "\r\n");
    if (end != NULL) {
        *end = '\0';
    }
    if (MultiByteToWideChar(CP_UTF8, 0, bytes, -1, line, (int)cap) == 0) {
        line[0] = L'\0';
    }
    return status;
}

/* The program's ABI identity (`abi=`) against the runtime's, as the POSIX launcher checks it:
 * the same identity, or one the VM accepts (`--accepts-abi`, its own rule). 0 when the program
 * must not start, its message written. */
static int nl_abi_ok(const nl_config_t* cfg, const wchar_t* vm) {
    static wchar_t here[256];
    if (nl_vm_answer(vm, L"--abi", here, 256) != 0 || here[0] == L'\0') {
        /* A VM from before `--abi`: `kqvm <version> ...`, the version without build metadata. */
        static wchar_t version[256];
        here[0] = L'\0';
        if (nl_vm_answer(vm, L"--version", version, 256) == 0) {
            wchar_t* v = wcschr(version, L' ');
            if (v != NULL) {
                v++;
                v[wcscspn(v, L" +")] = L'\0';
                wcscpy_s(here, 256, v);
            }
        }
    }
    if (wcscmp(here, cfg->abi) == 0) {
        return 1;
    }
    static wchar_t args[300], ignored[16];
    if (swprintf(args, 300, L"--accepts-abi \"%ls\"", cfg->abi) >= 0 && nl_vm_answer(vm, args, ignored, 16) == 0) {
        return 1;
    }
    /* The message's prefix is the one `built_for` puts before the identity. */
    const wchar_t* built = cfg->built_for[0] != L'\0' ? cfg->built_for : cfg->abi;
    size_t bl = wcslen(built), al = wcslen(cfg->abi);
    size_t prefix = (bl >= al && wcscmp(built + bl - al, cfg->abi) == 0) ? bl - al : 0;
    wchar_t name[512];
    const wchar_t* app = cfg->app[0] != L'\0' ? cfg->app : g_name;
    wcscpy_s(name, 512, app);
    name[wcscspn(name, L" ")] = L'\0';
    fwprintf(stderr, L"%ls: built for %ls, this runtime is %.*ls%ls: kqapp update %ls\n", app, built, (int)prefix,
             built, here, name);
    return 0;
}

static int nl_absolute(const wchar_t* p) {
    return (p[0] != L'\0' && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) || (p[0] == L'\\' && p[1] == L'\\');
}

/* Read by `kqapp` (kqtc.pkg.install.is_launcher) in a `<program>.exe`: the launcher binary,
 * not another file put in its place. ASCII, in the binary's data. */
const char koloq_launcher_identity[] = "koloq-launcher: runs the program its .launch names";

/* The VM's command line for `tail` (the caller's arguments, raw): read from `<dir><g_name>.launch`,
 * the VM found, an application's runtime and environment checked. -1 when it is ready in `cmd`
 * (capacity NL_MAX) and `vm` (MAX_PATH), else the status to end with, its message written. */
static int nl_prepare(const wchar_t* dir, const wchar_t* tail, wchar_t* cmd, wchar_t* vm) {
    wchar_t path[MAX_PATH];
    if (swprintf(path, MAX_PATH, L"%ls%ls.launch", dir, g_name) < 0) {
        return 1;
    }
    static nl_config_t cfg;
    if (!nl_read_config(path, &cfg) || cfg.vm[0] == L'\0') {
        nl_error(L"missing or incomplete %ls (rebuild: build/build.sh tools)%ls", path, L"");
        return 1;
    }

    /* The VM: beside the launcher, else on PATH; an application's, on PATH only. */
    if (swprintf(vm, MAX_PATH, L"%ls%ls.exe", dir, cfg.vm) < 0) {
        return 1;
    }
    if (cfg.vm_from_path && cfg.vm_path[0] != L'\0') {
        /* an application installed with its Runtime: that Runtime's VM, whatever the PATH holds */
        if (GetFileAttributesW(cfg.vm_path) == INVALID_FILE_ATTRIBUTES) {
            fwprintf(stderr, L"%ls: its Koloq Runtime is missing (%ls): kqapp install --force reinstalls it\n", g_name, cfg.vm_path);
            return 127;
        }
        wcscpy_s(vm, MAX_PATH, cfg.vm_path);
    } else if (cfg.vm_from_path || GetFileAttributesW(vm) == INVALID_FILE_ATTRIBUTES) {
        wchar_t* file_part = NULL;
        /* an application's VM: the PATH's alone, not this directory's nor the current one's */
        static wchar_t path_list[NL_MAX];
        DWORD pn = cfg.vm_from_path ? GetEnvironmentVariableW(L"PATH", path_list, NL_MAX) : 0;
        const wchar_t* where = cfg.vm_from_path ? (pn > 0 && pn < NL_MAX ? path_list : L"") : NULL;
        if ((where != NULL && where[0] == L'\0') || SearchPathW(where, cfg.vm, L".exe", MAX_PATH, vm, &file_part) == 0) {
            if (cfg.vm_from_path) {
                fwprintf(stderr, L"%ls: no %ls on PATH: install the Koloq runtime\n", g_name, cfg.vm);
                return 127;
            }
            nl_error(L"no VM found -- neither %ls%ls.exe nor one on PATH", dir, cfg.vm);
            return 1;
        }
    }
    if (cfg.vm_from_path && cfg.abi[0] != L'\0' && !nl_abi_ok(&cfg, vm)) {
        return 1;
    }
    if (cfg.vm_from_path && !nl_apply(&cfg)) {
        return 1;
    }

    size_t len = 0;
    cmd[0] = L'\0';
    int ok = nl_append_quoted(cmd, &len, vm);

    if (ok && cfg.heap[0] != L'\0') {
        /* KOLOQ_<NAME>_HEAP_SIZE, as the POSIX launcher spells it. */
        wchar_t var[MAX_PATH];
        swprintf(var, MAX_PATH, L"KOLOQ_%ls_HEAP_SIZE", g_name);
        for (wchar_t* c = var; *c != L'\0'; c++) {
            *c = (*c == L'-') ? L'_' : (wchar_t)towupper(*c);
        }
        wchar_t heap[64];
        DWORD hn = GetEnvironmentVariableW(var, heap, 64);
        const wchar_t* h = (hn > 0 && hn < 64) ? heap : cfg.heap;
        ok = nl_append(cmd, &len, L" --heap-size ") && nl_append_quoted(cmd, &len, h);
    }
    if (ok && cfg.vm_args[0] != L'\0') {
        ok = nl_append(cmd, &len, L" ") && nl_append(cmd, &len, cfg.vm_args);
    }
    if (ok && cfg.kqx[0] != L'\0') {
        static wchar_t kqx[NL_MAX];
        if (cfg.vm_from_path && nl_absolute(cfg.kqx)) {
            wcscpy_s(kqx, NL_MAX, cfg.kqx);
        } else if (swprintf(kqx, NL_MAX, L"%ls%ls", dir, cfg.kqx) < 0) {
            return 1;
        }
        if (GetFileAttributesW(kqx) == INVALID_FILE_ATTRIBUTES) {
            nl_error(cfg.vm_from_path ? L"missing %ls (kqapp install --force reinstalls it)%ls"
                                      : L"missing %ls (rebuild: build/build.sh tools)%ls",
                     kqx, L"");
            return 1;
        }
        ok = nl_append(cmd, &len, L" ") && nl_append_quoted(cmd, &len, kqx) &&
             (cfg.vm_from_path || nl_append(cmd, &len, L" --"));
    }
    if (ok && *tail != L'\0') {
        ok = nl_append(cmd, &len, L" ") && nl_append(cmd, &len, tail);
    }
    if (!ok) {
        nl_error(L"command line too long%ls%ls", L"", L"");
        return 1;
    }
    return -1;
}

/* Starts `cmd` suspended, with these standard handles (made inheritable), in a kill-on-close
 * job -- if the launcher dies, the VM goes with it -- then resumes it. 0 when it cannot start,
 * the message written. */
static int nl_start(const wchar_t* vm, wchar_t* cmd, HANDLE in, HANDLE out, HANDLE err, DWORD flags,
                    HANDLE* job, PROCESS_INFORMATION* pi) {
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = out;
    si.hStdError = err;
    HANDLE std3[3] = {in, out, err};
    for (int i = 0; i < 3; i++) {
        if (std3[i] != NULL && std3[i] != INVALID_HANDLE_VALUE) {
            SetHandleInformation(std3[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        }
    }
    *job = CreateJobObjectW(NULL, NULL);
    if (*job != NULL) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
        ZeroMemory(&info, sizeof(info));
        /* What the VM starts is not in this job. BREAKAWAY_OK besides the silent one: the VM
         * then sees it may ask to leave, and its child leaves the jobs around this one too
         * (pal_win32_process_spawn, when a VM started this launcher). */
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
            JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK | JOB_OBJECT_LIMIT_BREAKAWAY_OK;
        SetInformationJobObject(*job, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }
    if (!CreateProcessW(vm, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED | flags, NULL, NULL, &si, pi)) {
        fwprintf(stderr, L"%ls: cannot start %ls (Windows error %lu)\n", g_name, vm, GetLastError());
        return 0;
    }
    if (*job != NULL) {
        AssignProcessToJobObject(*job, pi->hProcess); /* best effort */
    }
    ResumeThread(pi->hThread);
    CloseHandle(pi->hThread);
    return 1;
}

/* ---- A Windows service -------------------------------------------------------------------------
 * `kqapp install --service --system` registers `"<launcher>" --service <name> "<log>" <restart>`
 * (kqtc.pkg.service.windows_command). Started so by the service manager, the launcher is the
 * service: it runs the VM as its child, its standard input NUL, its output and errors appended
 * to the log (each line as written: KQVM_STDOUT_LINES), and stays until it ends or the manager
 * stops it. How the program ended is the service's: a status other than 0 -- or, for `always`,
 * any end the manager did not ask for -- is a failure, which the service's recovery actions
 * (`sc.exe failure`, `failureflag 1`) answer by starting it again. A stop ends the program at
 * once: a process with no console gets no Ctrl-C. Run by hand, `--service` is an argument of
 * the program like any other. */

typedef struct {
    wchar_t name[256];
    wchar_t log[MAX_PATH];
    int always;
    const wchar_t* dir;
    SERVICE_STATUS_HANDLE status_handle;
    SERVICE_STATUS status;
    HANDLE stop;
} nl_service_t;

static nl_service_t g_svc;

/* `--service <name> "<log>" <on-failure|always>`, the whole tail: 1 when it is that. */
static int nl_service_args(const wchar_t* tail) {
    static const wchar_t flag[] = L"--service ";
    if (wcsncmp(tail, flag, wcslen(flag)) != 0) {
        return 0;
    }
    const wchar_t* p = tail + wcslen(flag);
    size_t n = wcscspn(p, L" \t");
    if (n == 0 || n >= 256 || p[n] == L'\0') {
        return 0;
    }
    wmemcpy(g_svc.name, p, n);
    g_svc.name[n] = L'\0';
    p += n;
    while (*p == L' ' || *p == L'\t') {
        p++;
    }
    if (*p != L'"') {
        return 0;
    }
    const wchar_t* end = wcschr(p + 1, L'"');
    if (end == NULL || (size_t)(end - p - 1) >= MAX_PATH || end == p + 1) {
        return 0;
    }
    wmemcpy(g_svc.log, p + 1, (size_t)(end - p - 1));
    g_svc.log[end - p - 1] = L'\0';
    p = end + 1;
    while (*p == L' ' || *p == L'\t') {
        p++;
    }
    if (wcscmp(p, L"always") == 0) {
        g_svc.always = 1;
    } else if (wcscmp(p, L"on-failure") != 0) {
        return 0;
    }
    return 1;
}

static void nl_report(DWORD state, DWORD win32, DWORD specific) {
    g_svc.status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc.status.dwCurrentState = state;
    g_svc.status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    g_svc.status.dwWin32ExitCode = win32;
    g_svc.status.dwServiceSpecificExitCode = specific;
    g_svc.status.dwWaitHint = state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING ? 10000 : 0;
    if (state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING) {
        g_svc.status.dwCheckPoint++;
    } else {
        g_svc.status.dwCheckPoint = 0;
    }
    SetServiceStatus(g_svc.status_handle, &g_svc.status);
}

static DWORD WINAPI nl_service_control(DWORD control, DWORD type, LPVOID data, LPVOID context) {
    (void)type;
    (void)data;
    (void)context;
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        nl_report(SERVICE_STOP_PENDING, NO_ERROR, 0);
        SetEvent(g_svc.stop);
        return NO_ERROR;
    }
    return control == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}

/* A failure the recovery actions answer: the service-specific error, its code `code`. */
static void nl_report_failure(DWORD code) {
    nl_report(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, code);
}

static void nl_quiet_invalid_parameter(const wchar_t* expression, const wchar_t* function, const wchar_t* file,
                                       unsigned int line, uintptr_t reserved) {
    (void)expression;
    (void)function;
    (void)file;
    (void)line;
    (void)reserved;
}

static void WINAPI nl_service_main(DWORD argc, LPWSTR* argv) {
    (void)argc;
    (void)argv;
    g_svc.status_handle = RegisterServiceCtrlHandlerExW(g_svc.name, nl_service_control, NULL);
    if (g_svc.status_handle == NULL) {
        return;
    }
    g_svc.stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    nl_report(SERVICE_START_PENDING, NO_ERROR, 0);

    /* The log: the program's output, and the launcher's own messages. */
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE log = CreateFileW(g_svc.log, FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             &sa, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (log == INVALID_HANDLE_VALUE) {
        nl_report(SERVICE_STOPPED, GetLastError(), 0);
        return;
    }
    /* A service starts with no standard handles: the C runtime's descriptor 2 is not open, and
     * a write to stderr would end the process through the invalid-parameter handler -- a crash,
     * which the recovery actions answer whatever the program's status. Descriptor 2 is the log;
     * and should a write still fail, it fails quietly. */
    _set_invalid_parameter_handler(nl_quiet_invalid_parameter);
    SetStdHandle(STD_ERROR_HANDLE, log);
    HANDLE err = NULL;
    if (DuplicateHandle(GetCurrentProcess(), log, GetCurrentProcess(), &err, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        int fd = _open_osfhandle((intptr_t)err, _O_WRONLY | _O_APPEND | _O_TEXT);
        if (fd < 0) {
            CloseHandle(err);
        } else if (fd != 2) {
            _dup2(fd, 2);
            _close(fd);
        }
    }
    setvbuf(stderr, NULL, _IONBF, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    SetEnvironmentVariableW(L"KQVM_STDOUT_LINES", L"1");

    static wchar_t cmd[NL_MAX];
    wchar_t vm[MAX_PATH];
    int status = nl_prepare(g_svc.dir, L"", cmd, vm);
    HANDLE job = NULL;
    PROCESS_INFORMATION pi = {0};
    if (status == -1 && !nl_start(vm, cmd, nul, log, log, CREATE_NO_WINDOW, &job, &pi)) {
        status = 1;
    }
    if (status != -1) {
        fflush(stderr);
        nl_report_failure((DWORD)status);
        return;
    }
    nl_report(SERVICE_RUNNING, NO_ERROR, 0);

    HANDLE waits[2] = {pi.hProcess, g_svc.stop};
    DWORD which = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    if (which != WAIT_OBJECT_0) {
        /* Stopped by the manager: the program ends with the job, and the service stops cleanly. */
        if (job != NULL) {
            TerminateJobObject(job, 1);
        } else {
            TerminateProcess(pi.hProcess, 1);
        }
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hProcess);
        nl_report(SERVICE_STOPPED, NO_ERROR, 0);
        return;
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    fwprintf(stderr, L"%ls: the program ended with status %lu\n", g_name, (unsigned long)code);
    fflush(stderr);
    if (code != 0 || g_svc.always) {
        nl_report_failure(code);
    } else {
        nl_report(SERVICE_STOPPED, NO_ERROR, 0);
    }
}

int wmain(void) {
    /* A read the compiler cannot drop: the identity stays in the binary whatever the
     * linker's options (/OPT:REF with /Gw, --gc-sections, LTO). */
    if (((const volatile char*)koloq_launcher_identity)[0] == '\0') {
        return 1;
    }
    wchar_t self[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, self, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        fwprintf(stderr, L"koloq-launcher: cannot read its own path\n");
        return 1;
    }
    /* dir = everything up to the last '\'; name = the rest, minus ".exe". */
    wchar_t* slash = wcsrchr(self, L'\\');
    if (slash == NULL) {
        return 1;
    }
    wcscpy_s(g_name, MAX_PATH, slash + 1);
    size_t name_len = wcslen(g_name);
    if (name_len > 4 && _wcsicmp(g_name + name_len - 4, L".exe") == 0) {
        g_name[name_len - 4] = L'\0';
    }
    slash[1] = L'\0';
    const wchar_t* dir = self; /* ends with '\' */
    const wchar_t* tail = nl_raw_tail();

    if (nl_service_args(tail)) {
        g_svc.dir = dir;
        SERVICE_TABLE_ENTRYW table[] = {{g_svc.name, nl_service_main}, {NULL, NULL}};
        if (StartServiceCtrlDispatcherW(table)) {
            return 0;
        }
        DWORD error = GetLastError();
        if (error != ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) {
            fwprintf(stderr, L"%ls: cannot run as the service %ls (Windows error %lu)\n", g_name, g_svc.name,
                     (unsigned long)error);
            return 1;
        }
        /* Not started by the service manager: a program's arguments. */
    }

    static wchar_t cmd[NL_MAX];
    wchar_t vm[MAX_PATH];
    int status = nl_prepare(dir, tail, cmd, vm);
    if (status != -1) {
        return status;
    }

    SetConsoleCtrlHandler(nl_ignore_ctrl, TRUE);

    /* The VM gets this process's own standard handles. */
    HANDLE job = NULL;
    PROCESS_INFORMATION pi = {0};
    if (!nl_start(vm, cmd, GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE),
                  GetStdHandle(STD_ERROR_HANDLE), 0, &job, &pi)) {
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}
