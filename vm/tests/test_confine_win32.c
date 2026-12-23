/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* kqvm-confine.exe (src/launcher/kqvm_confine_win32.c), run for real. In kqvm's place it starts
 * confine_probe_win32, which tries one thing and says what became of it:
 *   - refused: reading outside --read, writing outside --temp (and in --read), a child process,
 *     a network connection on the loopback (which the same probe makes unconfined), a handle
 *     the caller did not give, memory past --memory;
 *   - allowed: reading in --read, writing in --temp, speaking on the --channel socket;
 *   - the refusal codes Windows has: KQVM-E401 to KQVM-E403 and KQVM-E405, status 125, nothing
 *     started (KQVM-E404 is --user's, which Windows refuses as KQVM-E401);
 *   - --check, and the real kqvm started confined;
 *   - a launch killed while kqvm runs leaves its ACE on the directories it granted; the next
 *     launch removes it, and nothing piles up;
 *   - a kept grant: one ACE for one directory however it is named (its case, its 8.3 name, a
 *     junction to it); not readable by a token the container makes itself with another
 *     directory's capability; --revoke resumed after a revocation stopped halfway, and of a
 *     directory renamed since its grant.
 *
 * KQVM_TEST_CONFINE, KQVM_TEST_PROBE and KQVM_TEST_KQVM are paths CMake gives. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <aclapi.h>
#include <tlhelp32.h>
#include <sddl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define REFUSED 125

static wchar_t g_confine[MAX_PATH], g_probe[MAX_PATH], g_kqvm[MAX_PATH];
static wchar_t g_dir[MAX_PATH];
static char g_out[16384], g_err[4096];

static void widen(const char* s, wchar_t* out, int cap) {
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
    for (wchar_t* p = out; *p != L'\0'; p++) {
        if (*p == L'/') {
            *p = L'\\';
        }
    }
}

/* `arg` appended, quoted for the C runtime's parsing. Test paths hold no quote. */
static void append_arg(wchar_t* cmd, size_t cap, const wchar_t* arg) {
    if (cmd[0] != L'\0') {
        wcscat_s(cmd, cap, L" ");
    }
    if (arg[0] != L'\0' && wcspbrk(arg, L" \t") == NULL) {
        wcscat_s(cmd, cap, arg);
        return;
    }
    wcscat_s(cmd, cap, L"\"");
    wcscat_s(cmd, cap, arg);
    size_t n = wcslen(arg);
    if (n > 0 && arg[n - 1] == L'\\') {
        wcscat_s(cmd, cap, L"\\");
    }
    wcscat_s(cmd, cap, L"\"");
}

static void read_all(HANDLE h, char* buf, size_t cap) {
    size_t len = 0;
    DWORD got = 0;
    while (len + 1 < cap && ReadFile(h, buf + len, (DWORD)(cap - 1 - len), &got, NULL) && got > 0) {
        len += got;
    }
    buf[len] = '\0';
}

/* Starts kqvm-confine with `args` (NULL-terminated, without argv[0]), its stdout and stderr to
 * pipes; `extra`, when not NULL, is an inheritable handle it must not pass on. Without
 * `wait`, returns at once with the process in `started`. Its exit status otherwise. */
static int launch(const wchar_t* const* args, HANDLE extra, int wait, PROCESS_INFORMATION* started) {
    static wchar_t cmd[32768];
    cmd[0] = L'\0';
    append_arg(cmd, 32768, g_confine);
    for (int i = 0; args[i] != NULL; i++) {
        append_arg(cmd, 32768, args[i]);
    }
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE o_r, o_w, e_r, e_w;
    if (!CreatePipe(&o_r, &o_w, &sa, 0) || !CreatePipe(&e_r, &e_w, &sa, 0)) {
        return -1;
    }
    SetHandleInformation(o_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(e_r, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = o_w;
    si.hStdError = e_w;
    PROCESS_INFORMATION pi;
    BOOL ok = CreateProcessW(g_confine, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    (void)extra;
    CloseHandle(o_w);
    CloseHandle(e_w);
    if (!ok) {
        CloseHandle(o_r);
        CloseHandle(e_r);
        return -1;
    }
    CloseHandle(pi.hThread);
    if (!wait) {
        *started = pi;
        CloseHandle(o_r);
        CloseHandle(e_r);
        return 0;
    }
    read_all(o_r, g_out, sizeof g_out);
    read_all(e_r, g_err, sizeof g_err);
    CloseHandle(o_r);
    CloseHandle(e_r);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}

static int confine0(const wchar_t* const* args) {
    return launch(args, NULL, 1, NULL);
}

static void expect_refusal(const wchar_t* const* args, const char* code, const char* what) {
    int st = confine0(args);
    CHECK(st == REFUSED, "%s: status %d, expected %d (stderr: %s)", what, st, REFUSED, g_err);
    CHECK(strstr(g_err, code) != NULL, "%s: stderr has no %s: %s", what, code, g_err);
    CHECK(g_out[0] == '\0', "%s: something ran: %s", what, g_out);
}

static void write_text(const wchar_t* path, const char* text) {
    FILE* f = _wfopen(path, L"wb");
    if (f == NULL) {
        printf("  FAIL: cannot write %ls\n", path);
        failures++;
        return;
    }
    fputs(text, f);
    fclose(f);
}

/* How many ACEs of an application container -- not the two groups every container is in --
 * the directory's DACL holds. */
static int container_aces(const wchar_t* path) {
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd) != ERROR_SUCCESS) {
        return -1;
    }
    int n = 0;
    for (DWORD i = 0; dacl != NULL && i < dacl->AceCount; i++) {
        ACE_HEADER* h = NULL;
        if (!GetAce(dacl, i, (void**)&h) || h->AceType != ACCESS_ALLOWED_ACE_TYPE) {
            continue;
        }
        PSID sid = (PSID)&((ACCESS_ALLOWED_ACE*)h)->SidStart;
        wchar_t* text = NULL;
        if (ConvertSidToStringSidW(sid, &text)) {
            if (wcsncmp(text, L"S-1-15-2-", 9) == 0 && wcscmp(text, L"S-1-15-2-1") != 0 && wcscmp(text, L"S-1-15-2-2") != 0) {
                n++;
            }
            LocalFree(text);
        }
    }
    LocalFree(sd);
    return n;
}

/* How many ACEs of a capability (S-1-15-3-...) the DACL of `path` holds: a directory's kept
 * grant, its own and, on what it holds, the inherited one. */
static int capability_aces(const wchar_t* path) {
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd) != ERROR_SUCCESS) {
        return -1;
    }
    int n = 0;
    for (DWORD i = 0; dacl != NULL && i < dacl->AceCount; i++) {
        ACE_HEADER* h = NULL;
        if (!GetAce(dacl, i, (void**)&h) || h->AceType != ACCESS_ALLOWED_ACE_TYPE) {
            continue;
        }
        wchar_t* text = NULL;
        if (ConvertSidToStringSidW((PSID) & ((ACCESS_ALLOWED_ACE*)h)->SidStart, &text)) {
            if (wcsncmp(text, L"S-1-15-3-", 9) == 0) {
                n++;
            }
            LocalFree(text);
        }
    }
    LocalFree(sd);
    return n;
}

/* The directory of `file`, in `out`. */
static void directory_of(const wchar_t* file, wchar_t* out, int cap) {
    swprintf(out, cap, L"%ls", file);
    wchar_t* slash = wcsrchr(out, L'\\');
    wchar_t* other = wcsrchr(out, L'/');
    if (other != NULL && (slash == NULL || other > slash)) {
        slash = other;
    }
    if (slash != NULL) {
        *slash = L'\0';
    }
}

/* The final path of the directory `path`, as kqvm-confine names it: "C:\\...". */
static void final_of(const wchar_t* path, wchar_t* out, DWORD cap) {
    out[0] = L'\0';
    HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD n = GetFinalPathNameByHandleW(h, out, cap, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (n > 0 && n < cap && wcsncmp(out, L"\\\\?\\", 4) == 0) {
        memmove(out, out + 4, (wcslen(out + 4) + 1) * sizeof(wchar_t));
    }
}

/* The ACEs of a capability the directory holds of its own taken off it alone, its tree left
 * as it is: what a revocation stopped after the directory and before its contents leaves. */
static int strip_capability_aces(const wchar_t* path) {
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd) != ERROR_SUCCESS) {
        return 0;
    }
    for (DWORD i = dacl != NULL ? dacl->AceCount : 0; i-- > 0;) {
        ACE_HEADER* h = NULL;
        wchar_t* text = NULL;
        if (GetAce(dacl, i, (void**)&h) && h->AceType == ACCESS_ALLOWED_ACE_TYPE && (h->AceFlags & INHERITED_ACE) == 0 &&
            ConvertSidToStringSidW((PSID) & ((ACCESS_ALLOWED_ACE*)h)->SidStart, &text)) {
            if (wcsncmp(text, L"S-1-15-3-", 9) == 0) {
                DeleteAce(dacl, i);
            }
            LocalFree(text);
        }
    }
    SECURITY_DESCRIPTOR plain;
    int ok = InitializeSecurityDescriptor(&plain, SECURITY_DESCRIPTOR_REVISION) && SetSecurityDescriptorDacl(&plain, TRUE, dacl, FALSE) &&
             SetFileSecurityW(path, DACL_SECURITY_INFORMATION, &plain); /* no propagation, unlike SetNamedSecurityInfo */
    LocalFree(sd);
    return ok;
}

/* The inherited ACEs of a capability taken off the file `path`, as a grant stopped before it
 * leaves it. */
static int strip_inherited_capability_aces(const wchar_t* path) {
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd) != ERROR_SUCCESS) {
        return 0;
    }
    for (DWORD i = dacl != NULL ? dacl->AceCount : 0; i-- > 0;) {
        ACE_HEADER* h = NULL;
        wchar_t* text = NULL;
        if (GetAce(dacl, i, (void**)&h) && h->AceType == ACCESS_ALLOWED_ACE_TYPE &&
            ConvertSidToStringSidW((PSID) & ((ACCESS_ALLOWED_ACE*)h)->SidStart, &text)) {
            if (wcsncmp(text, L"S-1-15-3-", 9) == 0) {
                DeleteAce(dacl, i);
            }
            LocalFree(text);
        }
    }
    SECURITY_DESCRIPTOR plain;
    int ok = InitializeSecurityDescriptor(&plain, SECURITY_DESCRIPTOR_REVISION) && SetSecurityDescriptorDacl(&plain, TRUE, dacl, FALSE) &&
             SetFileSecurityW(path, DACL_SECURITY_INFORMATION, &plain);
    LocalFree(sd);
    return ok;
}

/* The record kqvm-confine keeps for the grant of `dir` (found by its path), its first line set
 * to `state`. */
static int set_kept_state(const wchar_t* dir, const char* state) {
    wchar_t base[MAX_PATH], pattern[MAX_PATH], final[MAX_PATH], wanted[MAX_PATH + 8];
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH) == 0) {
        return 0;
    }
    final_of(dir, final, MAX_PATH);
    swprintf(wanted, MAX_PATH + 8, L"\\\\?\\%ls", final);
    swprintf(pattern, MAX_PATH, L"%ls\\kqvm-confine\\kept-*.txt", base);
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    int done = 0;
    while (find != INVALID_HANDLE_VALUE && !done) {
        wchar_t file[MAX_PATH];
        swprintf(file, MAX_PATH, L"%ls\\kqvm-confine\\%ls", base, fd.cFileName);
        static char text[8192];
        FILE* f = _wfopen(file, L"rb");
        size_t n = f != NULL ? fread(text, 1, sizeof text - 1, f) : 0;
        if (f != NULL) {
            fclose(f);
        }
        text[n] = '\0';
        char* path = strchr(text, '\n');
        char* end = path != NULL ? strchr(path + 1, '\n') : NULL;
        if (end != NULL) {
            wchar_t got[MAX_PATH + 8] = L"";
            *end = '\0';
            MultiByteToWideChar(CP_UTF8, 0, path + 1, -1, got, MAX_PATH + 8);
            *end = '\n';
            if (_wcsicmp(got, wanted) == 0 && (f = _wfopen(file, L"wb")) != NULL) {
                fprintf(f, "%s%s", state, path);
                fclose(f);
                done = 1;
            }
        }
        if (!FindNextFileW(find, &fd)) {
            FindClose(find);
            find = INVALID_HANDLE_VALUE;
        }
    }
    if (find != INVALID_HANDLE_VALUE) {
        FindClose(find);
    }
    return done;
}

/* `cmd`, run by cmd.exe; its exit status. */
static int run_cmd(const wchar_t* line) {
    static wchar_t cmd[2048];
    swprintf(cmd, 2048, L"cmd.exe /c %ls >nul 2>nul", line);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    DWORD code = 99;
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    return (int)code;
}

/* How many confine_probe_win32 processes run now. It counts every one on the machine: the case
 * that uses it assumes one test_confine_win32 at a time, which ctest gives (one test, one
 * process). */
static int probes_now(void) {
    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof pe;
    for (BOOL ok = snap != INVALID_HANDLE_VALUE && Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, L"confine_probe_win32.exe") == 0) {
            n++;
        }
    }
    if (snap != INVALID_HANDLE_VALUE) {
        CloseHandle(snap);
    }
    return n;
}

/* How many still run once those that end have ended: polled for up to `ms`, more than a job
 * closed with kqvm-confine takes to end its process. */
static int probes_alive_after(int ms) {
    int n = 0;
    for (int waited = 0; (n = probes_now()) > 0 && waited < ms; waited += 20) {
        Sleep(20);
    }
    return n;
}

static int probes_alive(void) {
    return probes_alive_after(5000);
}

/* Every confine_probe_win32 left running, ended: a run that finds orphans of an earlier one
 * fails, but leaves the machine clean for the next. */
static void kill_probes(void) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof pe;
    for (BOOL ok = snap != INVALID_HANDLE_VALUE && Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, L"confine_probe_win32.exe") != 0) {
            continue;
        }
        HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
        if (h != NULL) {
            TerminateProcess(h, 9);
            WaitForSingleObject(h, 5000);
            CloseHandle(h);
        }
    }
    if (snap != INVALID_HANDLE_VALUE) {
        CloseHandle(snap);
    }
}

/* Microseconds since an arbitrary point, and a wait of `us` that does not round to the
 * scheduler's tick as Sleep does. */
static long long now_us(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (f.QuadPart == 0) {
        QueryPerformanceFrequency(&f);
    }
    QueryPerformanceCounter(&c);
    return c.QuadPart * 1000000 / f.QuadPart;
}

static void wait_us(long long us) {
    long long end = now_us() + us;
    while (now_us() < end) {
        if (end - now_us() > 2000) {
            Sleep(1);
        }
    }
}

static int elevated(void) {
    HANDLE token = NULL;
    TOKEN_ELEVATION e = {0};
    DWORD size = 0;
    int yes = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) &&
              GetTokenInformation(token, TokenElevation, &e, sizeof e, &size) && e.TokenIsElevated;
    if (token != NULL) {
        CloseHandle(token);
    }
    return yes;
}

int main(void) {
    widen(KQVM_TEST_CONFINE, g_confine, MAX_PATH);
    widen(KQVM_TEST_PROBE, g_probe, MAX_PATH);
    widen(KQVM_TEST_KQVM, g_kqvm, MAX_PATH);
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    swprintf(g_dir, MAX_PATH, L"%lsnvm_test_confine_%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(g_dir, NULL);
    wchar_t ro[MAX_PATH], tmpd[MAX_PATH], outside[MAX_PATH], in_ro[MAX_PATH], in_tmp[MAX_PATH], in_ro_new[MAX_PATH], out_new[MAX_PATH];
    wchar_t ro2[MAX_PATH], in_ro2[MAX_PATH], in_ro_later[MAX_PATH], ro3[MAX_PATH], in_ro3[MAX_PATH], link[MAX_PATH];
    swprintf(ro, MAX_PATH, L"%ls\\ro", g_dir);
    swprintf(tmpd, MAX_PATH, L"%ls\\tmp", g_dir);
    swprintf(outside, MAX_PATH, L"%ls\\outside.txt", g_dir);
    swprintf(in_ro, MAX_PATH, L"%ls\\data.txt", ro);
    swprintf(in_tmp, MAX_PATH, L"%ls\\new.txt", tmpd);
    swprintf(in_ro_new, MAX_PATH, L"%ls\\new.txt", ro);
    swprintf(out_new, MAX_PATH, L"%ls\\new-outside.txt", g_dir);
    swprintf(ro2, MAX_PATH, L"%ls\\ro2", g_dir);
    swprintf(in_ro2, MAX_PATH, L"%ls\\data.txt", ro2);
    swprintf(in_ro_later, MAX_PATH, L"%ls\\later.txt", ro);
    swprintf(ro3, MAX_PATH, L"%ls\\ro3", g_dir);
    swprintf(in_ro3, MAX_PATH, L"%ls\\data.txt", ro3);
    swprintf(link, MAX_PATH, L"%ls\\ro-link", g_dir);
    CreateDirectoryW(ro, NULL);
    CreateDirectoryW(ro2, NULL);
    write_text(in_ro2, "other\n");
    CreateDirectoryW(tmpd, NULL);
    write_text(in_ro, "data\n");
    write_text(outside, "secret\n");
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

#define CONFINED(...) {L"--read", ro, L"--temp", tmpd, L"--", g_probe, __VA_ARGS__, NULL}
    /* allowed */
    {
        const wchar_t* a[] = CONFINED(L"read", in_ro);
        CHECK(confine0(a) == 0, "reading in --read was refused: %s", g_err);
    }
    {
        const wchar_t* a[] = CONFINED(L"write", in_tmp);
        CHECK(confine0(a) == 0, "writing in --temp was refused: %s", g_err);
    }
    {
        /* a connected pair on the loopback; the probe writes on its end, given as --channel */
        SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        struct sockaddr_in addr;
        ZeroMemory(&addr, sizeof addr);
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int alen = sizeof addr;
        SOCKET c = INVALID_SOCKET, s = INVALID_SOCKET;
        if (l != INVALID_SOCKET && bind(l, (struct sockaddr*)&addr, sizeof addr) == 0 && listen(l, 1) == 0 &&
            getsockname(l, (struct sockaddr*)&addr, &alen) == 0) {
            c = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (c != INVALID_SOCKET && connect(c, (struct sockaddr*)&addr, sizeof addr) == 0) {
                s = accept(l, NULL, NULL);
            }
        }
        CHECK(s != INVALID_SOCKET, "a connected pair for the --channel case");
        SetHandleInformation((HANDLE)c, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        wchar_t value[32];
        swprintf(value, 32, L"%llu", (unsigned long long)c);
        const wchar_t* a[] = {L"--read", ro, L"--channel", value, L"--", g_probe, L"channel", value, NULL};
        int st = confine0(a);
        closesocket(c);
        char got[16] = "";
        int n = s != INVALID_SOCKET ? recv(s, got, sizeof got - 1, 0) : -1;
        if (n > 0) {
            got[n] = '\0';
        }
        CHECK(st == 0 && strcmp(got, "hello") == 0, "the --channel socket: status %d, read `%s` (%s)", st, got, g_err);
        closesocket(s);
        closesocket(l);
    }
    /* refused */
    {
        const wchar_t* a[] = CONFINED(L"read", outside);
        CHECK(confine0(a) == 1, "reading outside --read was allowed");
    }
    {
        const wchar_t* a[] = CONFINED(L"write", out_new);
        CHECK(confine0(a) == 1, "writing outside --temp was allowed");
    }
    {
        const wchar_t* a[] = CONFINED(L"write", in_ro_new);
        CHECK(confine0(a) == 1, "writing in --read was allowed");
    }
    {
        const wchar_t* a[] = CONFINED(L"spawn");
        CHECK(confine0(a) == 1, "a child process was started: %s", g_out);
    }
    {
        SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        struct sockaddr_in addr;
        ZeroMemory(&addr, sizeof addr);
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int alen = sizeof addr;
        int ok = l != INVALID_SOCKET && bind(l, (struct sockaddr*)&addr, sizeof addr) == 0 && listen(l, 4) == 0 &&
                 getsockname(l, (struct sockaddr*)&addr, &alen) == 0;
        CHECK(ok, "a listener for the network case");
        wchar_t port[16];
        swprintf(port, 16, L"%d", ntohs(addr.sin_port));
        const wchar_t* a[] = CONFINED(L"connect", port);
        CHECK(confine0(a) == 1, "a network connection was allowed");
        /* the same connection, unconfined, is made: the refusal is the confinement's */
        wchar_t cmd[1024] = L"";
        append_arg(cmd, 1024, g_probe);
        append_arg(cmd, 1024, L"connect");
        append_arg(cmd, 1024, port);
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        ZeroMemory(&si, sizeof si);
        si.cb = sizeof si;
        DWORD code = 99;
        if (CreateProcessW(g_probe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, INFINITE);
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
        CHECK(code == 0, "unconfined, the connection fails too (status %lu)", code);
        closesocket(l);
    }
    {
        /* an inheritable handle of this process: not passed on */
        SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
        HANDLE extra = CreateFileW(outside, GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, 0, NULL);
        wchar_t value[32], extra_path[MAX_PATH] = L"";
        swprintf(value, 32, L"%llu", (unsigned long long)(ULONG_PTR)extra);
        DWORD n = GetFinalPathNameByHandleW(extra, extra_path, MAX_PATH, 0);
        CHECK(n > 0 && n < MAX_PATH, "the final path of %ls", outside);
        const wchar_t* a[] = CONFINED(L"closed", value, extra_path);
        CHECK(confine0(a) == 0, "a handle the caller did not give was passed on: %s", g_out);
        CloseHandle(extra);
    }
    {
        const wchar_t* a[] = {L"--memory", L"32M", L"--", g_probe, L"alloc", L"256", NULL};
        int st = confine0(a);
        CHECK(st != 0, "--memory 32M: 256 MB were allocated");
    }
    /* the refusals */
    {
        const wchar_t* a[] = {L"--files", L"64", L"--", g_probe, L"sleep", L"0", NULL};
        expect_refusal(a, "KQVM-E401", "--files on Windows");
    }
    {
        const wchar_t* a[] = {L"--user", L"nobody", L"--", g_probe, L"sleep", L"0", NULL};
        expect_refusal(a, "KQVM-E401", "--user on Windows");
    }
    {
        const wchar_t* a[] = {L"--memory", L"1", L"--", g_probe, L"sleep", L"0", NULL};
        expect_refusal(a, "KQVM-E402", "a memory limit the system refuses");
    }
    if (!elevated()) {
        /* a program in the system's directory: the container cannot be given access to it */
        wchar_t sys[MAX_PATH], whoami[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        swprintf(whoami, MAX_PATH, L"%ls\\whoami.exe", sys);
        const wchar_t* a[] = {L"--", whoami, NULL};
        expect_refusal(a, "KQVM-E403", "a directory the container cannot be given");
        const wchar_t* b[] = {L"--check", L"--", g_kqvm, NULL};
        CHECK(confine0(b) == 0 && strstr(g_out, "Windows\\System32") == NULL, "a refused grant left a record: %s", g_out);
    }
    {
        const wchar_t* a[] = {L"--read", ro, g_probe, L"sleep", L"0", NULL};
        expect_refusal(a, "KQVM-E405", "no `--`");
    }
    {
        const wchar_t* a[] = {L"--read", outside, L"--", g_probe, L"sleep", L"0", NULL};
        expect_refusal(a, "KQVM-E405", "--read of a file");
    }
    {
        const wchar_t* a[] = {L"--frobnicate", L"1", L"--", g_probe, L"sleep", L"0", NULL};
        expect_refusal(a, "KQVM-E405", "an unknown option");
    }
    {
        const wchar_t* a[] = {L"--mem", L"1", L"--", g_probe, L"sleep", L"0", NULL};
        expect_refusal(a, "unknown option --mem: did you mean --memory?", "the beginning of an option");
    }
    {
        const wchar_t* a[] = {L"--channel", L"6", L"--", g_probe, L"sleep", L"0", NULL};
        expect_refusal(a, "KQVM-E405", "--channel of no socket");
    }
    {
        const wchar_t* a[] = {L"--", L"confine_probe_win32", L"sleep", L"0", NULL};
        expect_refusal(a, "KQVM-E405", "kqvm looked up on PATH");
    }
    {
        const wchar_t* a[] = {L"--", in_ro, NULL};
        expect_refusal(a, "KQVM-E405", "kqvm not an executable");
    }
    /* --check: what it applies, and the directories it opens; nothing started */
    {
        const wchar_t* a[] = {L"--check", L"--read", ro, L"--", g_kqvm, NULL};
        int st = confine0(a);
        CHECK(st == 0, "--check: status %d", st);
        CHECK(strstr(g_out, "--memory") != NULL && strstr(g_out, "AppContainer") != NULL, "--check does not say what it applies: %s", g_out);
        CHECK(strstr(g_out, "kqvm and its DLLs") != NULL && strstr(g_out, "(--read, kept)") != NULL, "--check does not name what it opens: %s", g_out);
    }
    /* the real kqvm, confined: its DLLs load */
    {
        const wchar_t* a[] = {L"--temp", tmpd, L"--", g_kqvm, L"--version", NULL};
        int st = confine0(a);
        CHECK(st == 0 && strncmp(g_out, "kqvm ", 4) == 0, "the confined kqvm: status %d, `%s` (%s)", st, g_out, g_err);
    }
    /* --read: a capability of the directory's own, granted once and kept; the container
     * holds those of its launch's directories only */
    CHECK(container_aces(ro) == 0, "an ACE of a container on --read: %d", container_aces(ro));
    CHECK(capability_aces(ro) == 1, "the grant of --read is not kept, its one ACE: %d", capability_aces(ro));
    CHECK(capability_aces(in_ro) == 1, "the file in --read does not inherit the kept grant: %d", capability_aces(in_ro));
    {
        const wchar_t* a[] = {L"--read", ro2, L"--", g_probe, L"read", in_ro2, NULL};
        CHECK(confine0(a) == 0, "reading in a second --read was refused: %s", g_err);
        const wchar_t* b[] = CONFINED(L"read", in_ro2);
        CHECK(confine0(b) == 1, "a launch read a directory granted to another one");
        /* nor with a token it makes itself, holding the other directory's capability; the
         * same, unconfined, reads it: the refusal is the container's */
        wchar_t ro2_final[MAX_PATH];
        final_of(ro2, ro2_final, MAX_PATH);
        const wchar_t* c[] = CONFINED(L"forge", ro2_final, in_ro2);
        CHECK(confine0(c) == 0 && strstr(g_out, "token refused (0xc0000022)") != NULL,
              "a token made in the container with another directory's capability was not refused: %s", g_out);
        wchar_t cmd[2048] = L"";
        append_arg(cmd, 2048, g_probe);
        append_arg(cmd, 2048, L"forge");
        append_arg(cmd, 2048, ro2_final);
        append_arg(cmd, 2048, in_ro2);
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        ZeroMemory(&si, sizeof si);
        si.cb = sizeof si;
        DWORD code = 99;
        if (CreateProcessW(g_probe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, INFINITE);
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
        CHECK(code == 1, "unconfined, the made token does not read the directory either (status %lu)", code);
    }
    {
        /* one directory, one ACE: written in another case, by its 8.3 name, through a junction */
        wchar_t upper[MAX_PATH], short_name[MAX_PATH], line[1024];
        wcscpy_s(upper, MAX_PATH, ro);
        CharUpperW(upper);
        const wchar_t* a[] = {L"--read", upper, L"--", g_probe, L"read", in_ro, NULL};
        CHECK(confine0(a) == 0, "--read in another case: %s", g_err);
        CHECK(capability_aces(ro) == 1, "--read in another case granted again: %d ACEs", capability_aces(ro));
        DWORD n = GetShortPathNameW(ro, short_name, MAX_PATH);
        if (n > 0 && n < MAX_PATH && _wcsicmp(short_name, ro) != 0) {
            const wchar_t* b[] = {L"--read", short_name, L"--", g_probe, L"read", in_ro, NULL};
            CHECK(confine0(b) == 0, "--read by its 8.3 name: %s", g_err);
            CHECK(capability_aces(ro) == 1, "--read by its 8.3 name granted again: %d ACEs", capability_aces(ro));
        } else {
            printf("  note: no 8.3 name on this volume, that case is not played\n");
        }
        swprintf(line, 1024, L"mklink /J \"%ls\" \"%ls\"", link, ro);
        CHECK(run_cmd(line) == 0, "a junction to --read");
        const wchar_t* c[] = {L"--read", link, L"--", g_probe, L"read", in_ro, NULL};
        CHECK(confine0(c) == 0, "--read through a junction: %s", g_err);
        CHECK(capability_aces(ro) == 1 && capability_aces(link) == 0, "--read through a junction: %d ACEs on it, %d on the junction",
              capability_aces(ro), capability_aces(link));
        RemoveDirectoryW(link);
    }
    {
        /* written after the grant: it inherits it, no launch rewrites anything */
        write_text(in_ro_later, "later\n");
        const wchar_t* a[] = CONFINED(L"read", in_ro_later);
        CHECK(confine0(a) == 0, "a file made in --read after its grant was refused: %s", g_err);
        CHECK(capability_aces(ro) == 1, "a launch granted --read again: %d ACEs", capability_aces(ro));
    }
    {
        const wchar_t* a[] = {L"--revoke", ro2, L"--", g_probe, L"sleep", L"0", NULL};
        expect_refusal(a, "KQVM-E405", "--revoke with a command");
        const wchar_t* a2[] = {L"--revoke", ro2, L"--read", ro, NULL};
        expect_refusal(a2, "KQVM-E405", "--revoke with --read");
        wchar_t missing[MAX_PATH];
        swprintf(missing, MAX_PATH, L"%ls\\missing", g_dir);
        const wchar_t* a3[] = {L"--revoke", missing, NULL};
        expect_refusal(a3, "KQVM-E405", "--revoke of no directory");
        /* stopped halfway: the directory without its ACE, its file still with the inherited one */
        CHECK(strip_capability_aces(ro2) && capability_aces(ro2) == 0 && capability_aces(in_ro2) == 1,
              "a revocation stopped halfway could not be made: %d on the directory, %d on its file", capability_aces(ro2),
              capability_aces(in_ro2));
        const wchar_t* b[] = {L"--revoke", ro2, NULL};
        CHECK(confine0(b) == 0 && strstr(g_out, "revoked") != NULL, "--revoke resumed: %s %s", g_out, g_err);
        CHECK(capability_aces(ro2) == 0 && capability_aces(in_ro2) == 0, "--revoke left ACEs: %d on the directory, %d on its file",
              capability_aces(ro2), capability_aces(in_ro2));
        CHECK(confine0(b) == 0 && strstr(g_out, "not granted") != NULL, "--revoke again: %s %s", g_out, g_err);
    }
    {
        /* granted, then renamed: --check says where it went, --revoke takes it back there */
        const wchar_t* a[] = {L"--read", ro2, L"--", g_probe, L"read", in_ro2, NULL};
        CHECK(confine0(a) == 0, "reading ro2 again: %s", g_err);
        CHECK(MoveFileW(ro2, ro3), "renaming ro2");
        const wchar_t* b[] = {L"--check", L"--", g_kqvm, NULL};
        CHECK(confine0(b) == 0 && strstr(g_out, "renamed or moved") != NULL, "--check says nothing of the renamed directory: %s", g_out);
        const wchar_t* c[] = {L"--revoke", ro3, NULL};
        CHECK(confine0(c) == 0 && strstr(g_out, "granted as") != NULL, "--revoke of the renamed directory: %s %s", g_out, g_err);
        CHECK(capability_aces(ro3) == 0 && capability_aces(in_ro3) == 0, "the renamed directory kept ACEs: %d, %d on its file",
              capability_aces(ro3), capability_aces(in_ro3));
        CHECK(MoveFileW(ro3, ro2), "renaming ro3 back");
    }
    {
        /* granted, renamed, a new directory made at its name, launched once: the grant is taken
         * back from the renamed one, the new one has its own */
        const wchar_t* a[] = {L"--read", ro2, L"--", g_probe, L"read", in_ro2, NULL};
        CHECK(confine0(a) == 0, "reading ro2 before its rename: %s", g_err);
        CHECK(MoveFileW(ro2, ro3), "renaming ro2");
        CreateDirectoryW(ro2, NULL);
        write_text(in_ro2, "new\n");
        CHECK(confine0(a) == 0 && strstr(g_err, "taken back from") != NULL, "the new ro2: %s", g_err);
        CHECK(capability_aces(ro3) == 0 && capability_aces(in_ro3) == 0, "the renamed directory kept its grant: %d, %d on its file",
              capability_aces(ro3), capability_aces(in_ro3));
        CHECK(capability_aces(ro2) == 1, "the new directory has no grant of its own: %d", capability_aces(ro2));
        const wchar_t* b[] = {L"--revoke", ro2, NULL};
        CHECK(confine0(b) == 0 && strstr(g_out, "revoked") != NULL, "--revoke of the new ro2: %s %s", g_out, g_err);
        DeleteFileW(in_ro3);
        RemoveDirectoryW(ro3);
    }
    {
        /* granted, renamed, removed, a new directory made at its name: the old grant cannot be
         * found, the launch is refused; --revoke of the name forgets it, and the launch goes */
        wchar_t gone[MAX_PATH], gone_old[MAX_PATH], in_gone[MAX_PATH], in_gone_old[MAX_PATH];
        swprintf(gone, MAX_PATH, L"%ls\\gone", g_dir);
        swprintf(gone_old, MAX_PATH, L"%ls\\gone-old", g_dir);
        swprintf(in_gone, MAX_PATH, L"%ls\\f.txt", gone);
        swprintf(in_gone_old, MAX_PATH, L"%ls\\f.txt", gone_old);
        CreateDirectoryW(gone, NULL);
        write_text(in_gone, "gone\n");
        const wchar_t* a[] = {L"--read", gone, L"--", g_probe, L"read", in_gone, NULL};
        CHECK(confine0(a) == 0, "reading gone: %s", g_err);
        CHECK(MoveFileW(gone, gone_old) && DeleteFileW(in_gone_old) && RemoveDirectoryW(gone_old), "renaming then removing gone");
        CreateDirectoryW(gone, NULL);
        write_text(in_gone, "new\n");
        expect_refusal(a, "cannot be found", "a grant made for a directory that cannot be found");
        const wchar_t* b[] = {L"--revoke", gone, NULL};
        CHECK(confine0(b) == 0 && strstr(g_out, "cannot be found") != NULL, "--revoke of the name: %s %s", g_out, g_err);
        CHECK(confine0(a) == 0, "the launch after --revoke forgot the grant: %s", g_err);
        CHECK(confine0(b) == 0 && strstr(g_out, "revoked") != NULL, "--revoke of the new gone: %s %s", g_out, g_err);
        DeleteFileW(in_gone);
        RemoveDirectoryW(gone);
    }
    {
        /* granted, renamed, a new directory made at its name, then --revoke of that name: the
         * renamed one loses its grant too */
        wchar_t data[MAX_PATH], data_old[MAX_PATH], in_data[MAX_PATH], in_data_old[MAX_PATH];
        swprintf(data, MAX_PATH, L"%ls\\data", g_dir);
        swprintf(data_old, MAX_PATH, L"%ls\\data-old", g_dir);
        swprintf(in_data, MAX_PATH, L"%ls\\f.txt", data);
        swprintf(in_data_old, MAX_PATH, L"%ls\\f.txt", data_old);
        CreateDirectoryW(data, NULL);
        write_text(in_data, "data\n");
        const wchar_t* a[] = {L"--read", data, L"--", g_probe, L"read", in_data, NULL};
        CHECK(confine0(a) == 0, "reading data: %s", g_err);
        CHECK(MoveFileW(data, data_old), "renaming data");
        CreateDirectoryW(data, NULL);
        const wchar_t* b[] = {L"--revoke", data, NULL};
        CHECK(confine0(b) == 0 && strstr(g_out, "moved since") != NULL, "--revoke of the old name: %s %s", g_out, g_err);
        CHECK(capability_aces(data_old) == 0 && capability_aces(in_data_old) == 0,
              "--revoke of the old name left the renamed directory its grant: %d, %d on its file", capability_aces(data_old),
              capability_aces(in_data_old));
        DeleteFileW(in_data_old);
        RemoveDirectoryW(data_old);
        RemoveDirectoryW(data);
    }
    {
        /* a file of the tree this account cannot change: Windows passes over it and the grant
         * goes on, that file left unreadable from the container */
        wchar_t stuck[MAX_PATH], locked[MAX_PATH], open_file[MAX_PATH];
        swprintf(stuck, MAX_PATH, L"%ls\\stuck", g_dir);
        swprintf(locked, MAX_PATH, L"%ls\\locked.txt", stuck);
        swprintf(open_file, MAX_PATH, L"%ls\\open.txt", stuck);
        CreateDirectoryW(stuck, NULL);
        write_text(open_file, "open\n");
        write_text(locked, "locked\n");
        /* read only, for its owner too (OWNER RIGHTS): no WRITE_DAC; the directory deletes it */
        PSECURITY_DESCRIPTOR sd = NULL;
        CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FR;;;OW)", SDDL_REVISION_1, &sd, NULL) &&
                  SetFileSecurityW(locked, DACL_SECURITY_INFORMATION, sd),
              "a file of the tree this account cannot change");
        LocalFree(sd);
        const wchar_t* a[] = {L"--read", stuck, L"--", g_probe, L"read", open_file, NULL};
        CHECK(confine0(a) == 0, "a grant over a file it cannot change: %s", g_err);
        CHECK(capability_aces(open_file) == 1 && capability_aces(locked) == 0, "the grant over a file it cannot change: %d, %d on it",
              capability_aces(open_file), capability_aces(locked));
        const wchar_t* b[] = {L"--read", stuck, L"--", g_probe, L"read", locked, NULL};
        CHECK(confine0(b) == 1, "the file it could not change was read from the container");
        CHECK(DeleteFileW(locked), "the file this account cannot change, deleted (%lu)", GetLastError());

        /* a grant stopped halfway: its record "granting", a file of the tree without the ACE;
         * --check says so, and the next launch grants it again */
        CHECK(set_kept_state(stuck, "granting"), "the record of stuck's grant, set back to granting");
        CHECK(strip_inherited_capability_aces(open_file) && capability_aces(open_file) == 0, "a file without the inherited ACE");
        const wchar_t* c[] = {L"--check", L"--", g_kqvm, NULL};
        CHECK(confine0(c) == 0 && strstr(g_out, "stopped halfway") != NULL, "--check does not show the grant stopped halfway: %s", g_out);
        CHECK(confine0(a) == 0, "the grant made again: %s", g_err);
        CHECK(confine0(c) == 0 && strstr(g_out, "stopped halfway") == NULL, "the grant made again is still halfway: %s", g_out);
        CHECK(capability_aces(stuck) == 1 && capability_aces(open_file) == 1, "the grant made again: %d, %d on its file",
              capability_aces(stuck), capability_aces(open_file));
        const wchar_t* d[] = {L"--revoke", stuck, NULL};
        CHECK(confine0(d) == 0, "--revoke stuck: %s", g_err);
        DeleteFileW(open_file);
        RemoveDirectoryW(stuck);
    }
    {
        /* a drive's root, under its names: plain, in another case, "\\?\", a share's */
        wchar_t roots[4][32];
        swprintf(roots[0], 32, L"%lc:\\", g_dir[0]);
        swprintf(roots[1], 32, L"%lc:\\", (wchar_t)towlower(g_dir[0]));
        swprintf(roots[2], 32, L"\\\\?\\%lc:\\", g_dir[0]);
        swprintf(roots[3], 32, L"\\\\localhost\\%lc$", (wchar_t)towlower(g_dir[0]));
        for (int i = 0; i < 4; i++) {
            DWORD attrs = GetFileAttributesW(roots[i]);
            if (i == 3 && (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)) {
                printf("  note: no share reachable (%ls), a share's root is not played\n", roots[i]);
                continue;
            }
            const wchar_t* a[] = {L"--read", roots[i], L"--", g_probe, L"sleep", L"0", NULL};
            char what[96];
            snprintf(what, sizeof what, "--read of the root %ls", roots[i]);
            expect_refusal(a, "KQVM-E405", what);
            CHECK(strstr(g_err, "a drive's root") != NULL, "%s: not refused as a drive's root: %s", what, g_err);
        }
    }
    /* the ACEs of a launch on --temp, removed at its end; those of a launch killed while kqvm
     * runs, removed by the next */
    {
        const wchar_t* a[] = CONFINED(L"sleep", L"30000");
        PROCESS_INFORMATION pi;
        ZeroMemory(&pi, sizeof pi);
        CHECK(launch(a, NULL, 0, &pi) == 0, "the launch to kill did not start");
        int granted = 0;
        for (int i = 0; i < 100 && !granted; i++) {
            Sleep(50);
            granted = container_aces(tmpd) > 0;
        }
        CHECK(granted, "the running launch's ACEs were not seen");
        TerminateProcess(pi.hProcess, 9);
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hProcess);
        /* a grant is two ACEs: the directory's own, and the one its contents inherit */
        CHECK(container_aces(tmpd) > 0, "the killed launch left no ACE on --temp: the case checks nothing");
        const wchar_t* b[] = CONFINED(L"read", in_ro);
        CHECK(confine0(b) == 0, "the launch after the killed one: %s", g_err);
        CHECK(container_aces(ro) == 0 && container_aces(tmpd) == 0, "ACEs left after the next launch: %d on --read, %d on --temp",
              container_aces(ro), container_aces(tmpd));
    }

    /* kqvm-confine killed at any moment of its launch, before kqvm runs or after: kqvm, born in
     * the job, ends with it, never left suspended outside it. The kills are spread from 0 to
     * 1.2 times the time a launch takes to create its probe, measured here, so that some fall
     * between the creation and the end of the setting up whatever the machine's speed. */
    {
        int before = probes_alive();
        CHECK(before == 0, "%d probes left running by an earlier run, ended now", before);
        if (before > 0) {
            kill_probes();
        }
        const wchar_t* a[] = CONFINED(L"sleep", L"30000");
        long long until_probe = 0;
        for (int m = 0; m < 3; m++) {
            PROCESS_INFORMATION pi;
            ZeroMemory(&pi, sizeof pi);
            long long t0 = now_us();
            if (launch(a, NULL, 0, &pi) != 0) {
                continue;
            }
            while (probes_now() == 0 && now_us() - t0 < 10000000) {
            }
            long long took = now_us() - t0;
            until_probe = took > until_probe ? took : until_probe;
            TerminateProcess(pi.hProcess, 9);
            WaitForSingleObject(pi.hProcess, INFINITE);
            CloseHandle(pi.hProcess);
            probes_alive();
        }
        CHECK(until_probe > 0 && until_probe < 10000000, "a launch never created its probe (%lld us)", until_probe);
        int started = 0, orphans = 0;
        const int kills = 40;
        for (int i = 0; i < kills; i++) {
            PROCESS_INFORMATION pi;
            ZeroMemory(&pi, sizeof pi);
            long long t0 = now_us();
            if (launch(a, NULL, 0, &pi) != 0) {
                CHECK(0, "launch %d to kill did not start", i);
                continue;
            }
            wait_us(until_probe * 12 / 10 * i / (kills - 1) - (now_us() - t0));
            started += probes_now() > 0;
            TerminateProcess(pi.hProcess, 9);
            WaitForSingleObject(pi.hProcess, INFINITE);
            CloseHandle(pi.hProcess);
            /* one left after 2 s is an orphan: counted, and ended so that the next kill counts
             * its own */
            int left = probes_alive_after(2000);
            if (left > 0) {
                orphans += left;
                kill_probes();
            }
        }
        printf("  note: %d of %d launches killed had their probe created (a launch creates it after %lld ms)\n", started, kills,
               until_probe / 1000);
        CHECK(orphans == 0, "%d kqvm left running after their kqvm-confine was killed, ended now", orphans);
        const wchar_t* b[] = CONFINED(L"read", in_ro);
        CHECK(confine0(b) == 0 && container_aces(tmpd) == 0, "the launch after the killed ones: %s", g_err);
    }

    /* the kept grants taken back: --read, and the directories of the probe and of kqvm */
    {
        wchar_t probe_dir[MAX_PATH], kqvm_dir[MAX_PATH];
        directory_of(g_probe, probe_dir, MAX_PATH);
        directory_of(g_kqvm, kqvm_dir, MAX_PATH);
        const wchar_t* a[] = {L"--revoke", ro, L"--revoke", probe_dir, L"--revoke", kqvm_dir, NULL};
        CHECK(confine0(a) == 0, "--revoke of the kept grants: %s", g_err);
        CHECK(capability_aces(ro) == 0 && capability_aces(probe_dir) == 0, "kept grants left: %d on --read, %d on the probe's",
              capability_aces(ro), capability_aces(probe_dir));
    }
    DeleteFileW(in_ro);
    DeleteFileW(in_ro2);
    DeleteFileW(in_ro_later);
    RemoveDirectoryW(ro2);
    DeleteFileW(in_tmp);
    DeleteFileW(in_ro_new);
    DeleteFileW(out_new);
    DeleteFileW(outside);
    RemoveDirectoryW(ro);
    RemoveDirectoryW(tmpd);
    RemoveDirectoryW(g_dir);
    if (failures == 0) {
        printf("test_confine_win32: all passed\n");
        return 0;
    }
    printf("test_confine_win32: %d failure(s)\n", failures);
    return 1;
}
