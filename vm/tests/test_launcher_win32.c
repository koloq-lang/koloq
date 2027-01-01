/* The Windows tool launcher (src/launcher/koloq_launcher_win32.c), run for
 * real: copied under a tool's name beside a fake VM that prints the
 * arguments it receives. Checks what the POSIX launcher guarantees too
 * -- arguments forwarded untouched, the heap default and its environment
 * override, the `--` after the program, the VM's exit code -- plus the DAP
 * form (vm_args, no program) and the error paths.
 *
 * KQVM_TEST_LAUNCHER and KQVM_TEST_FAKE_VM are the two executables' paths,
 * baked in by tests/CMakeLists.txt. Windows only.
 */
#include <windows.h>
#include <aclapi.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

static wchar_t g_dir[MAX_PATH]; /* ends with '\' */

static void path_in(wchar_t* out, const wchar_t* leaf) {
    swprintf(out, MAX_PATH, L"%ls%ls", g_dir, leaf);
}

static void write_file(const wchar_t* leaf, const char* text) {
    wchar_t p[MAX_PATH];
    path_in(p, leaf);
    FILE* f = _wfopen(p, L"wb");
    assert(f != NULL);
    fputs(text, f);
    fclose(f);
}

/* Runs `tool.exe <args>` (args as a raw command-line tail) and returns its
 * exit code; its stdout lands in `out`. */
static DWORD run(const wchar_t* tool, const wchar_t* args, char* out, size_t cap) {
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE rd, wr;
    assert(CreatePipe(&rd, &wr, &sa, 0));
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    wchar_t exe[MAX_PATH];
    path_in(exe, tool);
    static wchar_t cmd[8192];
    swprintf(cmd, 8192, L"\"%ls\" %ls", exe, args);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi;
    assert(CreateProcessW(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi));
    CloseHandle(wr);

    size_t len = 0;
    DWORD got;
    while (len + 1 < cap && ReadFile(rd, out + len, (DWORD)(cap - 1 - len), &got, NULL) && got > 0) {
        len += got;
    }
    out[len] = '\0';
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 99;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code;
}

static void copy_exe(const wchar_t* from, const wchar_t* leaf) {
    wchar_t to[MAX_PATH];
    path_in(to, leaf);
    assert(CopyFileW(from, to, FALSE));
}

/* ---- An application (`kqapp install`'s .exe and .launch) ---------------------------------- */

static int failures = 0;
#define EXPECT(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char g_out[16384], g_err[16384];

static void read_all(HANDLE h, char* buf, size_t cap) {
    size_t len = 0;
    DWORD got;
    while (len + 1 < cap && ReadFile(h, buf + len, (DWORD)(cap - 1 - len), &got, NULL) && got > 0) {
        len += got;
    }
    buf[len] = '\0';
}

/* Runs `<dir>app\myapp.exe <args>`; its stdout in g_out, its stderr in g_err (CR taken off). */
static DWORD run_app(const wchar_t* args) {
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE o_r = NULL, o_w = NULL, e_r = NULL, e_w = NULL;
    BOOL piped = CreatePipe(&o_r, &o_w, &sa, 0);
    piped = piped && CreatePipe(&e_r, &e_w, &sa, 0);
    assert(piped);
    SetHandleInformation(o_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(e_r, HANDLE_FLAG_INHERIT, 0);
    wchar_t exe[MAX_PATH];
    path_in(exe, L"app\\myapp.exe");
    static wchar_t cmd[8192];
    swprintf(cmd, 8192, L"\"%ls\" %ls", exe, args);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = o_w;
    si.hStdError = e_w;
    PROCESS_INFORMATION pi;
    assert(CreateProcessW(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi));
    CloseHandle(o_w);
    CloseHandle(e_w);
    read_all(o_r, g_out, sizeof g_out);
    read_all(e_r, g_err, sizeof g_err);
    CloseHandle(o_r);
    CloseHandle(e_r);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 99;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    char* w = g_err;
    for (char* r = g_err; *r != '\0'; r++) {
        if (*r != '\r') {
            *w++ = *r;
        }
    }
    *w = '\0';
    return code;
}

/* The file `leaf` readable by its user alone: one explicit entry, nothing inherited (a secret
 * file as `icacls <file> /inheritance:r /grant:r %USERNAME%:R` leaves it). */
static void own_only(const wchar_t* leaf) {
    wchar_t p[MAX_PATH];
    path_in(p, leaf);
    EXPLICIT_ACCESSW ea;
    ZeroMemory(&ea, sizeof ea);
    BuildExplicitAccessWithNameW(&ea, L"CURRENT_USER", GENERIC_ALL, SET_ACCESS, NO_INHERITANCE);
    PACL acl = NULL;
    assert(SetEntriesInAclW(1, &ea, NULL, &acl) == ERROR_SUCCESS);
    assert(SetNamedSecurityInfoW(p, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                 NULL, NULL, acl, NULL) == ERROR_SUCCESS);
    LocalFree(acl);
}

/* Adds to the file `leaf` an entry that gives `who` its reading. */
static void grant_read(const wchar_t* leaf, WELL_KNOWN_SID_TYPE who) {
    wchar_t p[MAX_PATH];
    path_in(p, leaf);
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof sid;
    assert(CreateWellKnownSid(who, NULL, sid, &size));
    PACL old = NULL, acl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    assert(GetNamedSecurityInfoW(p, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old, NULL, &sd) == ERROR_SUCCESS);
    EXPLICIT_ACCESSW ea;
    ZeroMemory(&ea, sizeof ea);
    ea.grfAccessPermissions = GENERIC_READ;
    ea.grfAccessMode = GRANT_ACCESS;
    ea.grfInheritance = NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    ea.Trustee.ptstrName = (LPWSTR)sid;
    assert(SetEntriesInAclW(1, &ea, old, &acl) == ERROR_SUCCESS);
    assert(SetNamedSecurityInfoW(p, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, acl, NULL) == ERROR_SUCCESS);
    LocalFree(acl);
    LocalFree(sd);
}

/* The .launch kqapp writes, with `extra` lines before vm_args. */
static void write_app_launch(const char* extra, const char* kqx_utf8, const char* bin_utf8) {
    static char text[16384];
    snprintf(text, sizeof text,
             "# GENERATED by kqapp install -- myapp 1.0; do not edit\nvm=kqvm\nvm_from_path=1\napp=myapp 1.0\n"
             "unset=KOLOQ_LIB_DIR\n%svm_args=-l \"%s\" --heap-size 64M\nkqx=%s\n",
             extra, bin_utf8, kqx_utf8);
    write_file(L"app\\myapp.launch", text);
}

static void app_checks(void) {
    wchar_t app_dir[MAX_PATH], vm_dir[MAX_PATH], bin_dir[MAX_PATH], kqx[MAX_PATH], sys[MAX_PATH];
    path_in(app_dir, L"app");
    path_in(vm_dir, L"vm");
    path_in(bin_dir, L"app\\bin");
    path_in(kqx, L"app\\bin\\myapp.kqx");
    CreateDirectoryW(app_dir, NULL);
    CreateDirectoryW(vm_dir, NULL);
    CreateDirectoryW(bin_dir, NULL);
    copy_exe(L"" KQVM_TEST_LAUNCHER, L"app\\myapp.exe");
    copy_exe(L"" KQVM_TEST_FAKE_VM, L"vm\\kqvm.exe");
    write_file(L"app\\bin\\myapp.kqx", "not really a program");
    write_file(L"lf.txt", "filepass\nsecond line\n");
    write_file(L"crlf.txt", "crlfpass\r\n");
    own_only(L"lf.txt");
    own_only(L"crlf.txt");
    char kqx8[MAX_PATH * 3], bin8[MAX_PATH * 3], lf8[MAX_PATH * 3], crlf8[MAX_PATH * 3];
    wchar_t lf[MAX_PATH], crlf[MAX_PATH];
    path_in(lf, L"lf.txt");
    path_in(crlf, L"crlf.txt");
    WideCharToMultiByte(CP_UTF8, 0, kqx, -1, kqx8, sizeof kqx8, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, bin_dir, -1, bin8, sizeof bin8, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, lf, -1, lf8, sizeof lf8, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, crlf, -1, crlf8, sizeof crlf8, NULL, NULL);
    GetSystemDirectoryW(sys, MAX_PATH);
    static wchar_t path[2 * MAX_PATH + 2];
    swprintf(path, 2 * MAX_PATH + 2, L"%ls;%ls", vm_dir, sys);
    SetEnvironmentVariableW(L"PATH", path);
    SetEnvironmentVariableW(L"FAKE_VM_ENV", L"KOLOQ_LIB_DIR,LOG_LEVEL,MODE,API_TOKEN,DB_PASS");
    SetEnvironmentVariableW(L"KOLOQ_LIB_DIR", L"C:\\elsewhere");
    SetEnvironmentVariableW(L"LOG_LEVEL", L"caller's");
    SetEnvironmentVariableW(L"ZLOG_TOKEN", L"tokentoken");
    static char extra[4096], want[16384];

    /* The VM is the PATH's; the environment in the POSIX launcher's order; the caller's
     * arguments as they came, even those cmd would read again; no `--` after the program. */
    snprintf(extra, sizeof extra,
             "env=LOG_LEVEL=info 100%%\nsecret=API_TOKEN=env:ZLOG_TOKEN\nsecret=DB_PASS=file:%s\n"
             "default=MODE=fast\nrequire=DATABASE_URL=myapp: The database (a URL)\ntype=PORT=int\n",
             lf8);
    write_app_launch(extra, kqx8, bin8);
    SetEnvironmentVariableW(L"DATABASE_URL", L"x");
    DWORD st = run_app(L"a&b x|y %ZLOG_TOKEN% \"50%\" \"two words\"");
    snprintf(want, sizeof want,
             "argv[1]=-l\nargv[2]=%s\nargv[3]=--heap-size\nargv[4]=64M\nargv[5]=%s\n"
             "argv[6]=a&b\nargv[7]=x|y\nargv[8]=%%ZLOG_TOKEN%%\nargv[9]=50%%\nargv[10]=two words\n"
             "env[KOLOQ_LIB_DIR] unset\nenv[LOG_LEVEL]=info 100%%\nenv[MODE]=fast\nenv[API_TOKEN]=tokentoken\n"
             "env[DB_PASS]=filepass\nsecond line\n",
             bin8, kqx8);
    EXPECT(st == 0 && strcmp(g_out, want) == 0, "the application's run: status %lu\n%s\n(stderr: %s)", st, g_out, g_err);

    /* The caller's values win over a default and a reference; a CRLF file loses its CRLF. */
    snprintf(extra, sizeof extra, "secret=DB_PASS=file:%s\ndefault=MODE=fast\n", crlf8);
    write_app_launch(extra, kqx8, bin8);
    SetEnvironmentVariableW(L"MODE", L"slow");
    st = run_app(L"");
    EXPECT(strstr(g_out, "env[MODE]=slow\n") != NULL && strstr(g_out, "env[DB_PASS]=crlfpass\n") != NULL,
           "the caller's MODE, a CRLF file: %s", g_out);
    SetEnvironmentVariableW(L"MODE", NULL);
    SetEnvironmentVariableW(L"API_TOKEN", L"mine");
    snprintf(extra, sizeof extra, "secret=API_TOKEN=env:ZLOG_TOKEN\n");
    write_app_launch(extra, kqx8, bin8);
    st = run_app(L"");
    EXPECT(strstr(g_out, "env[API_TOKEN]=mine\n") != NULL, "the caller's secret: %s", g_out);
    SetEnvironmentVariableW(L"API_TOKEN", NULL);

    /* A secret by command: its first output, the line ending off; one that fails, one that
     * gives nothing. A failure names the variable and the form only, and nothing runs. */
    write_app_launch("secret=API_TOKEN=command:echo cmdpass\n", kqx8, bin8);
    st = run_app(L"");
    EXPECT(st == 0 && strstr(g_out, "env[API_TOKEN]=cmdpass\n") != NULL, "a secret by command: %lu %s %s", st, g_out, g_err);
    write_app_launch("secret=API_TOKEN=command:exit 3\n", kqx8, bin8);
    st = run_app(L"");
    EXPECT(st == 1 && g_out[0] == '\0' &&
               strcmp(g_err, "myapp 1.0: API_TOKEN (secret) not found: not in the environment, and the command of its reference failed (status 3)\n") == 0,
           "a command that fails: %lu `%s`", st, g_err);
    write_app_launch("secret=API_TOKEN=command:type nul\n", kqx8, bin8);
    st = run_app(L"");
    EXPECT(st == 1 && strcmp(g_err, "myapp 1.0: API_TOKEN (secret) not found: not in the environment, and the command of its reference gave nothing\n") == 0,
           "a command that gives nothing: %lu `%s`", st, g_err);
    write_app_launch("secret=API_TOKEN=env:NOT_SET_HERE\n", kqx8, bin8);
    st = run_app(L"");
    EXPECT(st == 1 && strcmp(g_err, "myapp 1.0: API_TOKEN (secret) not found: not in the environment, and the variable of its reference is not set\n") == 0,
           "a variable that is not set: %lu `%s`", st, g_err);
    write_app_launch("secret=DB_PASS=file:C:\\no\\such\\file\n", kqx8, bin8);
    st = run_app(L"");
    EXPECT(st == 1 && strcmp(g_err, "myapp 1.0: DB_PASS (secret) not found: not in the environment, and the file of its reference cannot be read\n") == 0,
           "a file that is not there: %lu `%s`", st, g_err);

    /* A file others can read is refused before it is read, the message saying how to restrict
     * it, never its path: one Everyone may read, one Users may read. */
    static const WELL_KNOWN_SID_TYPE others[] = {WinWorldSid, WinBuiltinUsersSid};
    for (int k = 0; k < 2; k++) {
        write_file(L"open.txt", "openpass\n");
        own_only(L"open.txt");
        grant_read(L"open.txt", others[k]);
        char open8[MAX_PATH * 3];
        wchar_t open_path[MAX_PATH];
        path_in(open_path, L"open.txt");
        WideCharToMultiByte(CP_UTF8, 0, open_path, -1, open8, sizeof open8, NULL, NULL);
        snprintf(extra, sizeof extra, "secret=DB_PASS=file:%s\n", open8);
        write_app_launch(extra, kqx8, bin8);
        st = run_app(L"");
        EXPECT(st == 1 && g_out[0] == '\0' &&
                   strcmp(g_err, "myapp 1.0: DB_PASS (secret) not found: not in the environment, and the file of its "
                                 "reference is readable by others (it must be readable by its owner only, as with "
                                 "icacls <file> /inheritance:r /grant:r %USERNAME%:R)\n") == 0,
               "a file others can read (%d): %lu `%s`", k, st, g_err);
        DeleteFileW(open_path);
    }

    /* Every check, every message, then 1: two required, a value that is not an int. */
    SetEnvironmentVariableW(L"DATABASE_URL", NULL);
    SetEnvironmentVariableW(L"PORT", L"loud");
    write_app_launch("require=DATABASE_URL=myapp: The database (a URL)\nrequire=API_KEY=myapp: A key\ntype=PORT=int\n"
                     "type=FLAG=bool\n", kqx8, bin8);
    st = run_app(L"");
    EXPECT(st == 1 && g_out[0] == '\0' &&
               strcmp(g_err, "myapp 1.0: needs DATABASE_URL (myapp: The database (a URL)): set it\n"
                             "myapp 1.0: needs API_KEY (myapp: A key): set it\n"
                             "myapp 1.0: PORT is not an int\n") == 0,
           "the checks: %lu `%s`", st, g_err);
    SetEnvironmentVariableW(L"PORT", L"-8080");
    SetEnvironmentVariableW(L"FLAG", L"TRUE");
    write_app_launch("type=PORT=int\ntype=FLAG=bool\n", kqx8, bin8);
    EXPECT(run_app(L"") == 0, "values that fit their types: `%s`", g_err);
    SetEnvironmentVariableW(L"PORT", NULL);
    SetEnvironmentVariableW(L"FLAG", NULL);

    /* The ABI identity, checked before anything else: the same as the runtime's, one it
     * accepts, a VM without --abi (its --version), and one it refuses -- the message, 1, and
     * nothing run, not even a secret's command. */
    const char* abi_lines = "abi=1+f8;1.0.0-rc.2\nbuilt_for=koloq-1+f8;1.0.0-rc.2\n";
    write_app_launch(abi_lines, kqx8, bin8);
    SetEnvironmentVariableW(L"FAKE_VM_ABI", L"1+f8;1.0.0-rc.2");
    st = run_app(L"");
    EXPECT(st == 0 && strstr(g_out, "argv[1]=-l\n") != NULL, "the runtime's own identity: %lu `%s` `%s`", st, g_out, g_err);
    SetEnvironmentVariableW(L"FAKE_VM_ABI", L"1+f9;1.1.0");
    SetEnvironmentVariableW(L"FAKE_VM_ACCEPTS", L"1+f8;1.0.0-rc.2");
    st = run_app(L"");
    EXPECT(st == 0 && strstr(g_out, "argv[1]=-l\n") != NULL, "an identity the runtime accepts: %lu `%s` `%s`", st, g_out, g_err);
    SetEnvironmentVariableW(L"FAKE_VM_ACCEPTS", NULL);
    snprintf(extra, sizeof extra, "%ssecret=API_TOKEN=command:echo ran> \"%s.ran\"\n", abi_lines, kqx8);
    write_app_launch(extra, kqx8, bin8);
    st = run_app(L"");
    wchar_t ran[MAX_PATH];
    swprintf(ran, MAX_PATH, L"%ls.ran", kqx);
    EXPECT(st == 1 && g_out[0] == '\0' && GetFileAttributesW(ran) == INVALID_FILE_ATTRIBUTES &&
               strcmp(g_err, "myapp 1.0: built for koloq-1+f8;1.0.0-rc.2, this runtime is koloq-1+f9;1.1.0: kqapp update myapp\n") == 0,
           "an identity the runtime refuses: %lu `%s` `%s`", st, g_out, g_err);
    SetEnvironmentVariableW(L"FAKE_VM_ABI", NULL);
    SetEnvironmentVariableW(L"FAKE_VM_VERSION", L"1.0.0-rc.1+b34");
    write_app_launch(abi_lines, kqx8, bin8);
    st = run_app(L"");
    EXPECT(st == 1 && strcmp(g_err, "myapp 1.0: built for koloq-1+f8;1.0.0-rc.2, this runtime is koloq-1.0.0-rc.1: kqapp update myapp\n") == 0,
           "a VM without --abi, by its version: %lu `%s`", st, g_err);
    SetEnvironmentVariableW(L"FAKE_VM_VERSION", NULL);
    DeleteFileW(ran);

    /* The VM's status comes back. */
    SetEnvironmentVariableW(L"FAKE_VM_EXIT", L"3");
    write_app_launch("", kqx8, bin8);
    EXPECT(run_app(L"") == 3, "the VM's status");
    SetEnvironmentVariableW(L"FAKE_VM_EXIT", NULL);

    /* No kqvm on the PATH -- one beside the launcher does not count: 127, nothing run. */
    copy_exe(L"" KQVM_TEST_FAKE_VM, L"app\\kqvm.exe");
    SetEnvironmentVariableW(L"PATH", sys);
    st = run_app(L"");
    EXPECT(st == 127 && g_out[0] == '\0' && strcmp(g_err, "myapp: no kqvm on PATH: install the Koloq runtime\n") == 0,
           "no kqvm on PATH: %lu `%s` `%s`", st, g_out, g_err);

    /* An application installed with its Runtime: that Runtime's VM, the PATH having none;
     * the Runtime gone: 127, nothing run. */
    wchar_t rt_dir[MAX_PATH], rt_bin[MAX_PATH], rt_vm[MAX_PATH];
    path_in(rt_dir, L"rt");
    path_in(rt_bin, L"rt\\bin");
    path_in(rt_vm, L"rt\\bin\\kqvm.exe");
    CreateDirectoryW(rt_dir, NULL);
    CreateDirectoryW(rt_bin, NULL);
    copy_exe(L"" KQVM_TEST_FAKE_VM, L"rt\\bin\\kqvm.exe");
    char rt_vm8[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, rt_vm, -1, rt_vm8, sizeof rt_vm8, NULL, NULL);
    snprintf(extra, sizeof extra, "vm_path=%s\n", rt_vm8);
    write_app_launch(extra, kqx8, bin8);
    st = run_app(L"");
    EXPECT(st == 0 && strstr(g_out, "argv[1]=-l\n") != NULL, "the Runtime's own VM: %lu `%s` `%s`", st, g_out, g_err);
    DeleteFileW(rt_vm);
    st = run_app(L"");
    snprintf(want, sizeof want, "myapp: its Koloq Runtime is missing (%s): kqapp install --force reinstalls it\n", rt_vm8);
    EXPECT(st == 127 && g_out[0] == '\0' && strcmp(g_err, want) == 0, "the Runtime gone: %lu `%s` `%s`", st, g_out, g_err);
    RemoveDirectoryW(rt_bin);
    RemoveDirectoryW(rt_dir);
    SetEnvironmentVariableW(L"PATH", path);

    /* Without vm_from_path the application's keys are inert: a tool's launch, as before. */
    snprintf(extra, sizeof extra,
             "# test\nvm=kqvm\nunset=PATH\nenv=MODE=set\nsecret=API_TOKEN=command:exit 3\nrequire=NOPE=x\n"
             "type=PORT=int\nkqx=bin\\myapp.kqx\n");
    write_file(L"app\\myapp.launch", extra);
    SetEnvironmentVariableW(L"PORT", L"loud");
    st = run_app(L"z");
    wchar_t beside[MAX_PATH];
    path_in(beside, L"app\\kqvm.exe");
    snprintf(want, sizeof want,
             "argv[1]=%s\nargv[2]=--\nargv[3]=z\nenv[KOLOQ_LIB_DIR]=C:\\elsewhere\nenv[LOG_LEVEL]=caller's\n"
             "env[MODE] unset\nenv[API_TOKEN] unset\nenv[DB_PASS] unset\n",
             kqx8);
    EXPECT(st == 0 && strcmp(g_out, want) == 0, "inert keys without vm_from_path: %lu\n%s\n(stderr: %s)", st, g_out, g_err);
    SetEnvironmentVariableW(L"PORT", NULL);

    const wchar_t* leaves[] = {L"app\\myapp.exe", L"app\\myapp.launch", L"app\\kqvm.exe", L"app\\bin\\myapp.kqx",
                               L"vm\\kqvm.exe", L"lf.txt", L"crlf.txt"};
    for (size_t i = 0; i < sizeof(leaves) / sizeof(leaves[0]); i++) {
        wchar_t p[MAX_PATH];
        path_in(p, leaves[i]);
        DeleteFileW(p);
    }
    RemoveDirectoryW(bin_dir);
    RemoveDirectoryW(app_dir);
    RemoveDirectoryW(vm_dir);
}

int main(void) {
    wchar_t tmp[MAX_PATH];
    assert(GetTempPathW(MAX_PATH, tmp) > 0);
    swprintf(g_dir, MAX_PATH, L"%lskqvm_test_launcher_%lu\\", tmp, GetCurrentProcessId());
    CreateDirectoryW(g_dir, NULL);
    wchar_t kqx_dir[MAX_PATH];
    path_in(kqx_dir, L"kqx");
    CreateDirectoryW(kqx_dir, NULL);

    copy_exe(L"" KQVM_TEST_LAUNCHER, L"mytool.exe");
    copy_exe(L"" KQVM_TEST_LAUNCHER, L"my-dap.exe");
    copy_exe(L"" KQVM_TEST_FAKE_VM, L"fakevm.exe");
    write_file(L"mytool.launch", "# test\nvm=fakevm\nheap=512M\nkqx=kqx\\mytool.kqx\n");
    write_file(L"kqx\\mytool.kqx", "not really a program");
    write_file(L"my-dap.launch", "vm=fakevm\r\nvm_args=--dap-server\r\n");

    char kqx_utf8[MAX_PATH * 3];
    wchar_t kqx_path[MAX_PATH];
    path_in(kqx_path, L"kqx\\mytool.kqx");
    WideCharToMultiByte(CP_UTF8, 0, kqx_path, -1, kqx_utf8, sizeof(kqx_utf8), NULL, NULL);

    static char out[16384];
    static char want[16384];

    /* Arguments untouched -- spaces, an escaped quote, an empty one -- after
     * the heap, the program and `--`; the VM's exit code comes back. */
    SetEnvironmentVariableW(L"FAKE_VM_EXIT", L"7");
    assert(run(L"mytool.exe", L"a \"b c\" \"d\\\"e\" \"\"", out, sizeof(out)) == 7);
    snprintf(want, sizeof(want),
             "argv[1]=--heap-size\nargv[2]=512M\nargv[3]=%s\nargv[4]=--\n"
             "argv[5]=a\nargv[6]=b c\nargv[7]=d\"e\nargv[8]=\n",
             kqx_utf8);
    assert(strcmp(out, want) == 0);

    /* KOLOQ_<NAME>_HEAP_SIZE overrides the default; no arguments at all. */
    SetEnvironmentVariableW(L"FAKE_VM_EXIT", NULL);
    SetEnvironmentVariableW(L"KOLOQ_MYTOOL_HEAP_SIZE", L"2G");
    assert(run(L"mytool.exe", L"", out, sizeof(out)) == 0);
    snprintf(want, sizeof(want), "argv[1]=--heap-size\nargv[2]=2G\nargv[3]=%s\nargv[4]=--\n", kqx_utf8);
    assert(strcmp(out, want) == 0);
    SetEnvironmentVariableW(L"KOLOQ_MYTOOL_HEAP_SIZE", NULL);

    /* The DAP form: vm_args, no program, no heap (CRLF config accepted). */
    assert(run(L"my-dap.exe", L"x", out, sizeof(out)) == 0);
    assert(strcmp(out, "argv[1]=--dap-server\nargv[2]=x\n") == 0);

    /* The launcher's job lets the VM's children leave it by asking: the VM reads that to put
     * each in a job of its own, out of those around the launcher (pal_win32_process_spawn). */
    SetEnvironmentVariableW(L"FAKE_VM_JOB", L"1");
    assert(run(L"my-dap.exe", L"", out, sizeof(out)) == 0);
    assert(strcmp(out, "argv[1]=--dap-server\njob[breakaway]=1\n") == 0);
    SetEnvironmentVariableW(L"FAKE_VM_JOB", NULL);

    /* A missing program fails loudly (1, nothing run). */
    assert(DeleteFileW(kqx_path));
    assert(run(L"mytool.exe", L"a", out, sizeof(out)) == 1);
    assert(out[0] == '\0');

    /* A missing .launch too. */
    wchar_t cfg[MAX_PATH];
    path_in(cfg, L"my-dap.launch");
    assert(DeleteFileW(cfg));
    assert(run(L"my-dap.exe", L"", out, sizeof(out)) == 1);

    const wchar_t* leaves[] = {L"mytool.exe", L"my-dap.exe", L"fakevm.exe", L"mytool.launch"};
    for (size_t i = 0; i < sizeof(leaves) / sizeof(leaves[0]); i++) {
        wchar_t p[MAX_PATH];
        path_in(p, leaves[i]);
        DeleteFileW(p);
    }
    RemoveDirectoryW(kqx_dir);
    app_checks();
    RemoveDirectoryW(g_dir);
    if (failures > 0) {
        printf("test_launcher_win32: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_launcher_win32: all passed\n");
    return 0;
}
