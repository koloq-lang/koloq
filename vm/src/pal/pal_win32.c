/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Win32 implementation of the PAL. Same interface as pal_posix.c,
 * see include/kqvm/pal.h; the doc comments there are the contract, the ones
 * here only say where Windows differs from POSIX and why.
 *
 * Strings crossing this layer are UTF-8, as everywhere else in the VM. Every
 * Win32 call that takes a path therefore goes through the W (UTF-16) entry
 * point via pal_win32_widen() -- the A entry points would reinterpret the
 * bytes in the ANSI code page and mangle any non-ASCII path.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "kqvm/pal.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <windows.h>
#include <iphlpapi.h> /* GetIfTable2, for pal_sys_net_counters */
#include <sddl.h>     /* ConvertSidToStringSidA, for pal_socket_peer_identity */
#include <shellapi.h> /* CommandLineToArgvW (pal_main_args) */
#include <winioctl.h> /* FSCTL_GET_REPARSE_POINT, for pal_fs_readlink */
#include <bcrypt.h>   /* BCryptGenRandom, for temporary names */
#include <winternl.h> /* NTSTATUS, which ip2string.h uses without including */
#include <ip2string.h>
#include <process.h>
#include <tlhelp32.h> /* CreateToolhelp32Snapshot, for pal_win32_sweep_left */
#include <io.h>
#include <direct.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h> /* _S_IREAD / _S_IWRITE, for pal_fs_mkstemp */

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "ntdll.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "iphlpapi.lib")

/* ---- UTF-8 -> UTF-16 --------------------------------------------------------
 * Returns a malloc'd, NUL-terminated wide copy of `utf8`, or NULL. The caller
 * frees it. */
static wchar_t* pal_win32_widen(const char* utf8) {
    if (utf8 == NULL) {
        return NULL;
    }
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (n <= 0) {
        return NULL;
    }
    wchar_t* wide = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (wide == NULL) {
        return NULL;
    }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, wide, n) != n) {
        free(wide);
        return NULL;
    }
    return wide;
}

/* Copies the UTF-8 form of `wide` into `buf` (at most `buf_cap` bytes, no NUL),
 * returning the byte count -- the raw-bytes convention of the pal_sys_* string
 * getters. 0 if it cannot be converted. */
static size_t pal_win32_narrow_into(const wchar_t* wide, char* buf, size_t buf_cap) {
    int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    if (n <= 1) {
        return 0;
    }
    char* tmp = (char*)malloc((size_t)n);
    if (tmp == NULL) {
        return 0;
    }
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, tmp, n, NULL, NULL);
    size_t len = (size_t)n - 1;
    if (len > buf_cap) {
        len = buf_cap;
    }
    memcpy(buf, tmp, len);
    free(tmp);
    return len;
}

/* ---- Memory management ------------------------------------------------------ */
void* pal_alloc(size_t size) {
    return malloc(size);
}

/* calloc, as on POSIX. The UCRT hands a large request to HeapAlloc with
 * HEAP_ZERO_MEMORY, which services it from fresh VirtualAlloc pages that the
 * kernel already zeroes on first touch -- the lazy zeroing pal.h asks for. */
void* pal_alloc_zeroed(size_t size) {
    return calloc(1, size);
}

/* The arena (pal.h): reserved, then committed range by range -- Windows
 * charges commit at once, it never over-commits. Committed pages read as zero
 * until first written, like calloc's. */
void* pal_mem_reserve(size_t size) {
    return VirtualAlloc(NULL, size > 0 ? size : 1, MEM_RESERVE, PAGE_READWRITE);
}

int pal_mem_commit(void* base, size_t offset, size_t size) {
    if (size == 0) {
        return 1;
    }
    return VirtualAlloc((char*)base + offset, size, MEM_COMMIT, PAGE_READWRITE) != NULL;
}

int pal_mem_protect(void* base, size_t offset, size_t size, int writable) {
    DWORD old;
    if (size == 0) {
        return 1;
    }
    return VirtualProtect((char*)base + offset, size, writable ? PAGE_READWRITE : PAGE_READONLY, &old) != 0;
}

size_t pal_mem_page_size(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (size_t)si.dwPageSize;
}

size_t pal_mem_discard(void* base, size_t offset, size_t size) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uintptr_t page = (uintptr_t)si.dwPageSize;
    uintptr_t start = ((uintptr_t)base + offset + page - 1) & ~(page - 1);
    uintptr_t end = ((uintptr_t)base + offset + size) & ~(page - 1);
    if (end <= start) {
        return 0;
    }
    /* Decommitted then committed again: zero pages, charged but not resident
     * until touched. Written for the Windows port, not compiled here. */
    if (!VirtualFree((void*)start, (SIZE_T)(end - start), MEM_DECOMMIT) ||
        VirtualAlloc((void*)start, (SIZE_T)(end - start), MEM_COMMIT, PAGE_READWRITE) == NULL) {
        return 0;
    }
    return (size_t)(end - start);
}

void pal_mem_release(void* base, size_t size) {
    (void)size; /* MEM_RELEASE frees the whole reservation */
    if (base != NULL) {
        VirtualFree(base, 0, MEM_RELEASE);
    }
}

/* _aligned_malloc memory must be released with _aligned_free, never free():
 * this is why pal_free_aligned exists at all (on POSIX both are free()). */
void* pal_alloc_aligned(size_t size, size_t alignment) {
    if (alignment < sizeof(void*)) {
        alignment = sizeof(void*);
    }
    return _aligned_malloc(size, alignment);
}

void pal_free_aligned(void* ptr) {
    _aligned_free(ptr);
}

void pal_free(void* ptr) {
    free(ptr);
}

/* ---- High-resolution time --------------------------------------------------- */

/* 100 ns intervals between 1601-01-01 (FILETIME epoch) and 1970-01-01. */
#define PAL_WIN32_EPOCH_DIFF_100NS 116444736000000000ULL

static uint64_t pal_win32_wall_100ns(void) {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    return t - PAL_WIN32_EPOCH_DIFF_100NS;
}

uint64_t pal_time_monotonic_ns(void) {
    static LARGE_INTEGER freq; /* constant after boot; racing writers store the same value */
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    /* Split to avoid overflowing counter * 1e9. */
    uint64_t f = (uint64_t)freq.QuadPart;
    uint64_t c = (uint64_t)now.QuadPart;
    return (c / f) * 1000000000ULL + ((c % f) * 1000000000ULL) / f;
}

uint64_t pal_time_wall_ms(void) {
    return pal_win32_wall_100ns() / 10000ULL;
}

uint64_t pal_time_wall_ns(void) {
    return pal_win32_wall_100ns() * 100ULL;
}

void pal_sleep_ms(uint32_t ms) {
    Sleep((DWORD)ms);
}

int64_t pal_time_utc_offset_ns(void) {
    /* Bias is minutes WEST of UTC (UTC = local + Bias), the opposite sign of
     * tm_gmtoff; the DST/standard adjustment is folded in according to what
     * the zone is in right now. */
    TIME_ZONE_INFORMATION tzi;
    DWORD mode = GetTimeZoneInformation(&tzi);
    LONG bias = tzi.Bias;
    if (mode == TIME_ZONE_ID_DAYLIGHT) {
        bias += tzi.DaylightBias;
    } else if (mode == TIME_ZONE_ID_STANDARD) {
        bias += tzi.StandardBias;
    } else if (mode == TIME_ZONE_ID_INVALID) {
        return 0;
    }
    return -(int64_t)bias * 60LL * 1000000000LL;
}

const char* pal_platform_name(void) {
    return "windows";
}

/* ---- sys module: metrics / identity ----------------------------------------- */
int32_t pal_sys_cpu_count(void) {
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return (n > 0) ? (int32_t)n : -1;
}

int64_t pal_sys_page_size(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (si.dwPageSize > 0) ? (int64_t)si.dwPageSize : -1;
}

int64_t pal_sys_total_memory(void) {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) {
        return -1;
    }
    return (int64_t)ms.ullTotalPhys;
}

int64_t pal_sys_available_memory(void) {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) {
        return -1;
    }
    return (int64_t)ms.ullAvailPhys;
}

int pal_sys_disk_usage(const char* path, int64_t* out_total, int64_t* out_free, int64_t* out_used) {
    /* GetDiskFreeSpaceExW, with the usual disk-usage formula on
     * Windows: free is what the caller may use, used is total minus the raw
     * free count. */
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return 0;
    }
    ULARGE_INTEGER avail, total, total_free;
    BOOL ok = GetDiskFreeSpaceExW(wpath, &avail, &total, &total_free);
    free(wpath);
    if (!ok) {
        return 0;
    }
    *out_total = (int64_t)total.QuadPart;
    *out_free = (int64_t)avail.QuadPart;
    *out_used = (int64_t)(total.QuadPart - total_free.QuadPart);
    return 1;
}

size_t pal_sys_user_name(char* buf, size_t buf_cap) {
    /* The name of the account the process runs as: GetUserNameW reads the
     * calling thread's token, which is the process's token (the VM does not
     * impersonate), so a `runas` process gives the account it runs as, not the
     * desktop's. Not USERNAME, which anyone may set: a failure gives 0, and
     * sys.user_name() throws. */
    wchar_t name[256 + 1];
    DWORD len = (DWORD)(sizeof(name) / sizeof(name[0]));
    if (GetUserNameW(name, &len)) {
        return pal_win32_narrow_into(name, buf, buf_cap);
    }
    return 0;
}

size_t pal_tz_windows_key(char* buf, size_t buf_cap) {
    /* the zone's key, not its display name: the key is what CLDR's windowsZones maps */
    DYNAMIC_TIME_ZONE_INFORMATION dz;
    if (GetDynamicTimeZoneInformation(&dz) == TIME_ZONE_ID_INVALID) return 0;
    return pal_win32_narrow_into(dz.TimeZoneKeyName, buf, buf_cap);
}

size_t pal_sys_home_dir(char* buf, size_t buf_cap) {
    /* USERPROFILE only, the Windows convention for "~" -- HOME is
     * deliberately NOT consulted (a Unix-style shell may set it). */
    const wchar_t* home = _wgetenv(L"USERPROFILE");
    return (home != NULL) ? pal_win32_narrow_into(home, buf, buf_cap) : 0;
}

size_t pal_sys_hostname(char* buf, size_t buf_cap) {
    /* The DNS host name, the one a network peer knows this machine by,
     * on Windows -- and without initialising Winsock to get it. */
    wchar_t host[256];
    DWORD len = (DWORD)(sizeof(host) / sizeof(host[0]));
    if (!GetComputerNameExW(ComputerNamePhysicalDnsHostname, host, &len)) {
        return 0;
    }
    return pal_win32_narrow_into(host, buf, buf_cap);
}

int64_t pal_sys_user_id(void) {
    /* No POSIX uid on Windows: -1, the value that means
     * "no user id" to callers. */
    return -1;
}

int64_t pal_sys_process_id(void) {
    return (int64_t)GetCurrentProcessId();
}

/* ---- sys module: load and network counters ----------------------------------
 * Each says why it failed in `err` (pal.h): `what`, then the system's text for
 * `code` (in the system's language). */
static int pal_win32_sys_fail(char* err, size_t err_cap, const char* what, DWORD code) {
    wchar_t* text = NULL;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                 FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, code, 0, (LPWSTR)&text, 0, NULL);
    char reason[256];
    size_t len = 0;
    if (n > 0 && text != NULL) {
        while (n > 0 && (text[n - 1] == L'\r' || text[n - 1] == L'\n' || text[n - 1] == L' ' || text[n - 1] == L'.')) {
            text[--n] = L'\0';
        }
        len = pal_win32_narrow_into(text, reason, sizeof(reason) - 1);
    }
    if (text != NULL) {
        LocalFree(text);
    }
    reason[len] = '\0';
    if (len > 0) {
        snprintf(err, err_cap, "%s: %s", what, reason);
    } else {
        snprintf(err, err_cap, "%s: error %lu", what, (unsigned long)code);
    }
    return 0;
}

int pal_sys_load_average(double out[3], char* err, size_t err_cap) {
    /* Windows keeps no run-queue average; cpu_times is what stands for it. */
    (void)out;
    snprintf(err, err_cap, "the load average is not available on Windows");
    return 0;
}

static uint64_t pal_win32_filetime_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

int pal_sys_cpu_times(int64_t out[3], char* err, size_t err_cap) {
    /* GetSystemTimes, in 100 ns, summed over every CPU; its kernel time
     * includes the idle time, taken out of `system`. */
    FILETIME idle_ft, kernel_ft, user_ft;
    if (!GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) {
        return pal_win32_sys_fail(err, err_cap, "GetSystemTimes", GetLastError());
    }
    uint64_t idle = pal_win32_filetime_u64(idle_ft);
    uint64_t kernel = pal_win32_filetime_u64(kernel_ft);
    uint64_t user = pal_win32_filetime_u64(user_ft);
    out[0] = (int64_t)(user / 10000ULL);
    out[1] = (int64_t)((kernel >= idle ? kernel - idle : 0) / 10000ULL);
    out[2] = (int64_t)(idle / 10000ULL);
    return 1;
}

int pal_sys_net_counters(pal_net_counters_t** out, uint32_t* out_count, char* err, size_t err_cap) {
    /* GetIfTable2's rows, named by their alias ("Ethernet", "Wi-Fi"), 64-bit
     * counters. A filter interface (a lightweight filter driver bound to an
     * adapter) repeats the counters of its adapter: left out. */
    PMIB_IF_TABLE2 table = NULL;
    DWORD rc = GetIfTable2(&table);
    if (rc != NO_ERROR) {
        return pal_win32_sys_fail(err, err_cap, "GetIfTable2", rc);
    }
    pal_net_counters_t* rows = NULL;
    uint32_t count = 0;
    if (table->NumEntries > 0) {
        rows = (pal_net_counters_t*)pal_alloc((size_t)table->NumEntries * sizeof(pal_net_counters_t));
        if (rows == NULL) {
            FreeMibTable(table);
            snprintf(err, err_cap, "out of memory");
            return 0;
        }
    }
    for (ULONG i = 0; i < table->NumEntries; i++) {
        const MIB_IF_ROW2* r = &table->Table[i];
        if (r->InterfaceAndOperStatusFlags.FilterInterface) {
            continue;
        }
        pal_net_counters_t* row = &rows[count++];
        memset(row, 0, sizeof(*row));
        size_t len = pal_win32_narrow_into(r->Alias, row->name, sizeof(row->name) - 1);
        row->name[len] = '\0';
        row->loopback = r->Type == IF_TYPE_SOFTWARE_LOOPBACK;
        row->bytes_received = (int64_t)r->InOctets;
        row->bytes_sent = (int64_t)r->OutOctets;
        row->packets_received = (int64_t)(r->InUcastPkts + r->InNUcastPkts);
        row->packets_sent = (int64_t)(r->OutUcastPkts + r->OutNUcastPkts);
    }
    FreeMibTable(table);
    *out = rows;
    *out_count = count;
    return 1;
}

/* ---- OS signals ---------------------------------------------------------------
 * The CRT emulates a handful of signals (SIGINT, SIGTERM, SIGABRT, SIGFPE,
 * SIGILL, SIGSEGV, plus SIGBREAK); every other Koloq signal maps to -1. The
 * self-pipe is a CRT pipe, so the handler still does exactly one write().
 * Two Win32 differences the handler absorbs:
 *   - SIGINT arrives on a thread the system creates, not on an interrupted
 *     one -- write() is safe there too;
 *   - signal() is one-shot: the CRT resets the disposition to SIG_DFL before
 *     calling the handler, so the handler re-installs itself first.
 */
static int g_pal_signal_pipe_read_fd = -1;
static int g_pal_signal_pipe_write_fd = -1;

/* SIGTERM from a parent VM. Windows cannot send a signal to another process: the parent
 * (pal_process_spawn) creates two events named after the child's pid while the child is
 * still suspended, readable by their user alone -- "kqvm-term-<pid>", which asks for the
 * stop, and "kqvm-ready-<pid>", which the child sets once it listens. A child VM that
 * finds them, made by its own token owner, sets the second and waits on the first: the
 * SIGTERM goes to its handler, else ends it as SIGTERM's default action does (code
 * PAL_WIN32_STOP_CODE), and is dropped while ignored. A child that is not a VM never sets
 * the second, and its parent ends it at once. */
#define PAL_WIN32_SIGTERM_DEFAULT 0
#define PAL_WIN32_SIGTERM_CAUGHT 1
#define PAL_WIN32_SIGTERM_IGNORED 2
static volatile LONG g_pal_win32_sigterm = PAL_WIN32_SIGTERM_DEFAULT;

/* The exit code of a child the VM stopped, as Popen.terminate gives there; also the code a
 * child VM ends with on a SIGTERM it does not catch. */
#define PAL_WIN32_STOP_CODE 1

static void pal_win32_term_names(DWORD pid, wchar_t* term, wchar_t* ready, size_t cap) {
    swprintf(term, cap, L"Local\\kqvm-term-%lu", (unsigned long)pid);
    swprintf(ready, cap, L"Local\\kqvm-ready-%lu", (unsigned long)pid);
}

static DWORD WINAPI pal_win32_term_listener(LPVOID arg) {
    HANDLE ev = (HANDLE)arg;
    while (WaitForSingleObject(ev, INFINITE) == WAIT_OBJECT_0) {
        LONG d = InterlockedCompareExchange(&g_pal_win32_sigterm, 0, 0);
        if (d == PAL_WIN32_SIGTERM_CAUGHT) {
            unsigned char b = (unsigned char)SIGTERM;
            int written = _write(g_pal_signal_pipe_write_fd, &b, 1);
            (void)written;
        } else if (d == PAL_WIN32_SIGTERM_DEFAULT) {
            TerminateProcess(GetCurrentProcess(), PAL_WIN32_STOP_CODE);
        }
    }
    return 0;
}

/* 1 when the object's owner is this process's token owner: an event of the same name made
 * by another user of the session is not its parent's. */
static int pal_win32_owned_by_us(HANDLE obj) {
    int same = 0;
    DWORD need = 0;
    GetKernelObjectSecurity(obj, OWNER_SECURITY_INFORMATION, NULL, 0, &need);
    PSECURITY_DESCRIPTOR sd = need > 0 ? (PSECURITY_DESCRIPTOR)malloc(need) : NULL;
    HANDLE token = NULL;
    if (sd != NULL && GetKernelObjectSecurity(obj, OWNER_SECURITY_INFORMATION, sd, need, &need)
        && OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        PSID owner = NULL;
        BOOL defaulted = FALSE;
        DWORD tneed = 0;
        GetTokenInformation(token, TokenOwner, NULL, 0, &tneed);
        TOKEN_OWNER* to = tneed > 0 ? (TOKEN_OWNER*)malloc(tneed) : NULL;
        if (to != NULL && GetTokenInformation(token, TokenOwner, to, tneed, &tneed)
            && GetSecurityDescriptorOwner(sd, &owner, &defaulted) && owner != NULL) {
            same = EqualSid(owner, to->Owner) != 0;
        }
        free(to);
        CloseHandle(token);
    }
    free(sd);
    return same;
}

/* At start: listen for a parent VM's SIGTERM when it made the events. */
static void pal_win32_term_listen(void) {
    wchar_t term[64];
    wchar_t ready[64];
    pal_win32_term_names(GetCurrentProcessId(), term, ready, 64);
    HANDLE ev = OpenEventW(SYNCHRONIZE | READ_CONTROL, FALSE, term);
    if (ev == NULL) {
        return;
    }
    HANDLE ack = OpenEventW(EVENT_MODIFY_STATE | READ_CONTROL, FALSE, ready);
    if (ack != NULL && pal_win32_owned_by_us(ev) && pal_win32_owned_by_us(ack)) {
        HANDLE th = CreateThread(NULL, 0, pal_win32_term_listener, ev, 0, NULL);
        if (th != NULL) {
            CloseHandle(th);
            SetEvent(ack);
            ev = NULL;   /* the listener keeps it */
        }
    }
    if (ack != NULL) {
        CloseHandle(ack);
    }
    if (ev != NULL) {
        CloseHandle(ev);
    }
}

static void __cdecl kqvm_pal_signal_dispatch(int os_signum) {
    signal(os_signum, kqvm_pal_signal_dispatch);
    /* a Ctrl+Break is the SIGINT a parent sends (pal_process_signal: CTRL_C_EVENT cannot be sent to
     * one process group, CTRL_BREAK_EVENT can; the CRT delivers it as SIGBREAK) */
    unsigned char b = (unsigned char)(os_signum == SIGBREAK ? SIGINT : os_signum);
    int written = _write(g_pal_signal_pipe_write_fd, &b, 1);
    (void)written;
}

int pal_signal_pipe_open(void) {
    int fds[2];
    if (_pipe(fds, 256, _O_BINARY) != 0) {
        return 0;
    }
    g_pal_signal_pipe_read_fd = fds[0];
    g_pal_signal_pipe_write_fd = fds[1];
    return 1;
}

int pal_signal_pipe_read(uint8_t* out_os_signum) {
    for (;;) {
        unsigned char b;
        int n = _read(g_pal_signal_pipe_read_fd, &b, 1);
        if (n == 1) {
            *out_os_signum = b;
            return 1;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        return 0;
    }
}

void pal_signal_pipe_shutdown_write(void) {
    if (g_pal_signal_pipe_write_fd >= 0) {
        _close(g_pal_signal_pipe_write_fd);
        g_pal_signal_pipe_write_fd = -1;
    }
}

void pal_signal_pipe_close(void) {
    if (g_pal_signal_pipe_read_fd >= 0) {
        _close(g_pal_signal_pipe_read_fd);
        g_pal_signal_pipe_read_fd = -1;
    }
}

int pal_signal_os_number(int32_t koloq_signal_value) {
    switch (koloq_signal_value) {
        case 2: return SIGINT;
        case 4: return SIGILL;
        case 6: return SIGABRT;
        case 8: return SIGFPE;
        case 11: return SIGSEGV;
        case 15: return SIGTERM;
        default: return -1;
    }
}

int pal_signal_install(int os_signum) {
    if (os_signum == SIGTERM) {
        InterlockedExchange(&g_pal_win32_sigterm, PAL_WIN32_SIGTERM_CAUGHT);
    }
    if (os_signum == SIGINT) {
        (void)signal(SIGBREAK, kqvm_pal_signal_dispatch);   /* SIGINT from a parent, sent as CTRL_BREAK_EVENT */
    }
    return signal(os_signum, kqvm_pal_signal_dispatch) != SIG_ERR;
}

int pal_signal_install_unless_ignored(int os_signum) {
    (void)os_signum;
    return 0;
}

int pal_signal_restore_default(int os_signum) {
    if (os_signum == SIGTERM) {
        InterlockedExchange(&g_pal_win32_sigterm, PAL_WIN32_SIGTERM_DEFAULT);
    }
    if (os_signum == SIGINT) {
        (void)signal(SIGBREAK, SIG_DFL);
    }
    return signal(os_signum, SIG_DFL) != SIG_ERR;
}

int pal_signal_set_ignore(int os_signum) {
    if (os_signum == SIGTERM) {
        InterlockedExchange(&g_pal_win32_sigterm, PAL_WIN32_SIGTERM_IGNORED);
    }
    if (os_signum == SIGINT) {
        (void)signal(SIGBREAK, SIG_IGN);
    }
    return signal(os_signum, SIG_IGN) != SIG_ERR;
}

int pal_signal_raise_self(int os_signum) {
    return raise(os_signum) == 0;
}

/* ---- Console & I/O -------------------------------------------------------------
 * Binary mode on all three standard streams (see pal.h): the CRT's default
 * text mode would rewrite "\n" as "\r\n" on output, and drop "\r" and stop
 * at 0x1A on input. */
static UINT g_pal_win32_saved_output_cp = 0;

void pal_runtime_init(void) {
    /* Windows has no SIGPIPE (a write to a closed socket or pipe already fails with an
     * error) and no transparent huge pages. A parent VM's SIGTERM comes by an event. */
    pal_win32_term_listen();
}

char** pal_main_args(int* argc, char** argv) {
    int n = 0;
    LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &n);
    if (wide == NULL) {
        return argv;
    }
    /* Kept for the whole run, as the CRT's own argv is. */
    char** out = (char**)calloc((size_t)n + 1, sizeof(char*));
    int ok = out != NULL;
    for (int i = 0; ok && i < n; i++) {
        int bytes = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, NULL, 0, NULL, NULL);
        out[i] = bytes > 0 ? (char*)malloc((size_t)bytes) : NULL;
        ok = out[i] != NULL &&
             WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, out[i], bytes, NULL, NULL) == bytes;
    }
    LocalFree(wide);
    if (!ok) {
        if (out != NULL) {
            for (int i = 0; i < n; i++) {
                free(out[i]);
            }
            free(out);
        }
        return argv;
    }
    *argc = n;
    return out;
}

static void pal_win32_restore_output_cp(void) {
    SetConsoleOutputCP(g_pal_win32_saved_output_cp);
}

/* The console mode of stdout [0] and stderr [1] before pal_win32_console_vt, to put back. */
static DWORD g_pal_win32_saved_out_mode[2];
static int g_pal_win32_out_mode_set[2];

static void pal_win32_restore_out_mode(void) {
    for (int i = 0; i < 2; i++) {
        if (g_pal_win32_out_mode_set[i]) {
            SetConsoleMode(GetStdHandle(i == 0 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE), g_pal_win32_saved_out_mode[i]);
        }
    }
}

/* Escape sequences (colors, styles) interpreted on a console, as a POSIX terminal does: the
 * console prints them as text until a program asks. cmd.exe asks for the scripts it runs, so
 * only a program started without it shows them. */
static void pal_win32_console_vt(void) {
    int any = 0;
    for (int i = 0; i < 2; i++) {
        HANDLE h = GetStdHandle(i == 0 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
        DWORD mode;
        if (GetConsoleMode(h, &mode) && (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) == 0 &&
            SetConsoleMode(h, mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
            g_pal_win32_saved_out_mode[i] = mode;
            g_pal_win32_out_mode_set[i] = 1;
            any = 1;
        }
    }
    if (any) {
        atexit(pal_win32_restore_out_mode);
    }
}

void pal_console_init(void) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    /* The VM writes UTF-8 bytes; a console decodes them in its output code
     * page (850 or 437 by default), which would show "é" as two wrong
     * characters. Switched to UTF-8 for the run and put back at exit -- the
     * code page belongs to the console, which outlives this process. */
    DWORD mode;
    if (GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode)) {
        g_pal_win32_saved_output_cp = GetConsoleOutputCP();
        if (g_pal_win32_saved_output_cp != CP_UTF8 && SetConsoleOutputCP(CP_UTF8)) {
            atexit(pal_win32_restore_output_cp);
        }
    }
    pal_win32_console_vt();
}

/* Set by pal_stdio_line_buffered(stdout): stdout is fully buffered and flushed
 * after each write that ends a line -- the line buffering this CRT does not have
 * (_IOLBF is full buffering). Every write of the VM to stdout comes through
 * pal_print and pal_write_stdout. */
static int g_pal_win32_stdout_line_flush = 0;

/* The errno of the first write of the output refused for want of room, 0 for none: kept for
 * the end of the run (pal_console_close). */
static int g_console_refused = 0;

void pal_output_lost(int err) {
    if (g_console_refused == 0 && (err == ENOSPC || err == EFBIG)) {
        g_console_refused = err;
    }
}

/* `len` bytes on stdout, emptied at once when `flush`; with `data` NULL, the buffer emptied.
 * `errno` is read only when this call failed: the error flag is cleared first, under the
 * stream's lock, so that it says the same. */
static void pal_console_write(const void* data, size_t len, int flush) {
    _lock_file(stdout);
    clearerr(stdout);
    errno = 0;
    int failed = data != NULL && fwrite(data, 1, len, stdout) != len;
    if (flush && fflush(stdout) != 0) {
        failed = 1;
    }
    int err = failed || ferror(stdout) ? errno : 0;
    _unlock_file(stdout);
    if (err != 0) {
        pal_output_lost(err);
    }
}

void pal_print(const char* str) {
    pal_console_write(str, strlen(str), g_pal_win32_stdout_line_flush && strchr(str, '\n') != NULL);
}

void pal_print_err(const char* str) {
    fputs(str, stderr);
}

void pal_write_stdout(const uint8_t* data, size_t len) {
    if (len > 0) {
        pal_console_write(data, len, g_pal_win32_stdout_line_flush && memchr(data, '\n', len) != NULL);
    }
}

void pal_write_stderr(const uint8_t* data, size_t len) {
    if (len > 0) {
        fwrite(data, 1, len, stderr);
    }
}

void pal_flush_stdout(void) {
    pal_console_write(NULL, 0, 1);
}

int pal_console_close(int code) {
    pal_flush_stdout();
    if (g_console_refused == 0) {
        return code;
    }
    fprintf(stderr, "kqvm: cannot write the program's output: %s\n", strerror(g_console_refused));
    fflush(stderr);
    return code != 0 ? code : 1;
}

static FILE* pal_win32_fopen(const wchar_t* wpath, const wchar_t* wmode); /* below, with pal_fopen */

int pal_read_file(const char* path, uint8_t** out_data, size_t* out_size) {
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return 0;
    }
    FILE* f = pal_win32_fopen(wpath, L"rb");
    free(wpath);
    if (f == NULL) {
        return 0;
    }

    /* _fseeki64/_ftelli64: `long` is 32 bits on Windows, even on 64-bit. */
    if (_fseeki64(f, 0, SEEK_END) != 0) {
        fclose(f);
        return 0;
    }
    __int64 size = _ftelli64(f);
    if (size < 0 || _fseeki64(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return 0;
    }

    uint8_t* buf = (uint8_t*)malloc((size_t)size > 0 ? (size_t)size : 1);
    if (buf == NULL) {
        fclose(f);
        return 0;
    }

    size_t read = (size > 0) ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (read != (size_t)size) {
        free(buf);
        return 0;
    }

    *out_data = buf;
    *out_size = (size_t)size;
    return 1;
}

int pal_path_exists(const char* path) {
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return 0;
    }
    DWORD attrs = GetFileAttributesW(wpath);
    free(wpath);
    return attrs != INVALID_FILE_ATTRIBUTES;
}

static int pal_win32_is_sep(char c) {
    return c == '/' || c == '\\';
}

int pal_path_is_absolute(const char* path) {
    /* Absolute: a UNC path ("\\\\server\\share"), or a
     * drive letter followed by a separator. A bare leading "\\" is rooted
     * but NOT absolute -- it is relative to the current drive. */
    if (path == NULL) {
        return 0;
    }
    if (pal_win32_is_sep(path[0]) && pal_win32_is_sep(path[1])) {
        return 1;
    }
    return path[0] != '\0' && path[1] == ':' && pal_win32_is_sep(path[2]);
}

/* Length of `path`'s drive: "X:" (2), or a UNC "\\server\share" up to the
 * share's end; 0 when it has neither. ntpath.splitdrive. */
static size_t pal_win32_drive_len(const char* path) {
    if (path[0] != '\0' && path[1] == ':') {
        return 2;
    }
    if (pal_win32_is_sep(path[0]) && pal_win32_is_sep(path[1])) {
        size_t i = 2;
        for (int part = 0; part < 2; part++) { /* server, then share */
            while (path[i] != '\0' && !pal_win32_is_sep(path[i])) {
                i++;
            }
            if (part == 0 && path[i] != '\0') {
                i++;
            }
        }
        return i;
    }
    return 0;
}

int pal_path_join(const char* dir, const char* rel, char* out, size_t cap) {
    int n;
    if (pal_path_is_absolute(rel) || pal_win32_drive_len(rel) > 0) {
        n = snprintf(out, cap, "%s", rel);
    } else if (pal_win32_is_sep(rel[0])) {
        n = snprintf(out, cap, "%.*s%s", (int)pal_win32_drive_len(dir), dir, rel);
    } else {
        size_t dlen = strlen(dir);
        int has_sep = dlen > 0 && (pal_win32_is_sep(dir[dlen - 1]) || dir[dlen - 1] == ':');
        n = snprintf(out, cap, "%s%s%s", dir, has_sep ? "" : "\\", rel);
    }
    return n >= 0 && (size_t)n < cap;
}

const char* pal_path_basename(const char* path) {
    const char* last = path;
    for (const char* p = path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            last = p + 1;
        }
    }
    return last;
}

int pal_cwd(char* buf, size_t cap) {
    wchar_t* wcwd = _wgetcwd(NULL, 0);
    if (wcwd == NULL) {
        return 0;
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, wcwd, -1, NULL, 0, NULL, NULL);
    int ok = n > 0 && (size_t)n <= cap && WideCharToMultiByte(CP_UTF8, 0, wcwd, -1, buf, n, NULL, NULL) == n;
    free(wcwd);
    return ok;
}

/* ---- Process ------------------------------------------------------------------ */
void pal_process_exit_now(int code) {
    _exit(code); /* <stdlib.h>/<process.h>: no atexit handler, no stdio flush, as on POSIX */
}

void pal_stdio_line_buffered(FILE* f) {
    /* No line buffering in this CRT (_IOLBF is full buffering). stdout: fully
     * buffered, flushed by pal_print/pal_write_stdout at each end of line -- one
     * system call per line, where unbuffered makes one per write (`io.println`
     * writes the text, then "\n"): 300,000 lines into a pipe take about 20 times
     * longer unbuffered. Any other
     * stream: unbuffered, which still delivers each line at once. */
    if (f == stdout) {
        setvbuf(f, NULL, _IOFBF, 1 << 16);
        g_pal_win32_stdout_line_flush = 1;
    } else {
        setvbuf(f, NULL, _IONBF, 0);
    }
}

int pal_stdio_is_stream(FILE* f) {
    intptr_t h = _get_osfhandle(_fileno(f));
    return h != -1 && GetFileType((HANDLE)h) == FILE_TYPE_PIPE; /* pipes and sockets */
}

/* ---- Sockets ------------------------------------------------------------------ */
int pal_socket_set_timeout_ms(pal_socket_t sock, int64_t timeout_ms) {
    /* A DWORD of milliseconds, 0 = block indefinitely -- where POSIX takes a
     * struct timeval (see pal.h). */
    DWORD ms = 0;
    if (timeout_ms > 0) {
        ms = (timeout_ms > (int64_t)MAXDWORD) ? MAXDWORD : (DWORD)timeout_ms;
    }
    SOCKET s = (SOCKET)sock;
    if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&ms, (int)sizeof(ms)) != 0) {
        return 0;
    }
    return setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&ms, (int)sizeof(ms)) == 0;
}

void pal_socket_close(pal_socket_t sock) {
    SOCKET s = (SOCKET)sock;
    if (s != INVALID_SOCKET) {
        closesocket(s);
    }
}

/* ---- The rest of the sockets: Winsock ----------------------------------------------
 * Same calls as BSD sockets under the same names, with the differences that
 * matter: WSAStartup first, SOCKET handles, `int` lengths, ioctlsocket for
 * non-blocking mode, AF_UNIX from afunix.h (Windows 10 1803+, stream only). */
static INIT_ONCE g_pal_win32_wsa_once = INIT_ONCE_STATIC_INIT;
static int g_pal_win32_wsa_ok = 0;

static BOOL CALLBACK pal_win32_wsa_startup(PINIT_ONCE once, PVOID param, PVOID* ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    WSADATA data;
    g_pal_win32_wsa_ok = (WSAStartup(MAKEWORD(2, 2), &data) == 0);
    return TRUE;
}

int pal_net_init(void) {
    InitOnceExecuteOnce(&g_pal_win32_wsa_once, pal_win32_wsa_startup, NULL, NULL);
    return g_pal_win32_wsa_ok;
}

static int pal_win32_sockaddr(int family, const char* addr, uint16_t port, struct sockaddr_storage* out,
                              int* out_len) {
    memset(out, 0, sizeof(*out));
    if (family == PAL_NET_INET) {
        struct sockaddr_in* a = (struct sockaddr_in*)out;
        a->sin_family = AF_INET;
        a->sin_port = htons(port);
        if (inet_pton(AF_INET, addr, &a->sin_addr) != 1) {
            return 0;
        }
        *out_len = (int)sizeof(*a);
        return 1;
    }
    if (family == PAL_NET_INET6) {
        struct sockaddr_in6* a = (struct sockaddr_in6*)out;
        a->sin6_family = AF_INET6;
        a->sin6_port = htons(port);
        if (inet_pton(AF_INET6, addr, &a->sin6_addr) != 1) {
            return 0;
        }
        *out_len = (int)sizeof(*a);
        return 1;
    }
    if (family == PAL_NET_UNIX) {
        SOCKADDR_UN* a = (SOCKADDR_UN*)out;
        a->sun_family = AF_UNIX;
        size_t n = strlen(addr);
        if (n >= sizeof(a->sun_path)) {
            return 0;
        }
        memcpy(a->sun_path, addr, n + 1);
        *out_len = (int)sizeof(*a);
        return 1;
    }
    return 0;
}

static void pal_win32_sockaddr_text(const struct sockaddr* sa, char* out, size_t out_cap, uint16_t* out_port) {
    out[0] = '\0';
    *out_port = 0;
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in* a = (const struct sockaddr_in*)sa;
        inet_ntop(AF_INET, &a->sin_addr, out, out_cap);
        *out_port = ntohs(a->sin_port);
    } else if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6* a = (const struct sockaddr_in6*)sa;
        inet_ntop(AF_INET6, &a->sin6_addr, out, out_cap);
        *out_port = ntohs(a->sin6_port);
    } else if (sa->sa_family == AF_UNIX) {
        const SOCKADDR_UN* a = (const SOCKADDR_UN*)sa;
        snprintf(out, out_cap, "%s", a->sun_path);
    }
}

pal_socket_t pal_socket_open(int family, int type) {
    int af = (family == PAL_NET_INET) ? AF_INET : (family == PAL_NET_INET6) ? AF_INET6
           : (family == PAL_NET_UNIX) ? AF_UNIX : -1;
    int st = (type == PAL_NET_STREAM) ? SOCK_STREAM : (type == PAL_NET_DGRAM) ? SOCK_DGRAM : -1;
    if (af < 0 || st < 0 || !pal_net_init()) {
        return PAL_SOCKET_INVALID;
    }
    SOCKET s = socket(af, st, 0);
    if (s == INVALID_SOCKET) {
        return PAL_SOCKET_INVALID;
    }
    /* Sockets are inheritable by default on Windows: a child process would
     * keep a listening port, or a connection, alive. */
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    return (pal_socket_t)s;
}

int pal_socket_bind(pal_socket_t sock, int family, const char* addr, uint16_t port) {
    /* No SO_REUSEADDR here: see pal.h -- on Windows it would let another
     * program bind the same port, and TIME_WAIT does not block a rebind. */
    struct sockaddr_storage sa;
    int sa_len = 0;
    return pal_win32_sockaddr(family, addr, port, &sa, &sa_len) &&
           bind((SOCKET)sock, (struct sockaddr*)&sa, sa_len) == 0;
}

int pal_socket_listen(pal_socket_t sock, int backlog) {
    return listen((SOCKET)sock, backlog) == 0;
}

pal_socket_t pal_socket_accept(pal_socket_t sock) {
    SOCKET conn = accept((SOCKET)sock, NULL, NULL);
    if (conn == INVALID_SOCKET) {
        return PAL_SOCKET_INVALID;
    }
    SetHandleInformation((HANDLE)conn, HANDLE_FLAG_INHERIT, 0);
    return (pal_socket_t)conn;
}

int pal_socket_connect(pal_socket_t sock, int family, const char* addr, uint16_t port) {
    struct sockaddr_storage sa;
    int sa_len = 0;
    if (!pal_win32_sockaddr(family, addr, port, &sa, &sa_len)) {
        return 0;
    }
    if (connect((SOCKET)sock, (struct sockaddr*)&sa, sa_len) == 0) {
        return 1;
    }
    /* Winsock refuses a local socket whose path does not exist as it refuses one with no
     * listener (WSAECONNREFUSED); POSIX says ENOENT, and so does the cause given here. */
    if (family == PAL_NET_UNIX && WSAGetLastError() == WSAECONNREFUSED) {
        wchar_t* wpath = pal_win32_widen(addr);
        if (wpath != NULL) {
            DWORD attrs = GetFileAttributesW(wpath);
            DWORD err = attrs == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
            free(wpath);
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
                SetLastError(ERROR_FILE_NOT_FOUND);
                return 0;
            }
        }
        SetLastError(WSAECONNREFUSED);
    }
    return 0;
}

int pal_socket_connect_finish(pal_socket_t sock) {
    int err = 0;
    int len = (int)sizeof(err);
    if (getsockopt((SOCKET)sock, SOL_SOCKET, SO_ERROR, (char*)&err, &len) != 0) {
        return 0;
    }
    if (err != 0) {
        SetLastError((DWORD)err);
        return 0;
    }
    return 1;
}

static int pal_win32_io_len(size_t len) {
    return (len > 0x7FFFFFFF) ? 0x7FFFFFFF : (int)len;
}

long pal_socket_send(pal_socket_t sock, const void* data, size_t len) {
    int n = send((SOCKET)sock, (const char*)data, pal_win32_io_len(len), 0);
    return (n == SOCKET_ERROR) ? -1 : (long)n;
}

long pal_socket_recv(pal_socket_t sock, void* buf, size_t cap) {
    int n = recv((SOCKET)sock, (char*)buf, pal_win32_io_len(cap), 0);
    return (n == SOCKET_ERROR) ? -1 : (long)n;
}

long pal_socket_peek(pal_socket_t sock, void* buf, size_t cap) {
    int want = pal_win32_io_len(cap);
    int n = recv((SOCKET)sock, (char*)buf, want, MSG_PEEK);
    if (n == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE) {
        /* A datagram longer than the buffer: Winsock fills the buffer and says so as an
         * error, where POSIX truncates in silence. Its first `cap` bytes, as there. */
        return (long)want;
    }
    return (n == SOCKET_ERROR) ? -1 : (long)n;
}

long pal_socket_sendto(pal_socket_t sock, int family, const char* addr, uint16_t port, const void* data,
                       size_t len) {
    struct sockaddr_storage sa;
    int sa_len = 0;
    if (!pal_win32_sockaddr(family, addr, port, &sa, &sa_len)) {
        return -1;
    }
    int n = sendto((SOCKET)sock, (const char*)data, pal_win32_io_len(len), 0, (struct sockaddr*)&sa, sa_len);
    return (n == SOCKET_ERROR) ? -1 : (long)n;
}

long pal_socket_recvfrom(pal_socket_t sock, void* buf, size_t cap, char* from, size_t from_cap,
                         uint16_t* from_port) {
    struct sockaddr_storage sa;
    int sa_len = (int)sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    int n = recvfrom((SOCKET)sock, (char*)buf, pal_win32_io_len(cap), 0, (struct sockaddr*)&sa, &sa_len);
    if (n == SOCKET_ERROR) {
        /* A datagram larger than the buffer is truncated like on POSIX, but
         * Winsock reports it as an error: keep the truncated bytes. */
        if (WSAGetLastError() != WSAEMSGSIZE) {
            return -1;
        }
        n = pal_win32_io_len(cap);
    }
    pal_win32_sockaddr_text((const struct sockaddr*)&sa, from, from_cap, from_port);
    return (long)n;
}

int pal_socket_set_option(pal_socket_t sock, int level, int option, int value) {
    return setsockopt((SOCKET)sock, level, option, (const char*)&value, (int)sizeof(value)) == 0;
}

int pal_socket_local_port(pal_socket_t sock, uint16_t* out_port) {
    struct sockaddr_storage sa;
    int len = (int)sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    if (getsockname((SOCKET)sock, (struct sockaddr*)&sa, &len) != 0) {
        return 0;
    }
    char unused[128];
    pal_win32_sockaddr_text((const struct sockaddr*)&sa, unused, sizeof(unused), out_port);
    return 1;
}

int pal_socket_peer_addr(pal_socket_t sock, char* out, size_t cap, uint16_t* out_port) {
    struct sockaddr_storage sa;
    int len = (int)sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    out[0] = '\0';
    *out_port = 0;
    if (getpeername((SOCKET)sock, (struct sockaddr*)&sa, &len) != 0) {
        return 0;
    }
    pal_win32_sockaddr_text((const struct sockaddr*)&sa, out, cap, out_port);
    return out[0] != '\0';
}

int pal_socket_set_blocking(pal_socket_t sock, int blocking) {
    u_long mode = blocking ? 0 : 1;
    return ioctlsocket((SOCKET)sock, FIONBIO, &mode) == 0;
}

int pal_socket_wait(pal_socket_t sock, int for_write, int64_t timeout_ms) {
    WSAPOLLFD p;
    p.fd = (SOCKET)sock;
    p.events = (SHORT)(for_write ? POLLWRNORM : POLLRDNORM);
    p.revents = 0;
    INT limit = timeout_ms < 0 ? -1 : (timeout_ms > 0x7FFFFFFF ? 0x7FFFFFFF : (INT)timeout_ms);
    int rc = WSAPoll(&p, 1, limit);
    return rc == SOCKET_ERROR ? -1 : (rc > 0 ? 1 : 0);
}

void pal_socket_shutdown(pal_socket_t sock) {
    (void)shutdown((SOCKET)sock, SD_BOTH);
}

/* No poller on Windows yet: pal_poller_open returns NULL and the caller keeps a thread per
 * blocking call. */
struct pal_poller {
    int unused;
};

pal_poller_t* pal_poller_open(void) {
    return NULL;
}

int pal_poller_add(pal_poller_t* p, pal_socket_t sock, uint32_t interest, void* token) {
    (void)p, (void)sock, (void)interest, (void)token;
    return 0;
}

int pal_poller_remove(pal_poller_t* p, pal_socket_t sock) {
    (void)p, (void)sock;
    return 0;
}

int pal_poller_wait(pal_poller_t* p, pal_poll_event_t* out, int cap, int64_t timeout_ms) {
    (void)p, (void)out, (void)cap, (void)timeout_ms;
    return -1;
}

void pal_poller_wake(pal_poller_t* p) {
    (void)p;
}

void pal_poller_close(pal_poller_t* p) {
    (void)p;
}

int pal_random_bytes(void* out, size_t n) {
    return n <= 0xFFFFFFFFu &&
           BCryptGenRandom(NULL, (PUCHAR)out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

int pal_net_resolve(const char* host, void (*fn)(const char* addr, void* ctx), void* ctx) {
    if (!pal_net_init()) {
        return 0;
    }
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    struct addrinfo* res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0) {
        return 0;
    }
    for (struct addrinfo* it = res; it != NULL; it = it->ai_next) {
        char text[128];
        uint16_t unused_port;
        pal_win32_sockaddr_text(it->ai_addr, text, sizeof(text), &unused_port);
        if (text[0] != '\0') {
            fn(text, ctx);
        }
    }
    freeaddrinfo(res);
    return 1;
}

/* ---- Network address formatting -------------------------------------------------
 * ntdll's formatter, NOT inet_ntop: that one lives in ws2_32 and would need
 * WSAStartup in a certificate parser (see pal.h). */
int pal_format_ipv6(const unsigned char addr[16], char* out, size_t out_cap) {
    if (out == NULL || out_cap < 46) {
        return 0;
    }
    IN6_ADDR a;
    memcpy(a.u.Byte, addr, 16);
    char tmp[64];
    RtlIpv6AddressToStringA(&a, tmp);
    size_t len = strlen(tmp);
    if (len + 1 > out_cap) {
        return 0;
    }
    memcpy(out, tmp, len + 1);
    return 1;
}

/* ---- Environment variables ---------------------------------------------------------
 * The wide CRT entry points: _wputenv_s also updates the narrow CRT copy (read
 * by the VM's other getenv calls) and the OS block (inherited by children).
 * Enumeration reads that OS block, which _wputenv_s keeps in step. */
char* pal_env_get(const char* name) {
    wchar_t* wname = pal_win32_widen(name);
    if (wname == NULL) {
        return NULL;
    }
    const wchar_t* wvalue = _wgetenv(wname);
    free(wname);
    if (wvalue == NULL) {
        return NULL;
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, wvalue, -1, NULL, 0, NULL, NULL);
    if (n <= 0) {
        return NULL;
    }
    char* value = (char*)malloc((size_t)n);
    if (value != NULL) {
        WideCharToMultiByte(CP_UTF8, 0, wvalue, -1, value, n, NULL, NULL);
    }
    return value;
}

int pal_env_unset(const char* name) {
    wchar_t* wname = pal_win32_widen(name);
    int ok = wname != NULL && _wputenv_s(wname, L"") == 0; /* an empty value removes it, on Windows */
    free(wname);
    return ok;
}

char* pal_exe_path(void) {
    const DWORD cap = 32768;                        /* the longest path Windows has */
    wchar_t* self = (wchar_t*)malloc(cap * sizeof(wchar_t));
    wchar_t* final = (wchar_t*)malloc(cap * sizeof(wchar_t));
    char* out = NULL;
    if (self == NULL || final == NULL) {
        goto done;
    }
    DWORD n = GetModuleFileNameW(NULL, self, cap);
    if (n == 0 || n >= cap) {
        goto done;
    }
    const wchar_t* path = self;
    /* The final path resolves symbolic links and junctions; it comes back as
     * \\?\C:\... or \\?\UNC\server\share\..., the prefix taken off below. */
    HANDLE h = CreateFileW(self, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD m = GetFinalPathNameByHandleW(h, final, cap, FILE_NAME_NORMALIZED);
        CloseHandle(h);
        if (m > 0 && m < cap) {
            path = final;
            if (wcsncmp(path, L"\\\\?\\UNC\\", 8) == 0) {
                final[6] = L'\\';                   /* \\?\UNC\s\x -> \\s\x */
                path = final + 6;
            } else if (wcsncmp(path, L"\\\\?\\", 4) == 0) {
                path = final + 4;
            }
        }
    }
    int len = WideCharToMultiByte(CP_UTF8, 0, path, -1, NULL, 0, NULL, NULL);
    if (len > 0) {
        out = (char*)malloc((size_t)len);
        if (out != NULL) {
            WideCharToMultiByte(CP_UTF8, 0, path, -1, out, len, NULL, NULL);
        }
    }
done:
    free(self);
    free(final);
    return out;
}

int pal_env_set(const char* name, const char* value) {
    wchar_t* wname = pal_win32_widen(name);
    wchar_t* wvalue = pal_win32_widen(value);
    int ok = wname != NULL && wvalue != NULL && _wputenv_s(wname, wvalue) == 0;
    free(wname);
    free(wvalue);
    return ok;
}

void pal_env_for_each_name(void (*fn)(const char* name, size_t len, void* ctx), void* ctx) {
    wchar_t* block = GetEnvironmentStringsW();
    if (block == NULL) {
        return;
    }
    char small[256];
    for (const wchar_t* e = block; *e != L'\0'; e += wcslen(e) + 1) {
        if (e[0] == L'=') {
            continue; /* hidden per-drive current directory, e.g. "=C:=C:\..." */
        }
        const wchar_t* eq = wcschr(e, L'=');
        int wlen = eq ? (int)(eq - e) : (int)wcslen(e);
        int n = WideCharToMultiByte(CP_UTF8, 0, e, wlen, NULL, 0, NULL, NULL);
        if (n <= 0) {
            continue;
        }
        char* name = (n <= (int)sizeof(small)) ? small : (char*)malloc((size_t)n);
        if (name == NULL) {
            continue;
        }
        WideCharToMultiByte(CP_UTF8, 0, e, wlen, name, n, NULL, NULL);
        fn(name, (size_t)n, ctx);
        if (name != small) {
            free(name);
        }
    }
    FreeEnvironmentStringsW(block);
}

/* ---- File metadata and directory listing ---------------------------------------------- */
static int64_t pal_win32_filetime_to_unix_ns(FILETIME ft) {
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    return ((int64_t)t - (int64_t)PAL_WIN32_EPOCH_DIFF_100NS) * 100;
}

/* A local socket's file (AF_UNIX) is a reparse point of this tag; the SDK names it only
 * in its newer headers. */
#ifndef IO_REPARSE_TAG_AF_UNIX
#define IO_REPARSE_TAG_AF_UNIX 0x80000023L
#endif

static int pal_win32_type_of(DWORD attrs, DWORD reparse_tag) {
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) && reparse_tag == IO_REPARSE_TAG_SYMLINK) {
        return PAL_FILE_TYPE_SYMLINK;
    }
    /* A socket, neither a file nor a directory, as stat reports it under POSIX. */
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) && reparse_tag == (DWORD)IO_REPARSE_TAG_AF_UNIX) {
        return PAL_FILE_TYPE_OTHER;
    }
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        return PAL_FILE_TYPE_DIRECTORY;
    }
    if (attrs & FILE_ATTRIBUTE_DEVICE) {
        return PAL_FILE_TYPE_OTHER;
    }
    return PAL_FILE_TYPE_FILE;
}

int pal_file_info(const char* path, int follow_symlinks, pal_file_info_t* out) {
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return 0;
    }
    int ok = 0;
    if (follow_symlinks) {
        /* Opening the path resolves every link on the way; FILE_FLAG_BACKUP_
         * SEMANTICS is what lets CreateFileW open a directory at all. */
        HANDLE h = CreateFileW(wpath, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        BY_HANDLE_FILE_INFORMATION info;
        if (h != INVALID_HANDLE_VALUE) {
            if (GetFileInformationByHandle(h, &info)) {
                out->type = pal_win32_type_of(info.dwFileAttributes & ~(DWORD)FILE_ATTRIBUTE_REPARSE_POINT, 0);
                out->size = (int64_t)(((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow);
                out->mtime_ns = pal_win32_filetime_to_unix_ns(info.ftLastWriteTime);
                ok = 1;
            }
            CloseHandle(h);
        } else {
            /* A local socket's file cannot be opened through its reparse point (no
             * filter handles the tag), yet it exists: described as the entry it is,
             * as stat describes a socket. A link to one is still followed above. */
            WIN32_FIND_DATAW fd;
            HANDLE f = FindFirstFileW(wpath, &fd);
            if (f != INVALID_HANDLE_VALUE) {
                FindClose(f);
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && fd.dwReserved0 == (DWORD)IO_REPARSE_TAG_AF_UNIX) {
                    out->type = PAL_FILE_TYPE_OTHER;
                    out->size = 0;
                    out->mtime_ns = pal_win32_filetime_to_unix_ns(fd.ftLastWriteTime);
                    ok = 1;
                }
            }
        }
    } else {
        /* The entry itself: FindFirstFileW is the call that reports a reparse
         * point's tag (dwReserved0), which tells a symlink from a junction. */
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(wpath, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            FindClose(h);
            out->type = pal_win32_type_of(fd.dwFileAttributes, fd.dwReserved0);
            out->size = (int64_t)(((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
            out->mtime_ns = pal_win32_filetime_to_unix_ns(fd.ftLastWriteTime);
            ok = 1;
        } else {
            /* FindFirstFileW cannot describe a drive root ("C:\"): fall back
             * to the attributes, which can -- a root is never a link. */
            WIN32_FILE_ATTRIBUTE_DATA ad;
            if (GetFileAttributesExW(wpath, GetFileExInfoStandard, &ad)) {
                out->type = pal_win32_type_of(ad.dwFileAttributes & ~(DWORD)FILE_ATTRIBUTE_REPARSE_POINT, 0);
                out->size = (int64_t)(((uint64_t)ad.nFileSizeHigh << 32) | ad.nFileSizeLow);
                out->mtime_ns = pal_win32_filetime_to_unix_ns(ad.ftLastWriteTime);
                ok = 1;
            }
        }
    }
    free(wpath);
    return ok;
}

struct pal_dir {
    HANDLE h;
    WIN32_FIND_DATAW fd;
    int have_entry;          /* fd holds an entry not yet returned */
    char name[MAX_PATH * 3 + 1]; /* UTF-8 of the last returned entry */
};

pal_dir_t* pal_dir_open(const char* path) {
    size_t len = strlen(path);
    char* pattern = (char*)malloc(len + 3);
    if (pattern == NULL) {
        return NULL;
    }
    memcpy(pattern, path, len);
    size_t at = len;
    if (len > 0 && path[len - 1] != '/' && path[len - 1] != '\\') {
        pattern[at++] = '\\';
    }
    pattern[at++] = '*';
    pattern[at] = '\0';
    wchar_t* wpattern = pal_win32_widen(pattern);
    free(pattern);
    if (wpattern == NULL) {
        return NULL;
    }
    pal_dir_t* dir = (pal_dir_t*)malloc(sizeof(pal_dir_t));
    if (dir == NULL) {
        free(wpattern);
        return NULL;
    }
    dir->h = FindFirstFileW(wpattern, &dir->fd);
    free(wpattern);
    if (dir->h == INVALID_HANDLE_VALUE) {
        /* An EMPTY directory still lists "." and "..", so this is a real
         * failure (missing, not a directory, no access) -- opendir's NULL. */
        free(dir);
        return NULL;
    }
    dir->have_entry = 1;
    return dir;
}

const char* pal_dir_next(pal_dir_t* dir) {
    for (;;) {
        if (!dir->have_entry) {
            if (!FindNextFileW(dir->h, &dir->fd)) {
                return NULL;
            }
        }
        dir->have_entry = 0;
        const wchar_t* n = dir->fd.cFileName;
        if ((n[0] == L'.' && n[1] == L'\0') || (n[0] == L'.' && n[1] == L'.' && n[2] == L'\0')) {
            continue;
        }
        int bytes = WideCharToMultiByte(CP_UTF8, 0, n, -1, dir->name, (int)sizeof(dir->name), NULL, NULL);
        if (bytes <= 0) {
            continue; /* cannot be represented: skipped, never truncated */
        }
        return dir->name;
    }
}

void pal_dir_close(pal_dir_t* dir) {
    if (dir != NULL) {
        FindClose(dir->h);
        free(dir);
    }
}

const char* pal_path_separator(void) {
    return "\\";
}

char pal_path_list_separator(void) {
    return ';';
}

/* ---- Filesystem operations -------------------------------------------------------- */
/* `wpath` opened as _wfopen(wpath, wmode) would, except that a read-only mode ("r",
 * "rb") shares deletion: while the VM reads a file, another process may still
 * replace it (MoveFileExW onto it), as under POSIX. _wfopen never shares deletion,
 * so a program reading `koloq.lock` would make another `koloq` fail to write it. */
static FILE* pal_win32_fopen(const wchar_t* wpath, const wchar_t* wmode) {
    if (wmode[0] != L'r' || wcschr(wmode, L'+') != NULL) {
        return _wfopen(wpath, wmode);
    }
    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        errno = (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) ? ENOENT : EACCES;
        return NULL;
    }
    int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | (wcschr(wmode, L'b') != NULL ? _O_BINARY : _O_TEXT));
    if (fd == -1) {
        CloseHandle(h);
        return NULL;
    }
    FILE* f = _wfdopen(fd, wmode);
    if (f == NULL) {
        _close(fd); /* closes the handle too */
    }
    return f;
}

FILE* pal_fopen(const char* path, const char* mode) {
    wchar_t* wpath = pal_win32_widen(path);
    wchar_t* wmode = pal_win32_widen(mode);
    FILE* f = (wpath != NULL && wmode != NULL) ? pal_win32_fopen(wpath, wmode) : NULL;
    free(wpath);
    free(wmode);
    return f;
}

FILE* pal_fopen_read_write(const char* path) {
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    HANDLE h = CreateFileW(wpath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        errno = (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) ? ENOENT : EACCES;
        return NULL;
    }
    int fd = _open_osfhandle((intptr_t)h, _O_RDWR | _O_BINARY);
    if (fd == -1) {
        CloseHandle(h);
        return NULL;
    }
    FILE* f = _wfdopen(fd, L"r+b");
    if (f == NULL) {
        _close(fd); /* closes the handle too */
    }
    return f;
}

static PSECURITY_DESCRIPTOR pal_win32_owner_only_sd(int inherit);

/* `sa` NULL: the directory takes what its parent passes on. */
static int pal_win32_mkdir_one(const char* path, int tolerate_existing, SECURITY_ATTRIBUTES* sa) {
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return 0;
    }
    int ok = CreateDirectoryW(wpath, sa) != 0;
    if (!ok && tolerate_existing && GetLastError() == ERROR_ALREADY_EXISTS) {
        /* os.makedirs(exist_ok=True) still fails when the path is a FILE */
        DWORD attrs = GetFileAttributesW(wpath);
        ok = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
    }
    free(wpath);
    return ok;
}

static int pal_win32_mkdir_path(const char* path, int parents, SECURITY_ATTRIBUTES* sa) {
    if (!parents) {
        return pal_win32_mkdir_one(path, 0, sa);
    }
    char buf[4096];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) {
        return 0;
    }
    memcpy(buf, path, len + 1);
    /* Skip what cannot be created: a drive ("C:\") or a UNC share. */
    size_t start = 1;
    if (len >= 2 && buf[1] == ':') {
        start = 3;
    } else if (len >= 2 && pal_win32_is_sep(buf[0]) && pal_win32_is_sep(buf[1])) {
        int seps = 0;
        for (start = 2; start < len && seps < 2; start++) {
            seps += pal_win32_is_sep(buf[start]);
        }
    }
    for (size_t i = start; i < len; i++) {
        if (!pal_win32_is_sep(buf[i])) {
            continue;
        }
        char saved = buf[i];
        buf[i] = '\0';
        if (!pal_win32_mkdir_one(buf, 1, sa)) {
            return 0;
        }
        buf[i] = saved;
    }
    return pal_win32_mkdir_one(buf, 1, sa);
}

int pal_fs_mkdir(const char* path, int parents) {
    return pal_win32_mkdir_path(path, parents, NULL);
}

/* shutil.rmtree, which on Windows (3.8+) removes a junction or a directory
 * symlink as a LINK. Any reparse point is therefore removed without being
 * entered: descending into a junction would empty its TARGET. A read-only
 * file is not forced (os.remove does not either). */
/* Deletes the file `wpath` as POSIX unlinks it: a read-only file goes too (its
 * directory decides, not the file) -- git leaves its objects read-only, and a
 * clone must be removable. */
static int pal_win32_delete_file(const wchar_t* wpath) {
    if (DeleteFileW(wpath)) {
        return 1;
    }
    DWORD attrs = GetFileAttributesW(wpath);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_READONLY)) {
        return 0;
    }
    if (!SetFileAttributesW(wpath, attrs & ~(DWORD)FILE_ATTRIBUTE_READONLY)) {
        return 0;
    }
    if (DeleteFileW(wpath)) {
        return 1;
    }
    SetFileAttributesW(wpath, attrs); /* not deleted after all: as it was */
    return 0;
}

/* RemoveDirectoryW, again for a moment when what was in it is still going: a file deleted
 * while open stays "delete pending", and a process that just ended keeps its working
 * directory, for some milliseconds -- koloq-mcp's koloq_debug removing the directory of the
 * kqvm-dbg it had just killed (resignature C.0). One second at most, and only after a
 * failure that can pass. */
static int pal_win32_remove_dir(const wchar_t* wpath) {
    ULONGLONG deadline = 0;
    for (;;) {
        if (RemoveDirectoryW(wpath)) {
            return 1;
        }
        DWORD err = GetLastError();
        if (err != ERROR_DIR_NOT_EMPTY && err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) {
            return 0;
        }
        ULONGLONG now = GetTickCount64();
        if (deadline == 0) {
            deadline = now + 1000;
        } else if (now >= deadline) {
            SetLastError(err);
            return 0;
        }
        Sleep(10);
    }
}

static int pal_win32_remove_tree(const wchar_t* wpath) {
    DWORD attrs = GetFileAttributesW(wpath);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return 0;
    }
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(wpath) != 0 : pal_win32_delete_file(wpath);
    }
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        return pal_win32_delete_file(wpath);
    }
    size_t n = wcslen(wpath);
    wchar_t* pattern = (wchar_t*)malloc((n + 3) * sizeof(wchar_t));
    if (pattern == NULL) {
        return 0;
    }
    memcpy(pattern, wpath, n * sizeof(wchar_t));
    memcpy(pattern + n, L"\\*", 3 * sizeof(wchar_t));
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    int ok = 1;
    do {
        const wchar_t* e = fd.cFileName;
        if ((e[0] == L'.' && e[1] == L'\0') || (e[0] == L'.' && e[1] == L'.' && e[2] == L'\0')) {
            continue;
        }
        size_t m = wcslen(e);
        wchar_t* child = (wchar_t*)malloc((n + 1 + m + 1) * sizeof(wchar_t));
        if (child == NULL) {
            ok = 0;
            break;
        }
        memcpy(child, wpath, n * sizeof(wchar_t));
        child[n] = L'\\';
        memcpy(child + n + 1, e, (m + 1) * sizeof(wchar_t));
        ok = pal_win32_remove_tree(child);
        free(child);
    } while (ok && FindNextFileW(h, &fd));
    FindClose(h);
    return ok && pal_win32_remove_dir(wpath);
}

int pal_fs_rmdir(const char* path, int recursive) {
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return 0;
    }
    int ok = recursive ? pal_win32_remove_tree(wpath) : (RemoveDirectoryW(wpath) != 0);
    free(wpath);
    return ok;
}

int pal_fs_remove(const char* path) {
    wchar_t* wpath = pal_win32_widen(path);
    int ok = wpath != NULL && pal_win32_delete_file(wpath);
    free(wpath);
    return ok;
}

static int pal_win32_replace_posix(const wchar_t* wsrc, const wchar_t* wdst);

int pal_fs_rename(const char* src, const char* dst) {
    /* rename(2): a file that exists at `dst` is replaced, as under POSIX. MoveFileExW
     * with no flag first; when it refuses because `dst` exists and is a file, the
     * replacement of pal_fs_replace (POSIX semantics, else MOVEFILE_REPLACE_EXISTING).
     * A directory at `dst` is never replaced. A file another process holds for a
     * moment -- an antivirus or the indexer reading what was just written --
     * makes it fail with ERROR_ACCESS_DENIED or ERROR_SHARING_VIOLATION: those
     * two alone are tried again, for about three seconds in all (10 ms doubled
     * up to 500 ms), then the error is given as it is. */
    wchar_t* wsrc = pal_win32_widen(src);
    wchar_t* wdst = pal_win32_widen(dst);
    int ok = 0;
    if (wsrc != NULL && wdst != NULL) {
        DWORD wait = 10, waited = 0;
        int replace = 0;
        for (;;) {
            if (replace ? (pal_win32_replace_posix(wsrc, wdst) ||
                           MoveFileExW(wsrc, wdst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                        : MoveFileExW(wsrc, wdst, 0)) {
                ok = 1;
                break;
            }
            DWORD err = GetLastError();
            if (!replace && (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS)) {
                DWORD attrs = GetFileAttributesW(wdst);
                if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    replace = 1;
                    continue;
                }
                SetLastError(err);
                break;
            }
            if ((err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) || waited >= 3000) {
                break;
            }
            Sleep(wait);
            waited += wait;
            wait = wait * 2 > 500 ? 500 : wait * 2;
        }
    }
    DWORD last = GetLastError();
    free(wsrc);
    free(wdst);
    SetLastError(last);
    return ok;
}

int pal_fs_is_executable(const char* path) {
    /* No execute bit: shutil.which's rule, an extension listed in PATHEXT. */
    pal_file_info_t info;
    if (!pal_file_info(path, 1, &info) || info.type != PAL_FILE_TYPE_FILE) {
        return 0;
    }
    const char* dot = strrchr(path, '.');
    const char* sep = strpbrk(dot != NULL ? dot : path, "/\\");
    if (dot == NULL || sep != NULL) {
        return 0;
    }
    const char* pathext = getenv("PATHEXT");
    if (pathext == NULL || pathext[0] == '\0') {
        pathext = ".COM;.EXE;.BAT;.CMD";
    }
    size_t ext_len = strlen(dot);
    const char* p = pathext;
    while (*p != '\0') {
        const char* end = strchr(p, ';');
        size_t n = (end != NULL) ? (size_t)(end - p) : strlen(p);
        if (n == ext_len && _strnicmp(p, dot, n) == 0) {
            return 1;
        }
        if (end == NULL) {
            break;
        }
        p = end + 1;
    }
    return 0;
}

/* `wsrc` renamed onto `wdst` with POSIX semantics (Windows 10 1709, NTFS): the name is
 * taken even while `wdst` is open by a reader that shares deletion -- the VM's own
 * reads, pal_win32_fopen --, which keeps reading what it opened, as under POSIX. With
 * MoveFileExW the file being deleted keeps its name until it is closed, and the
 * replacement failed for as long as the reader read (resignature C.0, C.4). 0 when the
 * system or the volume does not have it. */
static int pal_win32_replace_posix(const wchar_t* wsrc, const wchar_t* wdst) {
    DWORD n = GetFullPathNameW(wdst, 0, NULL, NULL);
    if (n == 0) {
        return 0;
    }
    size_t size = sizeof(FILE_RENAME_INFO) + (size_t)n * sizeof(wchar_t);
    FILE_RENAME_INFO* info = (FILE_RENAME_INFO*)calloc(1, size);
    if (info == NULL) {
        return 0;
    }
    DWORD len = GetFullPathNameW(wdst, n, info->FileName, NULL);
    HANDLE h = CreateFileW(wsrc, DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    int ok = 0;
    if (len > 0 && len < n && h != INVALID_HANDLE_VALUE) {
        info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
        info->RootDirectory = NULL;
        info->FileNameLength = len * (DWORD)sizeof(wchar_t);
        ok = SetFileInformationByHandle(h, FileRenameInfoEx, info, (DWORD)size) != 0;
    }
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
    }
    free(info);
    return ok;
}

int pal_fs_replace(const char* src, const char* dst) {
    /* Rename over `dst`: POSIX semantics first (pal_win32_replace_posix), else MoveFileExW
     * replacing an existing `dst`. A process that holds `dst` open without sharing
     * deletion (an editor, an indexer) refuses it for as long as it reads: retried for
     * about a second before failing, where POSIX never refuses. */
    wchar_t* wsrc = pal_win32_widen(src);
    wchar_t* wdst = pal_win32_widen(dst);
    int ok = 0;
    if (wsrc != NULL && wdst != NULL && pal_win32_replace_posix(wsrc, wdst)) {
        ok = 1;
    } else if (wsrc != NULL && wdst != NULL) {
        for (int attempt = 0; attempt < 20; attempt++) {
            if (MoveFileExW(wsrc, wdst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
                ok = 1;
                break;
            }
            DWORD err = GetLastError();
            if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) {
                break;
            }
            Sleep(attempt < 10 ? 10 : 80); /* 10 x 10 ms, then 10 x 80 ms: about 0.9 s */
        }
    }
    free(wsrc);
    free(wdst);
    return ok;
}

int pal_fs_copy_mode(const char* src, const char* dst) {
    /* shutil.copymode on Windows: only the read-only attribute carries over. */
    wchar_t* wsrc = pal_win32_widen(src);
    wchar_t* wdst = pal_win32_widen(dst);
    int ok = 0;
    if (wsrc != NULL && wdst != NULL) {
        DWORD from = GetFileAttributesW(wsrc);
        DWORD to = GetFileAttributesW(wdst);
        if (from != INVALID_FILE_ATTRIBUTES && to != INVALID_FILE_ATTRIBUTES) {
            to = (to & ~(DWORD)FILE_ATTRIBUTE_READONLY) | (from & FILE_ATTRIBUTE_READONLY);
            ok = SetFileAttributesW(wdst, to) != 0;
        }
    }
    free(wsrc);
    free(wdst);
    return ok;
}

int pal_fs_mode(const char* path) {
    /* No permission bits: the read-only attribute: 0444 if set, else 0666, plus 0111 for a directory. */
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return -1;
    }
    DWORD attrs = GetFileAttributesW(wpath);
    free(wpath);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return -1;
    }
    int mode = (attrs & FILE_ATTRIBUTE_READONLY) ? 0444 : 0666;
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        mode |= 0111;
    }
    return mode;
}

/* A trustee a private path may name: the user, SYSTEM, the Administrators group, or
 * OWNER RIGHTS and CREATOR OWNER, which stand for the owner. */
static int pal_win32_private_trustee(PSID sid, PSID user) {
    if (EqualSid(sid, user) || IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid)
        || IsWellKnownSid(sid, WinCreatorOwnerSid)) {
        return 1;
    }
    static SID_IDENTIFIER_AUTHORITY creator = SECURITY_CREATOR_SID_AUTHORITY;
    PSID owner_rights = NULL;
    int same = 0;
    if (AllocateAndInitializeSid(&creator, 1, SECURITY_CREATOR_OWNER_RIGHTS_RID, 0, 0, 0, 0, 0, 0, 0, &owner_rights)) {
        same = EqualSid(sid, owner_rights);
        FreeSid(owner_rights);
    }
    return same;
}

int pal_fs_is_private(const char* path) {
    /* No permission bits: private when the owner is the user (or SYSTEM, or the
     * Administrators group, which an elevated token gives as owner) and every ACE that
     * allows names one of them. Inherit-only ACEs count: they are what a file created
     * inside will get, and Windows lets anyone traverse a directory by default. */
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        SetLastError(ERROR_INVALID_NAME);
        return -1;
    }
    const SECURITY_INFORMATION what = OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    DWORD sd_size = 0;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!GetFileSecurityW(wpath, what, NULL, 0, &sd_size) && GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
        sd = (PSECURITY_DESCRIPTOR)malloc(sd_size);
        if (sd != NULL && !GetFileSecurityW(wpath, what, sd, sd_size, &sd_size)) {
            free(sd);
            sd = NULL;
        }
    }
    free(wpath);
    PSID owner = NULL;
    PACL dacl = NULL;
    BOOL defaulted = FALSE;
    BOOL has_dacl = FALSE;
    if (sd == NULL || !GetSecurityDescriptorOwner(sd, &owner, &defaulted)
        || !GetSecurityDescriptorDacl(sd, &has_dacl, &dacl, &defaulted)) {
        free(sd);
        return -1;
    }
    if (!has_dacl) {
        dacl = NULL;
    }
    HANDLE token = NULL;
    TOKEN_USER* tu = NULL;
    DWORD need = 0;
    int result = -1;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        GetTokenInformation(token, TokenUser, NULL, 0, &need);
        tu = need > 0 ? (TOKEN_USER*)malloc(need) : NULL;
        if (tu != NULL && GetTokenInformation(token, TokenUser, tu, need, &need)) {
            PSID user = tu->User.Sid;
            /* A NULL DACL gives everyone full access. */
            result = owner != NULL && dacl != NULL && pal_win32_private_trustee(owner, user);
            for (DWORD i = 0; result == 1 && i < dacl->AceCount; i++) {
                ACE_HEADER* ace = NULL;
                if (!GetAce(dacl, i, (LPVOID*)&ace)) {
                    result = -1;
                    break;
                }
                switch (ace->AceType) {
                    case ACCESS_DENIED_ACE_TYPE:
                    case ACCESS_DENIED_CALLBACK_ACE_TYPE:
                    case ACCESS_DENIED_OBJECT_ACE_TYPE:
                    case ACCESS_DENIED_CALLBACK_OBJECT_ACE_TYPE:
                        break;
                    case ACCESS_ALLOWED_ACE_TYPE:
                    case ACCESS_ALLOWED_CALLBACK_ACE_TYPE:
                        /* Both lay out their SID at the same place. */
                        result = pal_win32_private_trustee((PSID)&((ACCESS_ALLOWED_ACE*)ace)->SidStart, user);
                        break;
                    default:
                        /* Any other kind may allow someone: not private. */
                        result = 0;
                        break;
                }
            }
        }
        CloseHandle(token);
    }
    free(tu);
    free(sd);
    return result;
}

int pal_fs_set_mode(const char* path, int mode) {
    /* The mode on Windows: only the owner's write bit, as the read-only attribute. */
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return 0;
    }
    DWORD attrs = GetFileAttributesW(wpath);
    int ok = 0;
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if (mode & 0200) {
            attrs &= ~(DWORD)FILE_ATTRIBUTE_READONLY;
        } else {
            attrs |= FILE_ATTRIBUTE_READONLY;
        }
        ok = SetFileAttributesW(wpath, attrs) != 0;
    }
    free(wpath);
    return ok;
}

int pal_fs_mkdir_mode(const char* path, int parents, int mode) {
    /* Windows has no mode bits. A mode that gives nothing to the group and the others
     * (0700) makes each directory created private, as mkdtemp does: its user and SYSTEM
     * alone, nothing inherited from the directory above, and what is created inside
     * inherits that. Any other mode: what the parent passes on. A directory that existed
     * already is left as it is, as POSIX leaves it. */
    PSECURITY_DESCRIPTOR sd = NULL;
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, FALSE };
    if ((mode & 077) == 0) {
        sd = pal_win32_owner_only_sd(1);
        if (sd == NULL) {
            return 0;   /* never a directory that looks private and is not */
        }
        sa.lpSecurityDescriptor = sd;
    }
    int made = pal_win32_mkdir_path(path, parents, sd != NULL ? &sa : NULL);
    LocalFree(sd);
    if (!made) {
        return 0;
    }
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return 0;
    }
    DWORD attrs = GetFileAttributesW(wpath);
    free(wpath);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
}

int pal_fs_chdir(const char* path) {
    wchar_t* wpath = pal_win32_widen(path);
    int ok = wpath != NULL && _wchdir(wpath) == 0;
    free(wpath);
    return ok;
}

#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif

int pal_fs_symlink(const char* target, const char* link) {
    wchar_t* wtarget = pal_win32_widen(target);
    wchar_t* wlink = pal_win32_widen(link);
    int ok = 0;
    if (wtarget != NULL && wlink != NULL) {
        /* A relative target is relative to the LINK's directory, as the OS
         * resolves it: check it from there to pick the directory flag. */
        pal_file_info_t info;
        int is_dir = 0;
        if (pal_path_is_absolute(target)) {
            is_dir = pal_file_info(target, 1, &info) && info.type == PAL_FILE_TYPE_DIRECTORY;
        } else {
            const char* base = pal_path_basename(link);
            size_t dlen = (size_t)(base - link);
            size_t tlen = strlen(target);
            char* resolved = (char*)malloc(dlen + tlen + 1);
            if (resolved != NULL) {
                memcpy(resolved, link, dlen);
                memcpy(resolved + dlen, target, tlen + 1);
                is_dir = pal_file_info(resolved, 1, &info) && info.type == PAL_FILE_TYPE_DIRECTORY;
                free(resolved);
            }
        }
        /* The target as Windows resolves it: a link whose relative target holds
         * a `/` is created, but never resolves. */
        for (wchar_t* c = wtarget; *c != L'\0'; c++) {
            if (*c == L'/') {
                *c = L'\\';
            }
        }
        DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE | (is_dir ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0);
        ok = CreateSymbolicLinkW(wlink, wtarget, flags) != 0;
    }
    free(wtarget);
    free(wlink);
    return ok;
}

/* The reparse data of a symbolic link or a mount point (junction), as ntifs.h
 * declares it -- not in the user-mode headers, so spelled out here
 * (a field for field copy of that kernel-mode layout). */
typedef struct {
    ULONG ReparseTag;
    USHORT ReparseDataLength;
    USHORT Reserved;
    USHORT SubstituteNameOffset;
    USHORT SubstituteNameLength;
    USHORT PrintNameOffset;
    USHORT PrintNameLength;
    /* followed, for a symlink only, by ULONG Flags, then the path buffer */
} pal_win32_reparse_head_t;

int pal_fs_readlink(const char* link, char* buf, size_t cap) {
    wchar_t* wlink = pal_win32_widen(link);
    if (wlink == NULL) {
        return 0;
    }
    HANDLE h = CreateFileW(wlink, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(wlink);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    union {
        pal_win32_reparse_head_t head;
        BYTE raw[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
    } data;
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0, &data, sizeof(data), &got, NULL);
    CloseHandle(h);
    if (!ok) {
        return 0;
    }
    size_t path_start = sizeof(pal_win32_reparse_head_t);
    if (data.head.ReparseTag == IO_REPARSE_TAG_SYMLINK) {
        path_start += sizeof(ULONG); /* the Flags field */
    } else if (data.head.ReparseTag != IO_REPARSE_TAG_MOUNT_POINT) {
        return 0; /* not a link */
    }
    /* The PRINT name is the form os.readlink returns (no \??\ prefix). */
    const wchar_t* name = (const wchar_t*)(data.raw + path_start + data.head.PrintNameOffset);
    int wlen = (int)(data.head.PrintNameLength / sizeof(wchar_t));
    int n = WideCharToMultiByte(CP_UTF8, 0, name, wlen, buf, (int)cap - 1, NULL, NULL);
    if (n <= 0 && wlen > 0) {
        return 0;
    }
    buf[n] = '\0';
    return 1;
}

int pal_fs_default_temp_dir(char* buf, size_t cap) {
    wchar_t wbuf[MAX_PATH + 1];
    DWORD n = GetTempPathW(MAX_PATH + 1, wbuf);
    if (n == 0 || n > MAX_PATH) {
        return 0;
    }
    if (n > 3 && wbuf[n - 1] == L'\\') {
        wbuf[n - 1] = L'\0'; /* "C:\...\Temp\" -> without the separator, as tempfile gives it */
    }
    if (cap == 0) {
        return 0;
    }
    size_t len = pal_win32_narrow_into(wbuf, buf, cap - 1);
    if (len == 0) {
        return 0;
    }
    buf[len] = '\0';
    return 1;
}

/* Random name characters for mkstemp/mkdtemp, from the OS generator (the
 * candidates must not be guessable; nothing here is seedable). */
static void pal_win32_random_name(char out[9]) {
    static const char kChars[] = "abcdefghijklmnopqrstuvwxyz0123456789_";
    unsigned char bytes[8];
    if (BCryptGenRandom(NULL, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        uint64_t t = pal_time_monotonic_ns() ^ ((uint64_t)GetCurrentProcessId() << 32);
        memcpy(bytes, &t, sizeof(bytes));
    }
    for (int i = 0; i < 8; i++) {
        out[i] = kChars[bytes[i] % (sizeof(kChars) - 1)];
    }
    out[8] = '\0';
}

/* A security descriptor that gives the current user, and SYSTEM, full access, and nobody
 * else: protected, so nothing is inherited from the directory above. The 0600 of mkstemp,
 * and with `inherit` (objects and containers created inside get it too) the 0700 of
 * mkdtemp. NULL when the user cannot be read. Freed with LocalFree. */
static PSECURITY_DESCRIPTOR pal_win32_owner_only_sd(int inherit) {
    HANDLE token = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return NULL;
    }
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD need = 0;
    GetTokenInformation(token, TokenUser, NULL, 0, &need);
    TOKEN_USER* tu = need > 0 ? (TOKEN_USER*)malloc(need) : NULL;
    LPWSTR sid = NULL;
    if (tu != NULL && GetTokenInformation(token, TokenUser, tu, need, &need) && ConvertSidToStringSidW(tu->User.Sid, &sid)) {
        wchar_t sddl[256];
        const wchar_t* flags = inherit ? L"OICI" : L"";
        if (swprintf(sddl, 256, L"D:P(A;%ls;FA;;;%ls)(A;%ls;FA;;;SY)", flags, sid, flags) > 0) {
            if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, NULL)) {
                sd = NULL;
            }
        }
        LocalFree(sid);
    }
    free(tu);
    CloseHandle(token);
    return sd;
}

FILE* pal_fs_mkstemp(const char* dir, const char* prefix, const char* suffix, char* out_path, size_t cap) {
    /* Created private, as mkstemp's 0600: its user (and SYSTEM) alone, whatever the
     * directory passes on -- a temporary directory others may read included. */
    PSECURITY_DESCRIPTOR sd = pal_win32_owner_only_sd(0);
    if (sd == NULL) {
        return NULL;
    }
    SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE}; /* not inherited by children, as _O_NOINHERIT */
    FILE* fh = NULL;
    for (int attempt = 0; attempt < 100; attempt++) {
        char rnd[9];
        pal_win32_random_name(rnd);
        int n = snprintf(out_path, cap, "%s\\%s%s%s", dir, prefix, rnd, suffix);
        if (n < 0 || (size_t)n >= cap) {
            break;
        }
        wchar_t* wpath = pal_win32_widen(out_path);
        if (wpath == NULL) {
            break;
        }
        /* CREATE_NEW: created by this call or not at all, as mkstemp's O_EXCL. */
        HANDLE h = CreateFileW(wpath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD err = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
        free(wpath);
        if (h != INVALID_HANDLE_VALUE) {
            int fd = _open_osfhandle((intptr_t)h, _O_RDWR | _O_BINARY);
            if (fd < 0) {
                CloseHandle(h);
                pal_fs_remove(out_path);
                break;
            }
            fh = _fdopen(fd, "w+b");
            if (fh == NULL) {
                _close(fd);
                pal_fs_remove(out_path);
            }
            break;
        }
        if (err != ERROR_FILE_EXISTS && err != ERROR_ALREADY_EXISTS) {
            SetLastError(err);
            break;
        }
    }
    DWORD last = GetLastError();
    LocalFree(sd);
    SetLastError(last);
    return fh;
}

int pal_fs_mkdtemp(const char* dir, const char* prefix, const char* suffix, char* out_path, size_t cap) {
    for (int attempt = 0; attempt < 100; attempt++) {
        char rnd[9];
        pal_win32_random_name(rnd);
        int n = snprintf(out_path, cap, "%s\\%s%s%s", dir, prefix, rnd, suffix);
        if (n < 0 || (size_t)n >= cap) {
            return 0;
        }
        wchar_t* wpath = pal_win32_widen(out_path);
        if (wpath == NULL) {
            return 0;
        }
        /* Private, as mkdtemp's 0700, and what it will hold inherits that. */
        PSECURITY_DESCRIPTOR sd = pal_win32_owner_only_sd(1);
        SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
        BOOL made = sd != NULL && CreateDirectoryW(wpath, &sa);
        DWORD err = made ? 0 : GetLastError();
        if (sd != NULL) {
            LocalFree(sd);
        }
        free(wpath);
        if (made) {
            return 1;
        }
        if (sd == NULL || err != ERROR_ALREADY_EXISTS) {
            SetLastError(err);
            return 0;
        }
    }
    return 0;
}

struct pal_file_lock {
    HANDLE h;
};

int pal_fs_lock(const char* path, int exclusive, int blocking, pal_file_lock_t** out) {
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return 0;
    }
    HANDLE h = CreateFileW(wpath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    /* The whole file, as flock: offset 0, the largest length. Locks belong to
     * the handle, so a second open in this same process contends too. */
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    DWORD flags = (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0) | (blocking ? 0 : LOCKFILE_FAIL_IMMEDIATELY);
    if (!LockFileEx(h, flags, 0, MAXDWORD, MAXDWORD, &ov)) {
        int would_block = (GetLastError() == ERROR_LOCK_VIOLATION);
        CloseHandle(h);
        return would_block ? -1 : 0;
    }
    pal_file_lock_t* lock = (pal_file_lock_t*)malloc(sizeof(pal_file_lock_t));
    if (lock == NULL) {
        UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov);
        CloseHandle(h);
        return 0;
    }
    lock->h = h;
    *out = lock;
    return 1;
}

void pal_fs_unlock(pal_file_lock_t* lock) {
    if (lock != NULL) {
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        UnlockFileEx(lock->h, 0, MAXDWORD, MAXDWORD, &ov);
        CloseHandle(lock->h);
        free(lock);
    }
}

/* ---- File descriptors, pipes and redirection ------------------------------------------ */
/* A CRT call on a bad fd (negative, past the table, closed) runs the CRT's
 * invalid parameter handler, which by default ends the process -- where POSIX
 * just answers EBADF. Every fd call that may see a caller's fd runs with a
 * thread-local no-op invalid parameter handler instead, so it
 * fails with -1/EBADF like on POSIX. */
static void __cdecl pal_win32_iph_noop(const wchar_t* expr, const wchar_t* func, const wchar_t* file,
                                       unsigned int line, uintptr_t reserved) {
    (void)expr;
    (void)func;
    (void)file;
    (void)line;
    (void)reserved;
}

#define PAL_WIN32_IPH_BEGIN \
    _invalid_parameter_handler pal_iph_old = _set_thread_local_invalid_parameter_handler(pal_win32_iph_noop)
#define PAL_WIN32_IPH_END _set_thread_local_invalid_parameter_handler(pal_iph_old)

static HANDLE pal_win32_osfhandle(int fd) {
    PAL_WIN32_IPH_BEGIN;
    intptr_t h = _get_osfhandle(fd);
    PAL_WIN32_IPH_END;
    return (HANDLE)h;
}

/* The read ends of the pipes a child writes to (pal_win32_child_stream): named pipes opened
 * for overlapped I/O, so that a wait for their data blocks on an event instead of scanning
 * them (an anonymous pipe has nothing to wait on). Known by their handle, checked against
 * the descriptor's at each use; forgotten when closed (pal_fd_close). */
#define PAL_WIN32_OVL_MAX 64
static SRWLOCK g_pal_ovl_lock = SRWLOCK_INIT;
static HANDLE g_pal_ovl[PAL_WIN32_OVL_MAX];

static int pal_win32_ovl_add(HANDLE h) {
    int ok = 0;
    AcquireSRWLockExclusive(&g_pal_ovl_lock);
    for (int i = 0; i < PAL_WIN32_OVL_MAX && !ok; i++) {
        if (g_pal_ovl[i] == NULL) {
            g_pal_ovl[i] = h;
            ok = 1;
        }
    }
    ReleaseSRWLockExclusive(&g_pal_ovl_lock);
    return ok;
}

static void pal_win32_ovl_forget(HANDLE h) {
    AcquireSRWLockExclusive(&g_pal_ovl_lock);
    for (int i = 0; i < PAL_WIN32_OVL_MAX; i++) {
        if (g_pal_ovl[i] == h) {
            g_pal_ovl[i] = NULL;
        }
    }
    ReleaseSRWLockExclusive(&g_pal_ovl_lock);
}

static int pal_win32_ovl_known(HANDLE h) {
    int known = 0;
    AcquireSRWLockShared(&g_pal_ovl_lock);
    for (int i = 0; i < PAL_WIN32_OVL_MAX && !known; i++) {
        known = (g_pal_ovl[i] == h);
    }
    ReleaseSRWLockShared(&g_pal_ovl_lock);
    return known && GetFileType(h) == FILE_TYPE_PIPE;
}

/* A read of an overlapped pipe, waited for here: what _read gives -- the bytes, 0 at the
 * end (the writer gone), -1 on an error. Its own event: two threads may read and wait at
 * once. */
static long pal_win32_ovl_read(HANDLE h, void* buf, DWORD n) {
    if (n == 0) {
        return 0;   /* a zero-byte read would wait for data */
    }
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (ov.hEvent == NULL) {
        return -1;
    }
    DWORD got = 0;
    long r = -1;
    if (ReadFile(h, buf, n, NULL, &ov) || GetLastError() == ERROR_IO_PENDING) {
        if (GetOverlappedResult(h, &ov, &got, TRUE)) {
            r = (long)got;
        } else if (GetLastError() == ERROR_BROKEN_PIPE) {
            r = 0;
        }
    } else if (GetLastError() == ERROR_BROKEN_PIPE) {
        r = 0;
    }
    CloseHandle(ov.hEvent);
    return r;
}

long pal_fd_read(int fd, void* buf, size_t len) {
    unsigned int n = (len > 0x7FFFFFFFu) ? 0x7FFFFFFFu : (unsigned int)len;
    HANDLE h = pal_win32_osfhandle(fd);
    if (h != INVALID_HANDLE_VALUE && pal_win32_ovl_known(h)) {
        return pal_win32_ovl_read(h, buf, (DWORD)n);
    }
    PAL_WIN32_IPH_BEGIN;
    int got = _read(fd, buf, n);
    PAL_WIN32_IPH_END;
    return (got < 0) ? -1 : (long)got;
}

int pal_fd_write_all(int fd, const void* data, size_t len) {
    const char* p = (const char*)data;
    while (len > 0) {
        unsigned int chunk = (len > 0x7FFFFFFFu) ? 0x7FFFFFFFu : (unsigned int)len;
        PAL_WIN32_IPH_BEGIN;
        int n = _write(fd, p, chunk);
        PAL_WIN32_IPH_END;
        if (n <= 0) {
            return 0;
        }
        p += n;
        len -= (size_t)n;
    }
    return 1;
}

void pal_fd_close(int fd) {
    if (fd >= 0) {
        HANDLE h = pal_win32_osfhandle(fd);
        if (h != INVALID_HANDLE_VALUE) {
            pal_win32_ovl_forget(h);
        }
        PAL_WIN32_IPH_BEGIN;
        _close(fd);
        PAL_WIN32_IPH_END;
    }
}

int pal_fd_set_private(int fd) {
    HANDLE h = pal_win32_osfhandle(fd);
    return h != INVALID_HANDLE_VALUE && SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0) != 0;
}

int pal_fd_dup_private(int fd) {
    PAL_WIN32_IPH_BEGIN;
    int copy = _dup(fd);
    PAL_WIN32_IPH_END;
    if (copy >= 0) {
        _setmode(copy, _O_BINARY);
        pal_fd_set_private(copy);
    }
    return copy;
}

int pal_fd_pipe(int fds[2]) {
    return _pipe(fds, 65536, _O_BINARY) == 0;
}

int pal_fd_redirect(int from, int to) {
    PAL_WIN32_IPH_BEGIN;
    int ok = _dup2(from, to) == 0;
    PAL_WIN32_IPH_END;
    return ok;
}

int pal_fd_open_null(int writable) {
    return _open("NUL", (writable ? _O_WRONLY : _O_RDONLY) | _O_BINARY);
}

int pal_fd_create(const char* path) {
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return -1;
    }
    int fd = _wopen(wpath, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
    free(wpath);
    return fd;
}

/* Whether a read on `fd` would not block: data in a pipe, or a pipe whose
 * writer is gone (the read then reports end of file). Anything that is not a
 * pipe never blocks for long and counts as readable. */
static int pal_win32_fd_readable(int fd) {
    HANDLE h = pal_win32_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) {
        return 1; /* let the read report the error */
    }
    if (GetFileType(h) != FILE_TYPE_PIPE) {
        return 1;
    }
    DWORD avail = 0;
    if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) {
        return 1; /* broken pipe: end of file */
    }
    return avail > 0;
}

/* Waits until one of `fds` is readable, `timeout_ms` at most (< 0: no bound), and marks
 * each in `readable`; how many are. An overlapped pipe (a child's output) is waited on: a
 * zero-byte read of it ends once data is there or its writer is gone, without taking any
 * byte, and is cancelled when the wait ends otherwise. An anonymous pipe has nothing to
 * wait on and is scanned every 5 ms, as before. Anything else counts as readable. */
#define PAL_WIN32_WAIT_MAX 8
static int pal_win32_wait_readable(const int* fds, int n, int* readable, int64_t timeout_ms) {
    if (n <= 0 || n > PAL_WIN32_WAIT_MAX) {
        return -1;
    }
    HANDLE hs[PAL_WIN32_WAIT_MAX];
    OVERLAPPED ovs[PAL_WIN32_WAIT_MAX];
    int pending[PAL_WIN32_WAIT_MAX];
    HANDLE events[PAL_WIN32_WAIT_MAX];
    int event_of[PAL_WIN32_WAIT_MAX];
    int ne = 0;
    int scanned = 0;
    int count = 0;
    static char zero_buf[1];
    for (int k = 0; k < n; k++) {
        readable[k] = 0;
        pending[k] = 0;
        ovs[k].hEvent = NULL;
        hs[k] = pal_win32_osfhandle(fds[k]);
        if (hs[k] != INVALID_HANDLE_VALUE && pal_win32_ovl_known(hs[k])) {
            memset(&ovs[k], 0, sizeof(ovs[k]));
            ovs[k].hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
            if (ovs[k].hEvent == NULL) {
                readable[k] = 1;   /* let the read wait */
            } else if (!ReadFile(hs[k], zero_buf, 0, NULL, &ovs[k]) && GetLastError() == ERROR_IO_PENDING) {
                pending[k] = 1;
                events[ne] = ovs[k].hEvent;
                event_of[ne] = k;
                ne++;
            } else {
                readable[k] = 1;   /* data, the end, or an error: the read reports it */
            }
        } else if (hs[k] != INVALID_HANDLE_VALUE && GetFileType(hs[k]) == FILE_TYPE_PIPE) {
            scanned = 1;
            readable[k] = pal_win32_fd_readable(fds[k]);
        } else {
            readable[k] = 1;
        }
        count += readable[k];
    }
    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)(timeout_ms < 0 ? 0 : timeout_ms);
    while (count == 0) {
        DWORD slice = INFINITE;
        if (timeout_ms >= 0) {
            ULONGLONG now = GetTickCount64();
            slice = (now >= deadline) ? 0 : (DWORD)(deadline - now);
        }
        if (scanned && (slice == INFINITE || slice > 5)) {
            slice = 5;
        }
        if (ne > 0) {
            DWORD r = WaitForMultipleObjects((DWORD)ne, events, FALSE, slice);
            if (r == WAIT_FAILED) {
                count = -1;
                break;
            }
        } else {
            Sleep(slice);
        }
        for (int e = 0; e < ne; e++) {
            if (WaitForSingleObject(events[e], 0) == WAIT_OBJECT_0) {
                readable[event_of[e]] = 1;
                count++;
            }
        }
        for (int k = 0; scanned && k < n; k++) {
            if (!pending[k] && !readable[k] && ovs[k].hEvent == NULL) {
                readable[k] = pal_win32_fd_readable(fds[k]);
                count += readable[k];
            }
        }
        if (count == 0 && timeout_ms >= 0 && GetTickCount64() >= deadline) {
            break;
        }
    }
    for (int k = 0; k < n; k++) {
        if (pending[k]) {
            DWORD got;
            if (!readable[k]) {
                CancelIoEx(hs[k], &ovs[k]);
            }
            GetOverlappedResult(hs[k], &ovs[k], &got, TRUE);   /* retired before its OVERLAPPED goes */
        }
        if (ovs[k].hEvent != NULL) {
            CloseHandle(ovs[k].hEvent);
        }
    }
    return count;
}

int pal_fd_wait_readable(const int* fds, int n, int* readable) {
    return pal_win32_wait_readable(fds, n, readable, -1);
}

int pal_fd_ready(int fd, int64_t timeout_ms) {
    int readable = 0;
    return pal_win32_wait_readable(&fd, 1, &readable, timeout_ms < 0 ? 0 : timeout_ms) > 0;
}

/* ---- Child processes -------------------------------------------------------------- */
struct pal_process {
    HANDLE h;       /* NULL once the exit code is known (pal_win32_process_ended) */
    HANDLE job;     /* the child's own job, holding what it starts; NULL when it could not
                     * join one (the VM in a job that forbids nesting): then the kill ends
                     * the child alone */
    DWORD pid;
    ULONGLONG start; /* its start time (FILETIME), 0 when unknown: what it started is found by it */
    int32_t code;   /* the exit code, once h is NULL */
    int end_sig;    /* the signal the VM ended it with (9, 15), 0 while it ended by itself */
    HANDLE term_ev; /* its SIGTERM event and the event it sets once it listens (a child VM,
                     * pal_win32_term_listen); NULL once it ended, or when they could not be made */
    HANDLE ready_ev;
};

/* Growable UTF-8 buffer for building the command line. */
typedef struct {
    char* p;
    size_t len;
    size_t cap;
    int failed;
} pal_win32_buf_t;

static void pal_win32_buf_add(pal_win32_buf_t* b, const char* s, size_t n) {
    if (b->failed) {
        return;
    }
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + n + 1) {
            cap *= 2;
        }
        char* grown = (char*)realloc(b->p, cap);
        if (grown == NULL) {
            b->failed = 1;
            return;
        }
        b->p = grown;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = '\0';
}

static void pal_win32_buf_repeat(pal_win32_buf_t* b, char c, size_t n) {
    for (size_t i = 0; i < n; i++) {
        pal_win32_buf_add(b, &c, 1);
    }
}

/* One argument, quoted by the MS C runtime's parsing rules -- the algorithm
 * every Windows launcher uses: quotes only when there is a space or a
 * tab (or nothing at all), backslashes doubled only before a quote. A line
 * break too, which the C runtime keeps but an MSYS program like Git's `sh`
 * takes for a separator. */
static void pal_win32_quote_arg(pal_win32_buf_t* b, const char* arg) {
    int needquote = (arg[0] == '\0') || strpbrk(arg, " \t\r\n") != NULL;
    if (needquote) {
        pal_win32_buf_add(b, "\"", 1);
    }
    size_t backslashes = 0;
    for (const char* c = arg; *c != '\0'; c++) {
        if (*c == '\\') {
            backslashes++;
        } else if (*c == '"') {
            pal_win32_buf_repeat(b, '\\', backslashes * 2 + 1);
            pal_win32_buf_add(b, "\"", 1);
            backslashes = 0;
        } else {
            pal_win32_buf_repeat(b, '\\', backslashes);
            backslashes = 0;
            pal_win32_buf_add(b, c, 1);
        }
    }
    pal_win32_buf_repeat(b, '\\', needquote ? backslashes * 2 : backslashes);
    if (needquote) {
        pal_win32_buf_add(b, "\"", 1);
    }
}

/* The value of `key` for the child: from its new environment when there is one (names
 * compared without case, as Windows does), else this process's. malloc'd, or NULL. */
static char* pal_win32_child_env(const pal_spawn_spec_t* spec, const char* key) {
    if (spec->env_count == 0) {
        return pal_env_get(key);
    }
    size_t klen = strlen(key);
    for (int i = 0; i < spec->env_count; i++) {
        const char* e = spec->env[i];
        if (_strnicmp(e, key, klen) == 0 && e[klen] == '=') {
            return _strdup(e + klen + 1);
        }
    }
    return NULL;
}

/* 1 when `path` (UTF-8) is a file, not a directory. */
static int pal_win32_is_file(const char* path) {
    wchar_t* w = pal_win32_widen(path);
    DWORD a = (w != NULL) ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    free(w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

/* The file a shell would run for a bare `name`, once CreateProcessW's own search (which
 * adds `.exe` alone) found nothing: each directory of the child's PATH in order, the name
 * itself when it has an extension, then the name with each extension of PATHEXT
 * (".COM;.EXE;.BAT;.CMD" without one) -- so that `npm` finds `npm.cmd`, as execvp finds a
 * script on POSIX. Not the working directory, which is no directory of PATH. A name with a
 * directory or a drive is not searched. malloc'd UTF-8, or NULL. */
static char* pal_win32_find_program(const pal_spawn_spec_t* spec) {
    const char* name = spec->program;
    if (name[0] == '\0' || strpbrk(name, "/\\:") != NULL) {
        return NULL;
    }
    char* path = pal_win32_child_env(spec, "PATH");
    char* pathext = pal_win32_child_env(spec, "PATHEXT");
    const char* exts = (pathext != NULL && pathext[0] != '\0') ? pathext : ".COM;.EXE;.BAT;.CMD";
    int has_ext = strchr(name, '.') != NULL;
    char* found = NULL;
    const char* p = path;
    while (p != NULL && found == NULL) {
        const char* end = strchr(p, ';');
        size_t dlen = (end != NULL) ? (size_t)(end - p) : strlen(p);
        if (dlen >= 2 && p[0] == '"' && p[dlen - 1] == '"') {
            p++;                                       /* a quoted entry, as cmd takes it */
            dlen -= 2;
        }
        if (dlen > 0) {
            size_t cap = dlen + strlen(name) + strlen(exts) + 3;
            char* cand = (char*)malloc(cap);
            if (cand != NULL) {
                int sep = (p[dlen - 1] == '\\' || p[dlen - 1] == '/');
                int base = snprintf(cand, cap, "%.*s%s%s", (int)dlen, p, sep ? "" : "\\", name);
                if (has_ext && pal_win32_is_file(cand)) {
                    found = cand;
                }
                const char* x = exts;
                while (found == NULL && x != NULL && *x != '\0') {
                    const char* xend = strchr(x, ';');
                    size_t xlen = (xend != NULL) ? (size_t)(xend - x) : strlen(x);
                    if (xlen > 0) {
                        snprintf(cand + base, cap - (size_t)base, "%.*s", (int)xlen, x);
                        if (pal_win32_is_file(cand)) {
                            found = cand;
                        }
                    }
                    x = (xend != NULL) ? xend + 1 : NULL;
                }
                if (found == NULL) {
                    free(cand);
                }
            }
        }
        p = (end != NULL) ? end + 1 : NULL;
    }
    free(path);
    free(pathext);
    return found;
}

/* 1 when `path` names a batch file, which CreateProcessW would hand to cmd with its
 * arguments as they are. */
static int pal_win32_is_batch(const char* path) {
    size_t n = strlen(path);
    return n >= 4 && (_stricmp(path + n - 4, ".bat") == 0 || _stricmp(path + n - 4, ".cmd") == 0);
}

/* One argument of a batch file, for the line cmd reads (pal_win32_batch_line): quoted
 * unless it holds only letters, digits and #$*+-./:?@\_ (and other characters than
 * ASCII, C1 controls excepted), a quote inside doubled, and each % written %%cd:~,% -- an
 * empty substring of %cd% that cmd expands to nothing, so that %NAME% inside is never
 * expanded. The rules of Rust's standard library since CVE-2024-24576 (BatBadBut): cmd
 * would otherwise take & | < > ^ in an argument for its own syntax, or expand a
 * variable in it. 0 for a line break, which ends cmd's line and cannot be escaped. */
static int pal_win32_batch_arg(pal_win32_buf_t* b, const char* arg) {
    static const char unquoted[] = "#$*+-./:?@\\_";
    int quote = arg[0] == '\0' || arg[strlen(arg) - 1] == '\\';
    for (const unsigned char* c = (const unsigned char*)arg; *c != '\0'; c++) {
        if (*c == '\n' || *c == '\r') {
            return 0;
        }
        if (*c < 0x80 && !isalnum(*c) && strchr(unquoted, *c) == NULL) {
            quote = 1;
        }
        if (*c == 0xC2 && c[1] >= 0x80 && c[1] <= 0x9F) {
            quote = 1;                                 /* U+0080..U+009F */
        }
    }
    if (quote) {
        pal_win32_buf_add(b, "\"", 1);
    }
    size_t backslashes = 0;
    for (const char* c = arg; *c != '\0'; c++) {
        if (*c == '\\') {
            backslashes++;
        } else {
            if (*c == '"') {
                pal_win32_buf_repeat(b, '\\', backslashes);
                pal_win32_buf_add(b, "\"", 1);
            } else if (*c == '%') {
                pal_win32_buf_add(b, "%%cd:~,", 7);
            }
            backslashes = 0;
        }
        pal_win32_buf_add(b, c, 1);
    }
    if (quote) {
        pal_win32_buf_repeat(b, '\\', backslashes);
        pal_win32_buf_add(b, "\"", 1);
    }
    return 1;
}

/* The line that runs the batch file `script` with `spec`'s arguments through cmd, whose
 * full path goes in `app`: `cmd.exe /e:ON /v:OFF /d /c ""script" args"` -- extensions on
 * (the %cd% above needs them), delayed expansion off (no !NAME!), no AutoRun. 0 with
 * ERROR_INVALID_PARAMETER when an argument cannot be passed safely. */
static int pal_win32_batch_line(pal_win32_buf_t* b, const char* script, const pal_spawn_spec_t* spec, wchar_t* app, size_t app_cap) {
    UINT n = GetSystemDirectoryW(app, (UINT)app_cap);
    if (n == 0 || n + 9 > app_cap) {
        return 0;
    }
    wcscpy(app + n, L"\\cmd.exe");
    if (strchr(script, '"') != NULL || script[strlen(script) - 1] == '\\') {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    pal_win32_buf_add(b, "cmd.exe /e:ON /v:OFF /d /c \"\"", 29);
    pal_win32_buf_add(b, script, strlen(script));
    pal_win32_buf_add(b, "\"", 1);
    for (int i = 0; i < spec->arg_count; i++) {
        pal_win32_buf_add(b, " ", 1);
        if (!pal_win32_batch_arg(b, spec->args[i])) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return 0;
        }
    }
    pal_win32_buf_add(b, "\"", 1);
    return 1;
}

/* An inheritable handle for the child's stream `i` per `mode`, and this
 * process's end of a pipe in *parent (NULL if none). NULL on failure. */
/* A pipe the child writes to and this process reads with overlapped I/O: a named pipe,
 * its user's alone, one instance, local clients only, the child's end connected at once
 * (nobody else can take the instance). Its read end is known as overlapped
 * (pal_win32_ovl_add). 0 when it cannot be made: an anonymous pipe then. */
static int pal_win32_overlapped_pipe(HANDLE* rd, HANDLE* wr, SECURITY_ATTRIBUTES* child_sa) {
    static volatile LONG serial = 0;
    char rnd[9];
    pal_win32_random_name(rnd);
    wchar_t name[96];
    swprintf(name, 96, L"\\\\.\\pipe\\kqvm-%lu-%ld-%hs", (unsigned long)GetCurrentProcessId(),
             (long)InterlockedIncrement(&serial), rnd);
    PSECURITY_DESCRIPTOR sd = pal_win32_owner_only_sd(0);
    if (sd == NULL) {
        return 0;
    }
    SECURITY_ATTRIBUTES psa = {sizeof(psa), sd, FALSE};
    HANDLE r = CreateNamedPipeW(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                1, 0, 65536, 0, &psa);
    LocalFree(sd);
    if (r == INVALID_HANDLE_VALUE) {
        return 0;
    }
    HANDLE w = CreateFileW(name, GENERIC_WRITE, 0, child_sa, OPEN_EXISTING, 0, NULL);
    if (w == INVALID_HANDLE_VALUE || !pal_win32_ovl_add(r)) {
        if (w != INVALID_HANDLE_VALUE) {
            CloseHandle(w);
        }
        CloseHandle(r);
        return 0;
    }
    *rd = r;
    *wr = w;
    return 1;
}

static HANDLE pal_win32_child_stream(int i, int mode, HANDLE* parent) {
    *parent = NULL;
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    if (mode == PAL_STDIO_NULL) {
        HANDLE h = CreateFileW(L"NUL", i == 0 ? GENERIC_READ : GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &sa, OPEN_EXISTING, 0, NULL);
        return (h == INVALID_HANDLE_VALUE) ? NULL : h;
    }
    if (mode == PAL_STDIO_PIPE && i > 0) {
        HANDLE rd, wr;
        if (pal_win32_overlapped_pipe(&rd, &wr, &sa)) {
            *parent = rd;   /* never inherited: made without */
            return wr;
        }
        /* else an anonymous pipe, scanned as before */
    }
    if (mode == PAL_STDIO_PIPE) {
        HANDLE rd, wr;
        if (!CreatePipe(&rd, &wr, &sa, 0)) {
            return NULL;
        }
        HANDLE mine = (i == 0) ? wr : rd;
        SetHandleInformation(mine, HANDLE_FLAG_INHERIT, 0); /* the child never gets our end */
        *parent = mine;
        return (i == 0) ? rd : wr;
    }
    /* Inherit: an inheritable duplicate of our own standard handle (it may
     * itself not be inheritable -- a pipe the DAP server made private). */
    static const DWORD std_ids[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    HANDLE ours = GetStdHandle(std_ids[i]);
    HANDLE dup = NULL;
    if (ours == NULL || ours == INVALID_HANDLE_VALUE ||
        !DuplicateHandle(GetCurrentProcess(), ours, GetCurrentProcess(), &dup, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
        return INVALID_HANDLE_VALUE; /* no such stream here (a GUI process): the child gets none either */
    }
    return dup;
}

/* The 32 bits read as signed: `exit -1` reads -1, as %ERRORLEVEL% does, and a crash keeps
 * its NTSTATUS (0xC0000005 reads -1073741819) -- saturated to INT32_MAX, every crash would
 * read alike. Windows has no signals: `process` does not read a
 * negative code as one there. */
static int32_t pal_win32_exit_code(DWORD code) {
    return (int32_t)code;
}

/* The sockets the program made inheritable: the only handles besides the standard ones that a
 * process it starts gets (PROC_THREAD_ATTRIBUTE_HANDLE_LIST). */
#define PAL_WIN32_INHERIT_MAX 16
static SRWLOCK g_pal_inherit_lock = SRWLOCK_INIT;
static HANDLE g_pal_inherit[PAL_WIN32_INHERIT_MAX];
static DWORD g_pal_inherit_count;

static DWORD pal_win32_inheritable_sockets(HANDLE* out, DWORD cap) {
    AcquireSRWLockShared(&g_pal_inherit_lock);
    DWORD n = g_pal_inherit_count < cap ? g_pal_inherit_count : cap;
    memcpy(out, g_pal_inherit, n * sizeof(HANDLE));
    ReleaseSRWLockShared(&g_pal_inherit_lock);
    return n;
}

/* The SIGTERM events of a child still suspended (pal_win32_term_listen), its user's alone.
 * 0 when one of them already exists (ERROR_ALREADY_EXISTS): another process made it. 1
 * otherwise, the two NULL when they could not be made: the child is then stopped at once,
 * as one that is not a VM. Not static: test_pal.c squats the names. */
int pal_win32_term_events(DWORD pid, HANDLE* term_ev, HANDLE* ready_ev);
int pal_win32_term_events(DWORD pid, HANDLE* term_ev, HANDLE* ready_ev) {
    *term_ev = NULL;
    *ready_ev = NULL;
    PSECURITY_DESCRIPTOR sd = pal_win32_owner_only_sd(0);
    if (sd == NULL) {
        return 1;
    }
    wchar_t term[64];
    wchar_t ready[64];
    pal_win32_term_names(pid, term, ready, 64);
    SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
    int ok = 1;
    SetLastError(0);   /* CreateEventW tells an existing name only by it */
    HANDLE t = CreateEventW(&sa, FALSE, FALSE, term);
    if (t != NULL && GetLastError() == ERROR_ALREADY_EXISTS) {
        ok = 0;
    }
    HANDLE r = NULL;
    if (ok && t != NULL) {
        SetLastError(0);   /* CreateEventW tells an existing name only by it */
        r = CreateEventW(&sa, TRUE, FALSE, ready);
        if (r != NULL && GetLastError() == ERROR_ALREADY_EXISTS) {
            ok = 0;
        }
    }
    LocalFree(sd);
    if (ok && t != NULL && r != NULL) {
        *term_ev = t;
        *ready_ev = r;
        return 1;
    }
    if (t != NULL) {
        CloseHandle(t);
    }
    if (r != NULL) {
        CloseHandle(r);
    }
    if (!ok) {
        SetLastError(ERROR_ALREADY_EXISTS);
    }
    return ok;
}

/* The pseudo-console's functions (Windows 10 1809), looked up once: a VM built with an older
 * SDK compiles, and one run on an older system answers that it has none. */
#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif
typedef HRESULT (WINAPI *pal_win32_pcon_create_fn)(COORD size, HANDLE in, HANDLE out, DWORD flags, void** hpc);
typedef HRESULT (WINAPI *pal_win32_pcon_resize_fn)(void* hpc, COORD size);
typedef void (WINAPI *pal_win32_pcon_close_fn)(void* hpc);
static INIT_ONCE g_pal_pcon_once = INIT_ONCE_STATIC_INIT;
static pal_win32_pcon_create_fn g_pal_pcon_create = NULL;
static pal_win32_pcon_resize_fn g_pal_pcon_resize = NULL;
static pal_win32_pcon_close_fn g_pal_pcon_close = NULL;

static BOOL CALLBACK pal_win32_pcon_lookup(PINIT_ONCE once, PVOID param, PVOID* context) {
    (void)once;
    (void)param;
    (void)context;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (k32 != NULL) {
        /* function pointer to function pointer through memcpy, without the pedantic cast */
        FARPROC found[3];
        found[0] = GetProcAddress(k32, "CreatePseudoConsole");
        found[1] = GetProcAddress(k32, "ResizePseudoConsole");
        found[2] = GetProcAddress(k32, "ClosePseudoConsole");
        pal_win32_pcon_create_fn create = NULL;
        pal_win32_pcon_resize_fn resize = NULL;
        pal_win32_pcon_close_fn close_fn = NULL;
        memcpy(&create, &found[0], sizeof(create));
        memcpy(&resize, &found[1], sizeof(resize));
        memcpy(&close_fn, &found[2], sizeof(close_fn));
        if (create != NULL && resize != NULL && close_fn != NULL) {
            g_pal_pcon_create = create;
            g_pal_pcon_resize = resize;
            g_pal_pcon_close = close_fn;
        }
    }
    return TRUE;
}

int pal_pty_available(void) {
    InitOnceExecuteOnce(&g_pal_pcon_once, pal_win32_pcon_lookup, NULL, NULL);
    return g_pal_pcon_create != NULL;
}

/* Whether this process is in a job that lets its children leave it when they are created
 * with CREATE_BREAKAWAY_FROM_JOB: the one pal_win32_process_spawn makes, or the launcher's
 * (koloq_launcher_win32.c). A job that does not allow it -- kqvm-confine's, a CI runner's --
 * keeps them, and asking would fail the creation (ERROR_ACCESS_DENIED). */
static int pal_win32_job_may_be_left(void) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
    return QueryInformationJobObject(NULL, JobObjectExtendedLimitInformation, &limits, sizeof(limits), NULL)
        && (limits.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_BREAKAWAY_OK) != 0;
}

/* CreateProcessW for a child: when this process's job may be left, out of it. A job around
 * that one may still refuse (ERROR_ACCESS_DENIED): the child is then created in the jobs of
 * this process, as when none may be left. `cmd` is given again as it was: CreateProcessW may
 * write in it. */
static BOOL pal_win32_create_child(const wchar_t* app, wchar_t* cmd, BOOL inherit, DWORD flags, wchar_t* env,
                                   const wchar_t* cwd, STARTUPINFOW* si, PROCESS_INFORMATION* pi) {
    if (pal_win32_job_may_be_left()) {
        wchar_t* copy = _wcsdup(cmd);
        BOOL ok = copy != NULL
            && CreateProcessW(app, copy, NULL, NULL, inherit, flags | CREATE_BREAKAWAY_FROM_JOB, env, cwd, si, pi);
        DWORD err = (copy != NULL) ? GetLastError() : ERROR_NOT_ENOUGH_MEMORY;
        free(copy);
        if (ok || err != ERROR_ACCESS_DENIED) {
            SetLastError(err);
            return ok;
        }
    }
    return CreateProcessW(app, cmd, NULL, NULL, inherit, flags, env, cwd, si, pi);
}

static ULONGLONG pal_win32_start_time(DWORD pid);

/* pal_process_spawn, and pal_pty_spawn's with `hpc` not NULL: the pseudo-console the child
 * is attached to, which gives it its three standard streams (spec->stdio is then not read). */
static pal_process_t* pal_win32_process_spawn(const pal_spawn_spec_t* spec, int parent_fds[3], void* hpc) {
    HANDLE child[3] = {NULL, NULL, NULL};
    HANDLE parent[3] = {NULL, NULL, NULL};
    pal_process_t* proc = NULL;
    wchar_t* wcmd = NULL;
    wchar_t* wcwd = NULL;
    wchar_t* wenv = NULL;
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    pal_win32_buf_t cmd = {NULL, 0, 0, 0};
    char* found = NULL;      /* the program found on the PATH (pal_win32_find_program) */
    wchar_t* wfound = NULL;
    wchar_t wapp[MAX_PATH];  /* cmd.exe, for a batch file */
    wapp[0] = L'\0';
    int ok = 0;

    for (int i = 0; i < 3; i++) {
        parent_fds[i] = -1;
        if (hpc != NULL) {
            child[i] = INVALID_HANDLE_VALUE;   /* no stream of ours: the pseudo-console's */
            continue;
        }
        child[i] = pal_win32_child_stream(i, spec->stdio[i], &parent[i]);
        if (child[i] == NULL) {
            goto done;
        }
    }

    /* The command line. */
    if (spec->shell) {
        /* Exactly subprocess's shell=True: '{} /c "{}"'.format(COMSPEC, cmd) */
        char* comspec = pal_env_get("COMSPEC");
        const char* sh = (comspec != NULL && comspec[0] != '\0') ? comspec : "cmd.exe";
        pal_win32_buf_add(&cmd, sh, strlen(sh));
        pal_win32_buf_add(&cmd, " /c \"", 5);
        pal_win32_buf_add(&cmd, spec->program, strlen(spec->program));
        pal_win32_buf_add(&cmd, "\"", 1);
        free(comspec);
    } else if (pal_win32_is_batch(spec->program)) {
        /* A batch file named as such: through cmd, its arguments escaped, never as
         * CreateProcessW would run it (cmd with the arguments as they are). */
        found = pal_win32_find_program(spec);
        if (!pal_win32_batch_line(&cmd, (found != NULL) ? found : spec->program, spec, wapp, sizeof(wapp) / sizeof(wapp[0]))) {
            goto done;
        }
    } else {
        pal_win32_quote_arg(&cmd, spec->program);
        for (int i = 0; i < spec->arg_count; i++) {
            pal_win32_buf_add(&cmd, " ", 1);
            pal_win32_quote_arg(&cmd, spec->args[i]);
        }
    }
    if (cmd.failed || (wcmd = pal_win32_widen(cmd.p)) == NULL) {
        goto done;
    }
    if (spec->cwd != NULL && spec->cwd[0] != '\0' && (wcwd = pal_win32_widen(spec->cwd)) == NULL) {
        goto done;
    }

    /* The environment, when replaced: "K=V\0...\0\0" in UTF-16. */
    if (spec->env_count > 0) {
        size_t total = 1;
        wchar_t** parts = (wchar_t**)calloc((size_t)spec->env_count, sizeof(wchar_t*));
        int env_ok = parts != NULL;
        for (int i = 0; env_ok && i < spec->env_count; i++) {
            parts[i] = pal_win32_widen(spec->env[i]);
            env_ok = parts[i] != NULL;
            if (env_ok) {
                total += wcslen(parts[i]) + 1;
            }
        }
        if (env_ok && (wenv = (wchar_t*)malloc(total * sizeof(wchar_t))) != NULL) {
            size_t at = 0;
            for (int i = 0; i < spec->env_count; i++) {
                size_t n = wcslen(parts[i]) + 1;
                memcpy(wenv + at, parts[i], n * sizeof(wchar_t));
                at += n;
            }
            wenv[at] = L'\0';
        }
        for (int i = 0; parts != NULL && i < spec->env_count; i++) {
            free(parts[i]);
        }
        free(parts);
        if (wenv == NULL) {
            goto done;
        }
    }

    /* Inherit exactly the standard handles that exist, and the sockets the program made
     * inheritable (pal_socket_set_inheritable), nothing else. */
    HANDLE list[3 + PAL_WIN32_INHERIT_MAX];
    DWORD list_n = 0;
    for (int i = 0; i < 3; i++) {
        int seen = 0;
        for (DWORD k = 0; k < list_n; k++) {
            seen |= (list[k] == child[i]);
        }
        if (child[i] != INVALID_HANDLE_VALUE && !seen) {
            list[list_n++] = child[i];
        }
    }
    list_n += pal_win32_inheritable_sockets(list + list_n, PAL_WIN32_INHERIT_MAX);
    SIZE_T attr_size = 0;
    DWORD attr_count = (hpc != NULL) ? 2 : 1;
    InitializeProcThreadAttributeList(NULL, attr_count, 0, &attr_size);
    attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attr_size);
    if (attrs == NULL || !InitializeProcThreadAttributeList(attrs, attr_count, 0, &attr_size)) {
        free(attrs);
        attrs = NULL;
        goto done;
    }
    if (list_n > 0 &&
        !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, list_n * sizeof(HANDLE), NULL, NULL)) {
        goto done;
    }
    if (hpc != NULL &&
        !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof(void*), NULL, NULL)) {
        goto done;
    }

    STARTUPINFOEXW si;
    memset(&si, 0, sizeof(si));
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = (child[0] == INVALID_HANDLE_VALUE) ? NULL : child[0];
    si.StartupInfo.hStdOutput = (child[1] == INVALID_HANDLE_VALUE) ? NULL : child[1];
    si.StartupInfo.hStdError = (child[2] == INVALID_HANDLE_VALUE) ? NULL : child[2];
    if (hpc != NULL) {
        /* Standard handles that are said to be given, and are none: the child then takes
         * the pseudo-console's. Left unsaid, it would be handed the values of this
         * process's own handles, a redirected output among them, and write there or
         * nowhere instead of to its terminal. */
        si.StartupInfo.hStdInput = INVALID_HANDLE_VALUE;
        si.StartupInfo.hStdOutput = INVALID_HANDLE_VALUE;
        si.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
    }
    si.lpAttributeList = attrs;
    PROCESS_INFORMATION pi;
    /* Suspended until it is in its own job, so that what it starts is born in the job
     * too: a kill ends it with the child, as the POSIX process group does -- otherwise
     * `cmd /c "sleep 3 & echo late"` would leave its child running with the pipe held
     * open. The job is the child's group: when this process is itself in a job of that
     * kind (a VM started it), its child leaves that one, as a POSIX child leaves its
     * parent's group for its own, and a kill of this process does not reach it. No
     * KILL_ON_JOB_CLOSE: the VM's exit kills nothing, as on POSIX. Its own process group
     * too, as on POSIX: a SIGINT reaches it alone, as a CTRL_BREAK_EVENT
     * (pal_process_signal), and the console's Ctrl+C does not. */
    DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED | CREATE_NEW_PROCESS_GROUP;
    if (hpc != NULL) {
        /* On a pseudo-console the child is alone on its console already, and a new process
         * group would make it deaf to the Ctrl+C typed there (byte 3 written to it). */
        flags &= ~(DWORD)CREATE_NEW_PROCESS_GROUP;
    }
    const wchar_t* app = (wapp[0] != L'\0') ? wapp : NULL;   /* NULL: CreateProcessW searches */
    if (!pal_win32_create_child(app, wcmd, list_n > 0, flags, wenv, wcwd, &si.StartupInfo, &pi)) {
        /* Not found by CreateProcessW's own search, which keeps its order (the system
         * directories before PATH) and adds `.exe` alone: the PATH with the extensions of
         * PATHEXT, as a shell looks (`npm` is `npm.cmd`). */
        DWORD err = GetLastError();
        if (spec->shell || app != NULL || (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND)
            || (found = pal_win32_find_program(spec)) == NULL) {
            SetLastError(err);
            goto done;
        }
        if (pal_win32_is_batch(found)) {
            free(cmd.p);
            memset(&cmd, 0, sizeof(cmd));
            free(wcmd);
            wcmd = NULL;
            if (!pal_win32_batch_line(&cmd, found, spec, wapp, sizeof(wapp) / sizeof(wapp[0]))
                || cmd.failed || (wcmd = pal_win32_widen(cmd.p)) == NULL) {
                goto done;
            }
            app = wapp;
        } else {
            if ((wfound = pal_win32_widen(found)) == NULL) {
                goto done;
            }
            app = wfound;
        }
        if (!pal_win32_create_child(app, wcmd, list_n > 0, flags, wenv, wcwd, &si.StartupInfo, &pi)) {
            goto done;
        }
    }
    wchar_t job_name[48];
    swprintf(job_name, sizeof(job_name) / sizeof(job_name[0]), L"Local\\KoloqChildJob.%lu", (unsigned long)pi.dwProcessId);
    HANDLE job = CreateJobObjectW(NULL, job_name);
    if (job != NULL && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(job);   /* a stale job of this pid: not ours */
        job = NULL;
    }
    if (job != NULL) {
        /* What the child starts may leave the job by asking to (CREATE_BREAKAWAY_FROM_JOB),
         * as a child VM does for its own children; a shell does not ask. */
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
        memset(&limits, 0, sizeof(limits));
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_BREAKAWAY_OK;
        (void)SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    }
    if (job != NULL && !AssignProcessToJobObject(job, pi.hProcess)) {
        CloseHandle(job);   /* the VM's own job forbids it: the child alone, as before */
        job = NULL;
    }
    HANDLE term_ev = NULL;
    HANDLE ready_ev = NULL;
    if (!pal_win32_term_events(pi.dwProcessId, &term_ev, &ready_ev)) {
        /* Someone made its events first: they would stop it, or fake its listening. It
         * has not run yet; it goes, and the start fails. */
        DWORD err = GetLastError();
        TerminateProcess(pi.hProcess, PAL_WIN32_STOP_CODE);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (job != NULL) {
            CloseHandle(job);
        }
        SetLastError(err);
        goto done;
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    proc = (pal_process_t*)malloc(sizeof(pal_process_t));
    if (proc == NULL) {
        if (job != NULL) {
            CloseHandle(job);
        }
        if (term_ev != NULL) {
            CloseHandle(term_ev);
            CloseHandle(ready_ev);
        }
        CloseHandle(pi.hProcess);
        goto done;
    }
    proc->h = pi.hProcess;
    proc->job = job;
    proc->pid = pi.dwProcessId;
    proc->start = pal_win32_start_time(pi.dwProcessId);
    proc->code = 0;
    proc->end_sig = 0;
    proc->term_ev = term_ev;
    proc->ready_ev = ready_ev;

    /* Our pipe ends become CRT descriptors, binary. */
    for (int i = 0; i < 3; i++) {
        if (parent[i] != NULL) {
            parent_fds[i] = _open_osfhandle((intptr_t)parent[i], (i == 0 ? _O_WRONLY : _O_RDONLY) | _O_BINARY);
            if (parent_fds[i] >= 0) {
                parent[i] = NULL; /* now owned by the descriptor */
            }
        }
    }
    ok = 1;

done:
    for (int i = 0; i < 3; i++) {
        if (child[i] != NULL && child[i] != INVALID_HANDLE_VALUE) {
            CloseHandle(child[i]); /* the child has its own copies */
        }
        if (parent[i] != NULL) {
            pal_win32_ovl_forget(parent[i]);
            CloseHandle(parent[i]);
        }
    }
    if (attrs != NULL) {
        DeleteProcThreadAttributeList(attrs);
        free(attrs);
    }
    free(cmd.p);
    free(wcmd);
    free(wcwd);
    free(wenv);
    free(found);
    free(wfound);
    if (!ok) {
        for (int i = 0; i < 3; i++) {
            pal_fd_close(parent_fds[i]);
            parent_fds[i] = -1;
        }
    }
    return ok ? proc : NULL;
}

pal_process_t* pal_process_spawn(const pal_spawn_spec_t* spec, int parent_fds[3]) {
    return pal_win32_process_spawn(spec, parent_fds, NULL);
}

/* The child has ended with `code`: keep the code and close its handle. The VM
 * keeps a record of every child until it exits; on POSIX a reaped child holds
 * nothing of the system's, here an open handle would stay -- one handle per
 * command a program ran. */
static void pal_win32_close_term_events(pal_process_t* p);

static void pal_win32_process_ended(pal_process_t* p, DWORD code) {
    p->code = pal_win32_exit_code(code);
    if (code != PAL_WIN32_STOP_CODE) {
        p->end_sig = 0;   /* it ended by itself before the stop reached it, or its handler ended it */
    }
    CloseHandle(p->h);
    p->h = NULL;
    pal_win32_close_term_events(p);
    if (p->job != NULL) {
        CloseHandle(p->job);   /* without KILL_ON_JOB_CLOSE: what it left running goes on */
        p->job = NULL;
    }
}

static void pal_win32_close_term_events(pal_process_t* p) {
    if (p->term_ev != NULL) {
        CloseHandle(p->term_ev);
        p->term_ev = NULL;
    }
    if (p->ready_ev != NULL) {
        CloseHandle(p->ready_ev);
        p->ready_ev = NULL;
    }
}

/* SIGTERM to a child VM that listens (pal_win32_term_listen): 1 when asked, 0 when the
 * child does not listen -- not a VM, or not yet started -- and must be stopped at once. */
static int pal_win32_ask_stop(pal_process_t* p) {
    if (p->ready_ev == NULL || WaitForSingleObject(p->ready_ev, 0) != WAIT_OBJECT_0 || !SetEvent(p->term_ev)) {
        return 0;
    }
    if (p->end_sig == 0) {
        p->end_sig = 15;   /* kept if it ends by SIGTERM's default action (PAL_WIN32_STOP_CODE) */
    }
    return 1;
}

/* Whether process `pid` leads a group of its own made by pal_win32_process_spawn (a child VM's
 * own child): it is in the job of that name. Such a process, and what it started, is left alone. */
static int pal_win32_leads_group(DWORD pid) {
    wchar_t name[48];
    swprintf(name, sizeof(name) / sizeof(name[0]), L"Local\\KoloqChildJob.%lu", (unsigned long)pid);
    HANDLE jb = OpenJobObjectW(JOB_OBJECT_QUERY, FALSE, name);
    if (jb == NULL) {
        return 0;
    }
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    BOOL in = FALSE;
    int r = ph != NULL && IsProcessInJob(ph, jb, &in) && in;
    if (ph != NULL) {
        CloseHandle(ph);
    }
    CloseHandle(jb);
    return r;
}

/* Whether process `pid` runs a Koloq VM (an image named kqvm*): what a VM starts with
 * pal_win32_process_spawn leads a group of its own, so it is left alone even when its job
 * cannot be found by name (pal_win32_leads_group). */
static int pal_win32_is_vm(DWORD pid) {
    wchar_t path[MAX_PATH];
    DWORD len = MAX_PATH;
    int r = 0;
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (ph != NULL) {
        if (QueryFullProcessImageNameW(ph, 0, path, &len)) {
            const wchar_t* base = wcsrchr(path, L'\\');
            base = (base != NULL) ? base + 1 : path;
            r = _wcsnicmp(base, L"kqvm", 4) == 0;
        }
        CloseHandle(ph);
    }
    return r;
}

static ULONGLONG pal_win32_start_time(DWORD pid) {
    FILETIME c, e, k, u;
    ULONGLONG t = 0;
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (ph != NULL) {
        if (GetProcessTimes(ph, &c, &e, &k, &u)) {
            t = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
        }
        CloseHandle(ph);
    }
    return t;
}

/* The most processes the sweep follows (the child included): past it, the rest of the
 * descendants is not found and not ended. */
#define PAL_WIN32_SWEEP_MAX 1024

/* What the child started and that left its job: a shell of MSYS/Cygwin asks to leave the job
 * when it may (CREATE_BREAKAWAY_FROM_JOB, which the job allows for a child VM's own children),
 * so TerminateJobObject does not reach its commands. They are found by their parents (a
 * process that started after its parent; a parent's pid may be reused) from the child, and
 * ended, but for a process that leads a group of its own and what it started. `root_start` is
 * the child's start time, taken while it ran (0 when unknown). */
static void pal_win32_sweep_left(DWORD root, ULONGLONG root_start) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD pids[PAL_WIN32_SWEEP_MAX];
    ULONGLONG starts[PAL_WIN32_SWEEP_MAX];
    int skip[PAL_WIN32_SWEEP_MAX];
    int n = 1;
    pids[0] = root;
    starts[0] = root_start;
    skip[0] = 0;
    int again = 1;
    while (again) {   /* until a pass finds no new descendant */
        again = 0;
        PROCESSENTRY32W pe;
        pe.dwSize = sizeof(pe);
        for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
            int known = 0;
            int parent = -1;
            for (int i = 0; i < n; i++) {
                if (pids[i] == pe.th32ProcessID) {
                    known = 1;
                }
                if (pids[i] == pe.th32ParentProcessID && !skip[i]) {
                    parent = i;
                }
            }
            if (known || parent < 0 || n >= PAL_WIN32_SWEEP_MAX || pe.th32ProcessID == 0) {
                continue;
            }
            ULONGLONG st = pal_win32_start_time(pe.th32ProcessID);
            /* a start time that cannot be read is no reason to leave a descendant running */
            if (st != 0 && starts[parent] != 0 && st < starts[parent]) {
                continue;
            }
            pids[n] = pe.th32ProcessID;
            starts[n] = st;
            skip[n] = pal_win32_leads_group(pe.th32ProcessID) || pal_win32_is_vm(pids[parent]);
            n++;
            again = 1;
        }
    }
    CloseHandle(snap);
    for (int i = 1; i < n; i++) {
        if (skip[i]) {
            continue;
        }
        HANDLE ph = OpenProcess(PROCESS_TERMINATE, FALSE, pids[i]);
        if (ph != NULL) {
            TerminateProcess(ph, PAL_WIN32_STOP_CODE);
            CloseHandle(ph);
        }
    }
}

/* The child and what it started in its job, else the child alone, ended with
 * PAL_WIN32_STOP_CODE; `sig` is the signal it stands for (9 or 15), which the status gives
 * (pal_process_end_signal) unless the child had already ended by itself. */
static int pal_win32_process_terminate(pal_process_t* p, int sig) {
    int running = WaitForSingleObject(p->h, 0) == WAIT_TIMEOUT;
    pal_win32_sweep_left(p->pid, p->start);
    int ok = (p->job != NULL && TerminateJobObject(p->job, PAL_WIN32_STOP_CODE))
        || TerminateProcess(p->h, PAL_WIN32_STOP_CODE) != 0;
    /* what the ended processes were starting meanwhile: found by the pids of their parents,
     * which are no longer running */
    pal_win32_sweep_left(p->pid, p->start);
    if (ok && running) {
        p->end_sig = sig;   /* a SIGKILL after a SIGTERM the child did not end by is what ended it */
    }
    return ok;
}

int pal_process_wait(pal_process_t* p, int32_t* out_code) {
    if (p->h == NULL) {
        *out_code = p->code;
        return 1;
    }
    DWORD code;
    if (WaitForSingleObject(p->h, INFINITE) != WAIT_OBJECT_0 || !GetExitCodeProcess(p->h, &code)) {
        return 0;
    }
    pal_win32_process_ended(p, code);
    *out_code = p->code;
    return 1;
}

int pal_process_poll(pal_process_t* p, int32_t* out_code) {
    if (p->h == NULL) {
        *out_code = p->code;
        return 1;
    }
    DWORD r = WaitForSingleObject(p->h, 0);
    if (r == WAIT_TIMEOUT) {
        return 0;
    }
    DWORD code;
    if (r != WAIT_OBJECT_0 || !GetExitCodeProcess(p->h, &code)) {
        return -1;
    }
    pal_win32_process_ended(p, code);
    *out_code = p->code;
    return 1;
}

int pal_process_kill(pal_process_t* p) {
    /* An ended child: nothing to kill, as kill() of a reaped pid on POSIX. */
    return p->h != NULL && pal_win32_process_terminate(p, 9);
}

int pal_process_signal(pal_process_t* p, int os_signum) {
    if (os_signum == SIGTERM && p->h != NULL) {
        /* To a child VM, its SIGTERM; any other child ends at once, as Popen.send_signal does
         * there (TerminateProcess, here of the job). */
        return pal_win32_ask_stop(p) || pal_win32_process_terminate(p, 15);
    }
    if (os_signum == SIGINT && p->h != NULL) {
        /* SIGINT interrupts the child (koloq-mcp's koloq_repl interrupts an entry this way and keeps
         * its session). The child is the leader of its own process group (pal_process_spawn):
         * CTRL_BREAK_EVENT reaches that group alone, through the console the two share, and its VM
         * takes it as SIGINT (kqvm_pal_signal_dispatch). A child without that console (one started
         * detached) gets nothing: 0. */
        return GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, p->pid) != 0;
    }
    return 0;
}

/* SIGTERM, as pal_process_signal's: a child VM gets it, and what it started stays until the
 * grace runs out (the job is ended then); any other child and its job end at once. Nothing
 * left to stop (the child ended) is a success. */
int pal_process_terminate(pal_process_t* p) {
    return p->h == NULL || pal_win32_ask_stop(p) || pal_win32_process_terminate(p, 15);
}

/* The job's processes while it is known; once the child has ended its job is closed
 * (pal_win32_process_ended) and what it left is no longer counted. */
int pal_process_group_alive(pal_process_t* p) {
    if (p->h == NULL) {
        return 0;
    }
    if (p->job != NULL) {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info;
        if (QueryInformationJobObject(p->job, JobObjectBasicAccountingInformation, &info, sizeof(info), NULL)) {
            return info.ActiveProcesses > 0;
        }
    }
    return WaitForSingleObject(p->h, 0) == WAIT_TIMEOUT;
}

int64_t pal_process_id(const pal_process_t* p) {
    return (int64_t)p->pid;
}

int pal_process_end_signal(const pal_process_t* p) {
    return p->h == NULL ? p->end_sig : 0;
}

void pal_process_free(pal_process_t* p) {
    if (p != NULL) {
        if (p->h != NULL) {
            CloseHandle(p->h);
        }
        if (p->job != NULL) {
            CloseHandle(p->job);
        }
        pal_win32_close_term_events(p);
        free(p);
    }
}

/* ---- Pseudo-terminals ----------------------------------------------------------------- */
/* How long a call waits before it looks again at a hang-up and at the child's end. */
#define PAL_WIN32_PTY_SLICE_MS 50

struct pal_pty {
    void* hpc;        /* the pseudo-console; closed by pal_win32_pty_close_console */
    HANDLE in_wr;     /* what is written here is the console's input; NULL once closed */
    int out_fd;       /* the console's output: the read end of an overlapped pipe, as a
                       * child's output is (pal_win32_overlapped_pipe); -1 once closed */
    HANDLE child;     /* a handle of the child of our own, to learn of its end without
                       * touching its record (pal_process_wait closes the record's) */
    SRWLOCK lock;     /* the fields below, the closing of the handles, and every use of hpc */
    int console_closed;   /* ClosePseudoConsole was asked: hpc is no longer to be used */
    int hung_up;      /* pal_pty_hangup was called */
    int busy;         /* calls under way on in_wr or out_fd */
    int ended;        /* the end of the output was read */
    SRWLOCK take_lock;    /* every read of `out_fd`, and the four fields below: what a wait
                           * kept (pal_pty_keep) goes out before what follows */
    unsigned char* kept;  /* what pal_pty_keep read and no pal_pty_read has given yet */
    size_t kept_off;      /* the first byte not given */
    size_t kept_len;      /* the end of what was kept */
    size_t kept_cap;
};

static DWORD WINAPI pal_win32_pty_close_thread(LPVOID hpc) {
    g_pal_pcon_close(hpc);
    return 0;
}

/* Closes the pseudo-console, once: the console host writes what it still had to say, then
 * closes its end of the output pipe -- the end of the output, which a pseudo-console never
 * gives by itself -- and the processes still attached are ended. On its own thread:
 * before Windows 11 24H2 ClosePseudoConsole returns only once the output is read to its
 * end, which is the work of the caller's own thread. */
static void pal_win32_pty_close_console(pal_pty_t* t) {
    void* hpc = NULL;
    AcquireSRWLockExclusive(&t->lock);
    if (!t->console_closed) {
        t->console_closed = 1;
        hpc = t->hpc;
    }
    ReleaseSRWLockExclusive(&t->lock);
    if (hpc != NULL) {
        HANDLE th = CreateThread(NULL, 0, pal_win32_pty_close_thread, hpc, 0, NULL);
        if (th != NULL) {
            CloseHandle(th);
        }
        /* else the console stays until this process ends: nothing here may wait for it */
    }
}

/* Caller holds t->lock. */
static void pal_win32_pty_close_locked(pal_pty_t* t) {
    if (t->in_wr != NULL) {
        CloseHandle(t->in_wr);
        t->in_wr = NULL;
    }
    if (t->out_fd >= 0) {
        pal_fd_close(t->out_fd);
        t->out_fd = -1;
    }
}

static int pal_win32_pty_enter(pal_pty_t* t) {
    AcquireSRWLockExclusive(&t->lock);
    int ok = !t->hung_up;
    if (ok) {
        t->busy++;
    }
    ReleaseSRWLockExclusive(&t->lock);
    return ok;
}

static void pal_win32_pty_leave(pal_pty_t* t) {
    AcquireSRWLockExclusive(&t->lock);
    t->busy--;
    if (t->hung_up && t->busy == 0) {
        pal_win32_pty_close_locked(t);
    }
    ReleaseSRWLockExclusive(&t->lock);
}

static int pal_win32_pty_hung_up(pal_pty_t* t) {
    AcquireSRWLockShared(&t->lock);
    int r = t->hung_up;
    ReleaseSRWLockShared(&t->lock);
    return r;
}

/* Waits `ms` at most for the output: 1 when a read returns at once. Once the child has
 * ended the pseudo-console is closed, which brings the end of the output after what the
 * child wrote. */
static int pal_win32_pty_wait(pal_pty_t* t, int64_t ms) {
    if (pal_fd_ready(t->out_fd, ms)) {
        return 1;
    }
    if (WaitForSingleObject(t->child, 0) != WAIT_TIMEOUT) {
        pal_win32_pty_close_console(t);
    }
    return 0;
}

/* Caller holds t->take_lock. What a wait kept, given first: the count, 0 when none is kept. */
static long pal_win32_pty_take_locked(pal_pty_t* t, void* buf, size_t len) {
    size_t have = t->kept_len - t->kept_off;
    if (have == 0) {
        return 0;
    }
    size_t n = have < len ? have : len;
    memcpy(buf, t->kept + t->kept_off, n);
    t->kept_off += n;
    if (t->kept_off == t->kept_len) {
        t->kept_off = 0;
        t->kept_len = 0;
    }
    return (long)n;
}

static int pal_win32_pty_has_kept(pal_pty_t* t) {
    AcquireSRWLockShared(&t->take_lock);
    int r = t->kept_len > t->kept_off;
    ReleaseSRWLockShared(&t->take_lock);
    return r;
}

long pal_pty_read(pal_pty_t* t, void* buf, size_t len) {
    if (len == 0 || !pal_win32_pty_enter(t)) {
        return 0;
    }
    long n = 0;
    while (!pal_win32_pty_hung_up(t)) {
        AcquireSRWLockExclusive(&t->take_lock);
        n = pal_win32_pty_take_locked(t, buf, len);
        ReleaseSRWLockExclusive(&t->take_lock);
        if (n > 0 || t->ended) {
            break;
        }
        if (pal_win32_pty_wait(t, PAL_WIN32_PTY_SLICE_MS)) {
            /* What is there may have gone to a wait meanwhile: then it was kept, and the
             * next turn gives it. The pipe is read here only while it has bytes, or ended. */
            AcquireSRWLockExclusive(&t->take_lock);
            n = pal_win32_pty_take_locked(t, buf, len);
            if (n == 0 && !t->ended && pal_fd_ready(t->out_fd, 0)) {
                n = pal_fd_read(t->out_fd, buf, len);
                if (n <= 0) {
                    n = 0;
                    t->ended = 1;
                }
            }
            ReleaseSRWLockExclusive(&t->take_lock);
            if (n > 0 || t->ended) {
                break;
            }
        }
    }
    pal_win32_pty_leave(t);
    return n;
}

int pal_pty_ready(pal_pty_t* t, int64_t timeout_ms) {
    if (!pal_win32_pty_enter(t)) {
        return 1;   /* hung up: a read returns 0 at once */
    }
    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)(timeout_ms < 0 ? 0 : timeout_ms);
    int ready;
    for (;;) {
        if (t->ended || pal_win32_pty_hung_up(t) || pal_win32_pty_has_kept(t)) {
            ready = 1;
            break;
        }
        ULONGLONG now = GetTickCount64();
        int64_t left = now >= deadline ? 0 : (int64_t)(deadline - now);
        if (pal_win32_pty_wait(t, left < PAL_WIN32_PTY_SLICE_MS ? left : PAL_WIN32_PTY_SLICE_MS)) {
            ready = 1;
            break;
        }
        if (GetTickCount64() >= deadline) {
            ready = 0;
            break;
        }
    }
    pal_win32_pty_leave(t);
    return ready;
}

int pal_pty_write_all(pal_pty_t* t, const void* data, size_t len) {
    if (!pal_win32_pty_enter(t)) {
        SetLastError(ERROR_BROKEN_PIPE);
        return 0;
    }
    const char* p = (const char*)data;
    int ok = 1;
    DWORD cause = 0;
    while (len > 0) {
        DWORD chunk = (len > 65536) ? 65536 : (DWORD)len;
        DWORD wrote = 0;
        if (!WriteFile(t->in_wr, p, chunk, &wrote, NULL) || wrote == 0) {
            ok = 0;
            cause = GetLastError();
            if (cause == 0) {
                cause = ERROR_BROKEN_PIPE;
            }
            break;
        }
        p += wrote;
        len -= wrote;
    }
    pal_win32_pty_leave(t);
    if (!ok) {
        SetLastError(cause);
    }
    return ok;
}

/* The most one pal_pty_keep reads: past it, it returns, and the wait looks at the child. */
#define PAL_WIN32_PTY_KEEP_MAX (1024 * 1024)

void pal_pty_keep(pal_pty_t* t, int64_t timeout_ms) {
    int64_t ms = timeout_ms < 0 ? 0 : (timeout_ms > PAL_WIN32_PTY_SLICE_MS ? PAL_WIN32_PTY_SLICE_MS : timeout_ms);
    if (!pal_win32_pty_enter(t)) {
        Sleep((DWORD)ms);
        return;
    }
    if (!t->ended && pal_fd_ready(t->out_fd, ms)) {
        size_t got = 0;
        AcquireSRWLockExclusive(&t->take_lock);
        while (got < PAL_WIN32_PTY_KEEP_MAX && !t->ended && pal_fd_ready(t->out_fd, 0)) {
            if (t->kept_cap - t->kept_len < 4096) {
                size_t cap = t->kept_cap == 0 ? 65536 : t->kept_cap * 2;
                unsigned char* grown = (unsigned char*)realloc(t->kept, cap);
                if (grown == NULL) {
                    break;   /* no memory to keep more: the child waits, as it would unread */
                }
                t->kept = grown;
                t->kept_cap = cap;
            }
            long n = pal_fd_read(t->out_fd, t->kept + t->kept_len, t->kept_cap - t->kept_len);
            if (n <= 0) {
                t->ended = 1;   /* the end, given by a read after what was kept */
                break;
            }
            t->kept_len += (size_t)n;
            got += (size_t)n;
        }
        ReleaseSRWLockExclusive(&t->take_lock);
    }
    pal_win32_pty_leave(t);
}

int pal_pty_resize(pal_pty_t* t, int cols, int rows) {
    if (cols < 1 || rows < 1 || cols > 32767 || rows > 32767) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    COORD size;
    size.X = (SHORT)cols;
    size.Y = (SHORT)rows;
    int ok = 0;
    DWORD cause = ERROR_BROKEN_PIPE;
    AcquireSRWLockExclusive(&t->lock);   /* never while the console is being closed */
    if (!t->hung_up && !t->console_closed) {
        HRESULT hr = g_pal_pcon_resize(t->hpc, size);
        ok = SUCCEEDED(hr);
        cause = ok ? 0 : (DWORD)(hr & 0xFFFF);
    }
    ReleaseSRWLockExclusive(&t->lock);
    if (!ok) {
        SetLastError(cause);
    }
    return ok;
}

void pal_pty_hangup(pal_pty_t* t) {
    pal_win32_pty_close_console(t);
    AcquireSRWLockExclusive(&t->lock);
    t->hung_up = 1;
    if (t->busy == 0) {
        pal_win32_pty_close_locked(t);
    }
    ReleaseSRWLockExclusive(&t->lock);
}

void pal_pty_free(pal_pty_t* t) {
    if (t != NULL) {
        /* Our ends first: with nobody left to read its output, the console's close cannot
         * wait for a reader. */
        AcquireSRWLockExclusive(&t->lock);
        pal_win32_pty_close_locked(t);
        ReleaseSRWLockExclusive(&t->lock);
        pal_win32_pty_close_console(t);
        CloseHandle(t->child);
        free(t->kept);
        free(t);
    }
}

pal_process_t* pal_pty_spawn(const pal_spawn_spec_t* spec, int cols, int rows, pal_pty_t** out_pty) {
    *out_pty = NULL;
    if (!pal_pty_available()) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return NULL;
    }
    if (cols < 1 || rows < 1 || cols > 32767 || rows > 32767) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    pal_pty_t* t = (pal_pty_t*)calloc(1, sizeof(pal_pty_t));
    if (t == NULL) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    InitializeSRWLock(&t->lock);
    InitializeSRWLock(&t->take_lock);
    t->out_fd = -1;
    HANDLE in_rd = NULL, in_wr = NULL, out_rd = NULL, out_wr = NULL;
    void* hpc = NULL;
    pal_process_t* proc = NULL;
    DWORD cause = 0;
    /* None of the four ends is inheritable: the console host is handed its two by
     * CreatePseudoConsole, and no child of ours may hold the others. */
    if (!CreatePipe(&in_rd, &in_wr, NULL, 0)) {
        cause = GetLastError();
        goto fail;
    }
    if (!pal_win32_overlapped_pipe(&out_rd, &out_wr, NULL)) {
        cause = GetLastError();
        goto fail;
    }
    COORD size;
    size.X = (SHORT)cols;
    size.Y = (SHORT)rows;
    HRESULT hr = g_pal_pcon_create(size, in_rd, out_wr, 0, &hpc);
    if (FAILED(hr)) {
        hpc = NULL;
        cause = (DWORD)(hr & 0xFFFF);
        goto fail;
    }
    /* The console host has its own copies: ours go, or the output would never end. */
    CloseHandle(in_rd);
    in_rd = NULL;
    CloseHandle(out_wr);
    out_wr = NULL;

    int parent_fds[3];
    proc = pal_win32_process_spawn(spec, parent_fds, hpc);
    if (proc == NULL) {
        cause = GetLastError();
        goto fail;
    }
    if (!DuplicateHandle(GetCurrentProcess(), proc->h, GetCurrentProcess(), &t->child, SYNCHRONIZE, FALSE, 0)) {
        cause = GetLastError();
        pal_process_kill(proc);
        pal_process_free(proc);
        proc = NULL;
        goto fail;
    }
    t->out_fd = _open_osfhandle((intptr_t)out_rd, _O_RDONLY | _O_BINARY);
    if (t->out_fd < 0) {
        cause = ERROR_TOO_MANY_OPEN_FILES;
        CloseHandle(t->child);
        pal_process_kill(proc);
        pal_process_free(proc);
        proc = NULL;
        goto fail;
    }
    t->hpc = hpc;
    t->in_wr = in_wr;
    *out_pty = t;
    return proc;

fail:
    if (in_rd != NULL) {
        CloseHandle(in_rd);
    }
    if (in_wr != NULL) {
        CloseHandle(in_wr);
    }
    if (out_wr != NULL) {
        CloseHandle(out_wr);
    }
    if (out_rd != NULL) {
        pal_win32_ovl_forget(out_rd);
        CloseHandle(out_rd);
    }
    if (hpc != NULL) {
        g_pal_pcon_close(hpc);   /* its output pipe is closed above: nothing to wait for */
    }
    free(t);
    SetLastError(cause);
    return NULL;
}

/* ---- Terminal ------------------------------------------------------------------------ */
int pal_term_is_atty(int fd) {
    HANDLE h = pal_win32_osfhandle(fd);
    DWORD mode;
    return h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode) != 0;
}

int pal_term_size(int32_t* out_cols, int32_t* out_rows) {
    /* The visible window, not the scrollback buffer -- what shutil's
     * get_terminal_size reports on Windows. */
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
        return 0;
    }
    *out_cols = (int32_t)(info.srWindow.Right - info.srWindow.Left + 1);
    *out_rows = (int32_t)(info.srWindow.Bottom - info.srWindow.Top + 1);
    return *out_cols > 0 && *out_rows > 0;
}

int pal_term_is_utf8(void) {
    if (!pal_term_is_atty(1)) {
        return 1; /* redirected: the bytes the VM writes ARE UTF-8 */
    }
    return GetConsoleOutputCP() == CP_UTF8;
}

struct pal_term_mode {
    DWORD in_mode;
    DWORD out_mode;
    int has_out;
};

pal_term_mode_t* pal_term_raw_enter(void) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    pal_term_mode_t* saved = (pal_term_mode_t*)malloc(sizeof(pal_term_mode_t));
    if (saved == NULL) {
        return NULL;
    }
    if (!GetConsoleMode(in, &saved->in_mode)) {
        free(saved);
        return NULL; /* stdin is not a console */
    }
    /* termios raw's counterparts: no line editing, no echo, Ctrl+C as a byte
     * (no ENABLE_PROCESSED_INPUT, like ISIG off) -- and VT input, so cursor
     * and function keys arrive as the escape sequences the tokenizer reads. */
    DWORD raw_in = (saved->in_mode & ~(DWORD)(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT)) |
                   ENABLE_VIRTUAL_TERMINAL_INPUT;
    if (!SetConsoleMode(in, raw_in)) {
        free(saved);
        return NULL; /* a console too old for VT input */
    }
    /* Output: interpret escape sequences, and no implicit "\r" after "\n"
     * (OPOST off). Best effort: stdout may be redirected. */
    saved->has_out = GetConsoleMode(out, &saved->out_mode) != 0;
    if (saved->has_out) {
        SetConsoleMode(out, saved->out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN);
    }
    return saved;
}

int pal_term_raw_exit(pal_term_mode_t* saved, int discard) {
    if (saved == NULL) {
        return 0;
    }
    if (discard) {
        FlushConsoleInputBuffer(GetStdHandle(STD_INPUT_HANDLE));
    }
    int ok = SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), saved->in_mode) != 0;
    if (saved->has_out) {
        SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), saved->out_mode);
    }
    free(saved);
    return ok;
}

size_t pal_term_read_min(void) {
    return 6; /* two UTF-16 units, see pal_win32_read_console */
}

/* Milliseconds left before `deadline` (GetTickCount64 time), INFINITE when
 * there is none. */
static DWORD pal_win32_remaining_ms(int64_t timeout_ms, ULONGLONG deadline) {
    if (timeout_ms < 0) {
        return INFINITE;
    }
    ULONGLONG now = GetTickCount64();
    return (now >= deadline) ? 0 : (DWORD)(deadline - now);
}

/* Console input: a wait wakes for ANY input event, and focus, mouse, resize
 * or key-release events carry no character -- a read then would block. So
 * only read once a character-bearing key press is pending, discarding the
 * other events. ReadConsoleW, converted here, rather than ReadFile: ReadFile
 * long returned NUL bytes for non-ASCII input in the UTF-8 code page. A
 * surrogate pair split across two reads is not rejoined. */
static long pal_win32_read_console(HANDLE in, char* buf, size_t cap, int64_t timeout_ms) {
    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        DWORD wait = WaitForSingleObject(in, pal_win32_remaining_ms(timeout_ms, deadline));
        if (wait == WAIT_TIMEOUT) {
            return 0;
        }
        if (wait != WAIT_OBJECT_0) {
            return -1;
        }
        INPUT_RECORD recs[64];
        DWORD n = 0;
        if (!PeekConsoleInputW(in, recs, 64, &n)) {
            return -1;
        }
        int has_char = 0;
        for (DWORD i = 0; i < n; i++) {
            if (recs[i].EventType == KEY_EVENT && recs[i].Event.KeyEvent.bKeyDown &&
                recs[i].Event.KeyEvent.uChar.UnicodeChar != 0) {
                has_char = 1;
                break;
            }
        }
        if (!has_char) {
            if (n > 0) {
                ReadConsoleInputW(in, recs, n, &n); /* drop the byte-less events */
            }
            if (timeout_ms >= 0 && pal_win32_remaining_ms(timeout_ms, deadline) == 0) {
                return 0;
            }
            continue;
        }
        /* At most 3 UTF-8 bytes per UTF-16 unit. */
        wchar_t wbuf[1024];
        DWORD wcap = (DWORD)(cap / 3);
        if (wcap > 1024) {
            wcap = 1024;
        }
        if (wcap == 0) {
            return -1;
        }
        DWORD got = 0;
        if (!ReadConsoleW(in, wbuf, wcap, &got, NULL) || got == 0) {
            return -1;
        }
        int bytes = WideCharToMultiByte(CP_UTF8, 0, wbuf, (int)got, buf, (int)cap, NULL, NULL);
        return (bytes > 0) ? (long)bytes : -1;
    }
}

long pal_term_read(char* buf, size_t cap, int64_t timeout_ms) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode;
    if (GetConsoleMode(in, &mode)) {
        return pal_win32_read_console(in, buf, cap, timeout_ms);
    }
    DWORD max = (cap > MAXDWORD) ? MAXDWORD : (DWORD)cap;
    if (GetFileType(in) == FILE_TYPE_PIPE) {
        /* A pipe has no waitable "data ready" state: poll it. */
        ULONGLONG deadline = GetTickCount64() + (ULONGLONG)(timeout_ms < 0 ? 0 : timeout_ms);
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(in, NULL, 0, NULL, &avail, NULL)) {
                return -1; /* broken: the writer is gone, end of input */
            }
            if (avail > 0) {
                if (avail < max) {
                    max = avail;
                }
                break;
            }
            if (timeout_ms >= 0 && pal_win32_remaining_ms(timeout_ms, deadline) == 0) {
                return 0;
            }
            Sleep(10);
        }
    }
    DWORD got = 0;
    if (!ReadFile(in, buf, max, &got, NULL) || got == 0) {
        return -1;
    }
    return (long)got;
}

/* ---- Dynamic library loading ------------------------------------------------------ */
pal_dynlib_t pal_dynlib_open(const char* path) {
    if (path == NULL || path[0] == '\0') {
        return NULL;
    }
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return NULL;
    }
    /* No error dialog for a missing DLL: the caller probes several spellings,
     * and a modal box per miss would hang a headless run. */
    UINT old_mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    HMODULE h = LoadLibraryW(wpath);
    SetErrorMode(old_mode);
    free(wpath);
    return (pal_dynlib_t)h;
}

void* pal_dynlib_symbol(pal_dynlib_t lib, const char* name) {
    if (lib == NULL || name == NULL) {
        return NULL;
    }
    /* GetProcAddress keeps no sticky error state to clear, unlike dlerror(). */
    FARPROC p = GetProcAddress((HMODULE)lib, name);
    void* sym = NULL;
    memcpy(&sym, &p, sizeof(sym)); /* function -> object pointer, without the pedantic cast */
    return sym;
}

void pal_dynlib_close(pal_dynlib_t lib) {
    if (lib != NULL) {
        FreeLibrary((HMODULE)lib);
    }
}

size_t pal_dynlib_name_patterns(const char* const** out) {
    /* "%s.dll" is the Windows spelling; "lib%s.dll" is what MinGW and many
     * ports (libffi, zlib builds) produce. LoadLibrary appends ".dll" itself
     * to a name with no extension, so "%s" last still finds "foo.dll". */
    static const char* const patterns[] = {"%s.dll", "lib%s.dll", "%s"};
    *out = patterns;
    return sizeof(patterns) / sizeof(patterns[0]);
}

pal_dynlib_t pal_dynlib_open_installed(const char* name) {
    (void)name; /* a DLL carries no version in its name: the patterns cover it */
    return NULL;
}

int pal_path_has_separator(const char* path) {
    return path != NULL && (strchr(path, '/') != NULL || strchr(path, '\\') != NULL);
}

/* ---- Threads & concurrency -------------------------------------------------------
 * _beginthreadex rather than CreateThread, so the CRT's per-thread state is
 * set up for threads that call into it. SRW locks and condition variables are
 * the native equivalents of the pthread mutex/condvar pair; an exclusive SRW
 * lock is non-recursive, as pal.h requires. */
struct pal_thread {
    HANDLE handle;
};

typedef struct {
    void (*entry)(void* arg);
    void* arg;
} pal_thread_trampoline_args_t;

static unsigned __stdcall pal_thread_trampoline(void* raw) {
    pal_thread_trampoline_args_t* args = (pal_thread_trampoline_args_t*)raw;
    void (*entry)(void*) = args->entry;
    void* arg = args->arg;
    free(args);
    entry(arg);
    return 0;
}

size_t pal_hardware_concurrency(void) {
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return (n > 0) ? (size_t)n : 1;
}

uintptr_t pal_thread_self_id(void) {
    return (uintptr_t)GetCurrentThreadId();
}

static HANDLE pal_win32_spawn(void (*entry)(void* arg), void* arg) {
    pal_thread_trampoline_args_t* trampoline_args =
        (pal_thread_trampoline_args_t*)malloc(sizeof(pal_thread_trampoline_args_t));
    if (trampoline_args == NULL) {
        return NULL;
    }
    trampoline_args->entry = entry;
    trampoline_args->arg = arg;
    uintptr_t h = _beginthreadex(NULL, 0, pal_thread_trampoline, trampoline_args, 0, NULL);
    if (h == 0) {
        free(trampoline_args);
        return NULL;
    }
    return (HANDLE)h;
}

pal_thread_t* pal_thread_create(void (*entry)(void* arg), void* arg) {
    pal_thread_t* thread = (pal_thread_t*)malloc(sizeof(pal_thread_t));
    if (thread == NULL) {
        return NULL;
    }
    thread->handle = pal_win32_spawn(entry, arg);
    if (thread->handle == NULL) {
        free(thread);
        return NULL;
    }
    return thread;
}

int pal_thread_create_detached(void (*entry)(void* arg), void* arg) {
    HANDLE h = pal_win32_spawn(entry, arg);
    if (h == NULL) {
        return 0;
    }
    /* Closing the handle is Win32's detach: the thread runs on and its
     * resources go when it returns. */
    CloseHandle(h);
    return 1;
}

void pal_thread_join(pal_thread_t* thread) {
    if (thread == NULL) {
        return;
    }
    WaitForSingleObject(thread->handle, INFINITE);
    CloseHandle(thread->handle);
    free(thread);
}

struct pal_mutex {
    SRWLOCK lock;
};

pal_mutex_t* pal_mutex_create(void) {
    pal_mutex_t* mutex = (pal_mutex_t*)malloc(sizeof(pal_mutex_t));
    if (mutex == NULL) {
        return NULL;
    }
    InitializeSRWLock(&mutex->lock);
    return mutex;
}

void pal_mutex_destroy(pal_mutex_t* mutex) {
    free(mutex); /* an SRW lock has nothing to release */
}

void pal_mutex_lock(pal_mutex_t* mutex) {
    AcquireSRWLockExclusive(&mutex->lock);
}

void pal_mutex_unlock(pal_mutex_t* mutex) {
    ReleaseSRWLockExclusive(&mutex->lock);
}

struct pal_cond {
    CONDITION_VARIABLE cv;
};

pal_cond_t* pal_cond_create(void) {
    pal_cond_t* cond = (pal_cond_t*)malloc(sizeof(pal_cond_t));
    if (cond == NULL) {
        return NULL;
    }
    InitializeConditionVariable(&cond->cv);
    return cond;
}

void pal_cond_destroy(pal_cond_t* cond) {
    free(cond);
}

void pal_cond_wait(pal_cond_t* cond, pal_mutex_t* mutex) {
    SleepConditionVariableSRW(&cond->cv, &mutex->lock, INFINITE, 0);
}

void pal_cond_signal(pal_cond_t* cond) {
    WakeConditionVariable(&cond->cv);
}

void pal_cond_broadcast(pal_cond_t* cond) {
    WakeAllConditionVariable(&cond->cv);
}

int pal_cond_timedwait(pal_cond_t* cond, pal_mutex_t* mutex, uint64_t deadline_ns) {
    /* Win32 waits take a RELATIVE timeout, so the monotonic deadline converts
     * directly -- no wall-clock detour as on macOS (see pal_posix.c). Rounded
     * up to whole milliseconds so the wait never ends before the deadline. */
    uint64_t now_ns = pal_time_monotonic_ns();
    DWORD ms = 0;
    if (deadline_ns > now_ns) {
        uint64_t delta_ms = (deadline_ns - now_ns + 999999ULL) / 1000000ULL;
        ms = (delta_ms >= (uint64_t)INFINITE) ? (INFINITE - 1) : (DWORD)delta_ms;
    }
    return SleepConditionVariableSRW(&cond->cv, &mutex->lock, ms, 0) ? 1 : 0;
}

/* ---- The cause of a failed system call (pal.h) ---- */

static int pal_os_error_kind_of_errno(int e) {
    switch (e) {
#ifdef ENOENT
        case ENOENT: return PAL_OSERR_ENOENT;
#endif
#ifdef EACCES
        case EACCES: return PAL_OSERR_EACCES;
#endif
#ifdef EPERM
        case EPERM: return PAL_OSERR_EPERM;
#endif
#ifdef EEXIST
        case EEXIST: return PAL_OSERR_EEXIST;
#endif
#ifdef ENOTDIR
        case ENOTDIR: return PAL_OSERR_ENOTDIR;
#endif
#ifdef EISDIR
        case EISDIR: return PAL_OSERR_EISDIR;
#endif
#ifdef ENOTEMPTY
        case ENOTEMPTY: return PAL_OSERR_ENOTEMPTY;
#endif
#ifdef ENOSPC
        case ENOSPC: return PAL_OSERR_ENOSPC;
#endif
#ifdef EDQUOT
        case EDQUOT: return PAL_OSERR_EDQUOT;
#endif
#ifdef EROFS
        case EROFS: return PAL_OSERR_EROFS;
#endif
#ifdef EMFILE
        case EMFILE: return PAL_OSERR_EMFILE;
#endif
#ifdef ENFILE
        case ENFILE: return PAL_OSERR_ENFILE;
#endif
#ifdef ENAMETOOLONG
        case ENAMETOOLONG: return PAL_OSERR_ENAMETOOLONG;
#endif
#ifdef ELOOP
        case ELOOP: return PAL_OSERR_ELOOP;
#endif
#ifdef EXDEV
        case EXDEV: return PAL_OSERR_EXDEV;
#endif
#ifdef EBUSY
        case EBUSY: return PAL_OSERR_EBUSY;
#endif
#ifdef ETXTBSY
        case ETXTBSY: return PAL_OSERR_ETXTBSY;
#endif
#ifdef EFBIG
        case EFBIG: return PAL_OSERR_EFBIG;
#endif
#ifdef EINVAL
        case EINVAL: return PAL_OSERR_EINVAL;
#endif
#ifdef EBADF
        case EBADF: return PAL_OSERR_EBADF;
#endif
#ifdef EIO
        case EIO: return PAL_OSERR_EIO;
#endif
#ifdef ENOMEM
        case ENOMEM: return PAL_OSERR_ENOMEM;
#endif
#ifdef ENODEV
        case ENODEV: return PAL_OSERR_ENODEV;
#endif
#ifdef ENXIO
        case ENXIO: return PAL_OSERR_ENXIO;
#endif
#ifdef EPIPE
        case EPIPE: return PAL_OSERR_EPIPE;
#endif
#ifdef EINTR
        case EINTR: return PAL_OSERR_EINTR;
#endif
#ifdef ECONNREFUSED
        case ECONNREFUSED: return PAL_OSERR_ECONNREFUSED;
#endif
#ifdef ECONNRESET
        case ECONNRESET: return PAL_OSERR_ECONNRESET;
#endif
#ifdef ECONNABORTED
        case ECONNABORTED: return PAL_OSERR_ECONNABORTED;
#endif
#ifdef ETIMEDOUT
        case ETIMEDOUT: return PAL_OSERR_ETIMEDOUT;
#endif
#ifdef EHOSTUNREACH
        case EHOSTUNREACH: return PAL_OSERR_EHOSTUNREACH;
#endif
#ifdef ENETUNREACH
        case ENETUNREACH: return PAL_OSERR_ENETUNREACH;
#endif
#ifdef ENETDOWN
        case ENETDOWN: return PAL_OSERR_ENETDOWN;
#endif
#ifdef EADDRINUSE
        case EADDRINUSE: return PAL_OSERR_EADDRINUSE;
#endif
#ifdef EADDRNOTAVAIL
        case EADDRNOTAVAIL: return PAL_OSERR_EADDRNOTAVAIL;
#endif
#ifdef ENOTCONN
        case ENOTCONN: return PAL_OSERR_ENOTCONN;
#endif
#ifdef EISCONN
        case EISCONN: return PAL_OSERR_EISCONN;
#endif
#ifdef EAFNOSUPPORT
        case EAFNOSUPPORT: return PAL_OSERR_EAFNOSUPPORT;
#endif
#ifdef EPROTONOSUPPORT
        case EPROTONOSUPPORT: return PAL_OSERR_EPROTONOSUPPORT;
#endif
#ifdef EMSGSIZE
        case EMSGSIZE: return PAL_OSERR_EMSGSIZE;
#endif
#ifdef ENOTSOCK
        case ENOTSOCK: return PAL_OSERR_ENOTSOCK;
#endif
#ifdef EINPROGRESS
        case EINPROGRESS: return PAL_OSERR_EINPROGRESS;
#endif
#ifdef EALREADY
        case EALREADY: return PAL_OSERR_EALREADY;
#endif
#ifdef ENOEXEC
        case ENOEXEC: return PAL_OSERR_ENOEXEC;
#endif
#ifdef E2BIG
        case E2BIG: return PAL_OSERR_E2BIG;
#endif
#ifdef ESRCH
        case ESRCH: return PAL_OSERR_ESRCH;
#endif
#ifdef ECHILD
        case ECHILD: return PAL_OSERR_ECHILD;
#endif
#ifdef EAGAIN
        case EAGAIN: return PAL_OSERR_EAGAIN;
#endif
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
        case EWOULDBLOCK: return PAL_OSERR_EAGAIN;
#endif
#ifdef EOPNOTSUPP
        case EOPNOTSUPP: return PAL_OSERR_EOPNOTSUPP;
#endif
#if defined(ENOTSUP) && ENOTSUP != EOPNOTSUPP
        case ENOTSUP: return PAL_OSERR_EOPNOTSUPP;
#endif
        default: return PAL_OSERR_OTHER;
    }
}

/* Winsock's errors are Win32 errors: WSAGetLastError reads the same slot. */
static int pal_os_error_kind_of_win32(DWORD e) {
    switch (e) {
        case ERROR_FILE_NOT_FOUND: return PAL_OSERR_ENOENT;
        case ERROR_PATH_NOT_FOUND: return PAL_OSERR_ENOENT;
        case ERROR_INVALID_DRIVE: return PAL_OSERR_ENOENT;
        case ERROR_BAD_NETPATH: return PAL_OSERR_ENOENT;
        case ERROR_BAD_PATHNAME: return PAL_OSERR_ENOENT;
        case ERROR_MOD_NOT_FOUND: return PAL_OSERR_ENOENT;
        case ERROR_ACCESS_DENIED: return PAL_OSERR_EACCES;
        case ERROR_PRIVILEGE_NOT_HELD: return PAL_OSERR_EPERM;
        case ERROR_SHARING_VIOLATION: return PAL_OSERR_EBUSY;
        case ERROR_LOCK_VIOLATION: return PAL_OSERR_EBUSY;
        case ERROR_BUSY: return PAL_OSERR_EBUSY;
        case ERROR_FILE_EXISTS: return PAL_OSERR_EEXIST;
        case ERROR_ALREADY_EXISTS: return PAL_OSERR_EEXIST;
        case ERROR_DIR_NOT_EMPTY: return PAL_OSERR_ENOTEMPTY;
        case ERROR_DIRECTORY: return PAL_OSERR_ENOTDIR;
        case ERROR_DISK_FULL: return PAL_OSERR_ENOSPC;
        case ERROR_HANDLE_DISK_FULL: return PAL_OSERR_ENOSPC;
        case ERROR_WRITE_PROTECT: return PAL_OSERR_EROFS;
        case ERROR_TOO_MANY_OPEN_FILES: return PAL_OSERR_EMFILE;
        case ERROR_FILENAME_EXCED_RANGE: return PAL_OSERR_ENAMETOOLONG;
        case ERROR_NOT_SAME_DEVICE: return PAL_OSERR_EXDEV;
        case ERROR_INVALID_PARAMETER: return PAL_OSERR_EINVAL;
        case ERROR_INVALID_NAME: return PAL_OSERR_EINVAL;
        case ERROR_INVALID_HANDLE: return PAL_OSERR_EBADF;
        case ERROR_NOT_ENOUGH_MEMORY: return PAL_OSERR_ENOMEM;
        case ERROR_OUTOFMEMORY: return PAL_OSERR_ENOMEM;
        case ERROR_BROKEN_PIPE: return PAL_OSERR_EPIPE;
        case ERROR_NO_DATA: return PAL_OSERR_EPIPE;
        case ERROR_BAD_EXE_FORMAT: return PAL_OSERR_ENOEXEC;
        case ERROR_IO_DEVICE: return PAL_OSERR_EIO;
        case ERROR_CANT_RESOLVE_FILENAME: return PAL_OSERR_ELOOP;
        case ERROR_NOT_SUPPORTED: return PAL_OSERR_EOPNOTSUPP;
        case WSAECONNREFUSED: return PAL_OSERR_ECONNREFUSED;
        case WSAECONNRESET: return PAL_OSERR_ECONNRESET;
        case WSAECONNABORTED: return PAL_OSERR_ECONNABORTED;
        case WSAETIMEDOUT: return PAL_OSERR_ETIMEDOUT;
        case WSAEHOSTUNREACH: return PAL_OSERR_EHOSTUNREACH;
        case WSAENETUNREACH: return PAL_OSERR_ENETUNREACH;
        case WSAENETDOWN: return PAL_OSERR_ENETDOWN;
        case WSAEADDRINUSE: return PAL_OSERR_EADDRINUSE;
        case WSAEADDRNOTAVAIL: return PAL_OSERR_EADDRNOTAVAIL;
        case WSAENOTCONN: return PAL_OSERR_ENOTCONN;
        case WSAEISCONN: return PAL_OSERR_EISCONN;
        case WSAEAFNOSUPPORT: return PAL_OSERR_EAFNOSUPPORT;
        case WSAEPROTONOSUPPORT: return PAL_OSERR_EPROTONOSUPPORT;
        case WSAEOPNOTSUPP: return PAL_OSERR_EOPNOTSUPP;
        case WSAEMSGSIZE: return PAL_OSERR_EMSGSIZE;
        case WSAENOTSOCK: return PAL_OSERR_ENOTSOCK;
        case WSAEINPROGRESS: return PAL_OSERR_EINPROGRESS;
        case WSAEALREADY: return PAL_OSERR_EALREADY;
        case WSAEWOULDBLOCK: return PAL_OSERR_EAGAIN;
        case WSAEINTR: return PAL_OSERR_EINTR;
        case WSAEBADF: return PAL_OSERR_EBADF;
        case WSAEACCES: return PAL_OSERR_EACCES;
        case WSAEINVAL: return PAL_OSERR_EINVAL;
        case WSAEMFILE: return PAL_OSERR_EMFILE;
        case WSAENOBUFS: return PAL_OSERR_ENOMEM;
        case WSAESHUTDOWN: return PAL_OSERR_EPIPE;
        default: return PAL_OSERR_OTHER;
    }
}

void pal_os_error_clear(void) {
    errno = 0;
    SetLastError(0);
}

pal_os_error_t pal_os_error_take(void) {
    pal_os_error_t err;
    DWORD w = GetLastError();
    if (w != 0) {
        err.code = (int)w;
        err.kind = pal_os_error_kind_of_win32(w);
        return err;
    }
    err.code = errno;
    err.kind = err.code == 0 ? PAL_OSERR_NONE : pal_os_error_kind_of_errno(err.code);
    return err;
}

/* ---- Local sockets: the peer, inheritance, passing a socket (pal.h) ---- */

int pal_socket_family(pal_socket_t sock) {
    struct sockaddr_storage sa;
    int len = (int)sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    if (getsockname((SOCKET)sock, (struct sockaddr*)&sa, &len) != 0) {
        return -1;
    }
    switch (sa.ss_family) {
        case AF_INET: return PAL_NET_INET;
        case AF_INET6: return PAL_NET_INET6;
        case AF_UNIX: return PAL_NET_UNIX;
        default: return -1;
    }
}

/* The process at the other end of a connected AF_UNIX socket (Windows 10 1803 and after). */
static int pal_win32_peer_pid(pal_socket_t sock, DWORD* out_pid) {
    ULONG pid = 0;
    DWORD got = 0;
    if (WSAIoctl((SOCKET)sock, SIO_AF_UNIX_GETPEERPID, NULL, 0, &pid, sizeof(pid), &got, NULL, NULL) != 0) {
        return 0;
    }
    *out_pid = (DWORD)pid;
    return 1;
}

int pal_socket_peer_identity(pal_socket_t sock, char* user, size_t user_cap, int64_t* out_pid) {
    DWORD pid = 0;
    if (!pal_win32_peer_pid(sock, &pid)) {
        return 0;
    }
    int ok = 0;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    HANDLE token = NULL;
    if (proc != NULL && OpenProcessToken(proc, TOKEN_QUERY, &token)) {
        DWORD need = 0;
        GetTokenInformation(token, TokenUser, NULL, 0, &need);
        TOKEN_USER* tu = need > 0 ? (TOKEN_USER*)malloc(need) : NULL;
        LPSTR sid = NULL;
        if (tu != NULL && GetTokenInformation(token, TokenUser, tu, need, &need) &&
            ConvertSidToStringSidA(tu->User.Sid, &sid)) {
            /* whole or not at all: a SID cut short would name another user */
            if (strlen(sid) < user_cap) {
                memcpy(user, sid, strlen(sid) + 1);
                ok = 1;
            } else {
                SetLastError(ERROR_INSUFFICIENT_BUFFER);
            }
            LocalFree(sid);
        }
        free(tu);
        CloseHandle(token);
    }
    if (proc != NULL) {
        CloseHandle(proc);
    }
    *out_pid = (int64_t)pid;
    return ok;
}

int pal_socket_set_inheritable(pal_socket_t sock, int inheritable) {
    if (!SetHandleInformation((HANDLE)sock, HANDLE_FLAG_INHERIT, inheritable ? HANDLE_FLAG_INHERIT : 0)) {
        return 0;
    }
    AcquireSRWLockExclusive(&g_pal_inherit_lock);
    DWORD at = g_pal_inherit_count;
    for (DWORD i = 0; i < g_pal_inherit_count; i++) {
        if (g_pal_inherit[i] == (HANDLE)sock) at = i;
    }
    int ok = 1;
    if (inheritable && at == g_pal_inherit_count) {
        if (g_pal_inherit_count < PAL_WIN32_INHERIT_MAX) {
            g_pal_inherit[g_pal_inherit_count++] = (HANDLE)sock;
        } else {
            ok = 0;
            SetLastError(ERROR_TOO_MANY_OPEN_FILES);
        }
    } else if (!inheritable && at < g_pal_inherit_count) {
        g_pal_inherit[at] = g_pal_inherit[--g_pal_inherit_count];
    }
    ReleaseSRWLockExclusive(&g_pal_inherit_lock);
    return ok;
}

int pal_socket_handle_text(pal_socket_t sock, char* out, size_t cap) {
    return snprintf(out, cap, "%llu", (unsigned long long)sock) > 0;
}

pal_socket_t pal_socket_from_text(const char* text) {
    char* end = NULL;
    unsigned long long n = strtoull(text, &end, 10);
    int type = 0;
    int len = (int)sizeof(type);
    if (end == text || *end != '\0' || getsockopt((SOCKET)n, SOL_SOCKET, SO_TYPE, (char*)&type, &len) != 0) {
        WSASetLastError(WSAENOTSOCK);
        return PAL_SOCKET_INVALID;
    }
    SetHandleInformation((HANDLE)(uintptr_t)n, HANDLE_FLAG_INHERIT, 0);   /* adopted: not passed on again unless asked */
    return (pal_socket_t)n;
}

/* Windows's AF_UNIX carries no descriptor: the socket is duplicated for the peer's process
 * (WSADuplicateSocketW) and the block that describes it is sent on the stream. */
int pal_socket_send_socket(pal_socket_t over, pal_socket_t sock) {
    DWORD pid = 0;
    if (!pal_win32_peer_pid(over, &pid)) {
        return 0;
    }
    WSAPROTOCOL_INFOW info;
    if (WSADuplicateSocketW((SOCKET)sock, pid, &info) != 0) {
        return 0;
    }
    const char* b = (const char*)&info;
    int left = (int)sizeof(info);
    while (left > 0) {
        int n = send((SOCKET)over, b, left, 0);
        if (n <= 0) {
            return 0;
        }
        b += n;
        left -= n;
    }
    return 1;
}

pal_socket_t pal_socket_recv_socket(pal_socket_t over) {
    WSAPROTOCOL_INFOW info;
    char* b = (char*)&info;
    int left = (int)sizeof(info);
    while (left > 0) {
        int n = recv((SOCKET)over, b, left, 0);
        if (n <= 0) {
            if (n == 0) WSASetLastError(WSAECONNRESET);
            return PAL_SOCKET_INVALID;
        }
        b += n;
        left -= n;
    }
    SOCKET s = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, &info, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    return s == INVALID_SOCKET ? PAL_SOCKET_INVALID : (pal_socket_t)s;
}

/* ---- The guarded range (pal_mem_guard_region) ---------------------------- */

static const uint8_t* g_guard_start = NULL;
static size_t g_guard_size = 0;
static const char* g_guard_message = NULL;

static LONG CALLBACK pal_guard_handler(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* r = info->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 && r->ExceptionInformation[0] == 1) {
        const uint8_t* at = (const uint8_t*)r->ExceptionInformation[1];
        if (g_guard_start != NULL && at >= g_guard_start && at < g_guard_start + g_guard_size) {
            fflush(stdout);   /* the program's output first */
            fprintf(stderr, "kqvm: %s (at offset 0x%llx)\n", g_guard_message,
                    (unsigned long long)(at - g_guard_start));
            fflush(stderr);
            ExitProcess(70);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int pal_mem_guard_region(const void* start, size_t size, const char* message) {
    g_guard_start = (const uint8_t*)start;
    g_guard_size = size;
    g_guard_message = message;
    return AddVectoredExceptionHandler(1, pal_guard_handler) != NULL;
}

/* ReadFile and WriteFile with an offset move the position of a handle opened for synchronous
 * I/O: it is put back after. */
static int pal_win_position(HANDLE h, LARGE_INTEGER* pos) {
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    return SetFilePointerEx(h, zero, pos, FILE_CURRENT) != 0;
}

long long pal_file_read_at(FILE* f, uint64_t offset, void* buf, size_t len) {
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(f));
    LARGE_INTEGER pos;
    if (h == INVALID_HANDLE_VALUE || !pal_win_position(h, &pos)) return -1;
    size_t got = 0;
    long long result = 0;
    while (got < len) {
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        uint64_t at = offset + got;
        ov.Offset = (DWORD)(at & 0xFFFFFFFFu);
        ov.OffsetHigh = (DWORD)(at >> 32);
        DWORD want = len - got > 0x40000000u ? 0x40000000u : (DWORD)(len - got);
        DWORD n = 0;
        if (!ReadFile(h, (char*)buf + got, want, &n, &ov)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            result = -1;
            break;
        }
        if (n == 0) break;
        got += n;
    }
    SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
    return result < 0 ? -1 : (long long)got;
}

int pal_file_write_at(FILE* f, uint64_t offset, const void* buf, size_t len) {
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(f));
    LARGE_INTEGER pos;
    if (h == INVALID_HANDLE_VALUE || !pal_win_position(h, &pos)) return 0;
    size_t put = 0;
    int ok = 1;
    while (put < len) {
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        uint64_t at = offset + put;
        ov.Offset = (DWORD)(at & 0xFFFFFFFFu);
        ov.OffsetHigh = (DWORD)(at >> 32);
        DWORD want = len - put > 0x40000000u ? 0x40000000u : (DWORD)(len - put);
        DWORD n = 0;
        if (!WriteFile(h, (const char*)buf + put, want, &n, &ov) || n == 0) {
            ok = 0;
            break;
        }
        put += n;
    }
    SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
    return ok;
}

int pal_file_sync(FILE* f) {
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(f));
    return h != INVALID_HANDLE_VALUE && FlushFileBuffers(h) != 0;
}

int pal_dir_sync(const char* path) {
    /* No call makes a directory's entries durable under Windows (a file's own flush does):
     * nothing to do, but a path that is not a directory is an error, as POSIX's open is. */
    wchar_t* wpath = pal_win32_widen(path);
    if (wpath == NULL) {
        return 0;
    }
    DWORD attrs = GetFileAttributesW(wpath);
    free(wpath);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}
