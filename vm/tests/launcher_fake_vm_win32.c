/* A stand-in VM for test_launcher_win32: prints each argument it received,
 * as its CRT parsed them, one `argv[i]=<value>` line each (UTF-8), then
 * exits with $FAKE_VM_EXIT (default 0). With $FAKE_VM_JOB set, also prints whether its job
 * lets a child leave it (JOB_OBJECT_LIMIT_BREAKAWAY_OK). Windows only. */
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>

/* The VM's own answers the launcher asks for: `--abi` prints $FAKE_VM_ABI (status 2 when it is
 * unset: a VM without the option), `--version` prints `kqvm $FAKE_VM_VERSION (build 1)`, and
 * `--accepts-abi X` ends with 0 when X is $FAKE_VM_ACCEPTS, else 1. -1 when argv is none of them. */
static int fake_vm_answer(int argc, wchar_t** argv) {
    static wchar_t value[256];
    if (argc == 2 && wcscmp(argv[1], L"--abi") == 0) {
        DWORD n = GetEnvironmentVariableW(L"FAKE_VM_ABI", value, 256);
        if (n == 0 || n >= 256) {
            return 2;
        }
        wprintf(L"%ls\n", value);
        return 0;
    }
    if (argc == 2 && wcscmp(argv[1], L"--version") == 0) {
        DWORD n = GetEnvironmentVariableW(L"FAKE_VM_VERSION", value, 256);
        wprintf(L"kqvm %ls (build 1)\n", (n > 0 && n < 256) ? value : L"0.0.0");
        return 0;
    }
    if (argc == 3 && wcscmp(argv[1], L"--accepts-abi") == 0) {
        DWORD n = GetEnvironmentVariableW(L"FAKE_VM_ACCEPTS", value, 256);
        return (n > 0 && n < 256 && wcscmp(argv[2], value) == 0) ? 0 : 1;
    }
    return -1;
}

int wmain(int argc, wchar_t** argv) {
    int answer = fake_vm_answer(argc, argv);
    if (answer >= 0) {
        fflush(stdout);
        return answer;
    }
    _setmode(_fileno(stdout), _O_BINARY); /* LF, as the test expects */
    for (int i = 1; i < argc; i++) {
        char utf8[4096];
        if (WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, utf8, sizeof(utf8), NULL, NULL) == 0) {
            utf8[0] = '\0';
        }
        printf("argv[%d]=%s\n", i, utf8);
    }
    if (GetEnvironmentVariableW(L"FAKE_VM_JOB", NULL, 0) > 0) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
        BOOL in_job = QueryInformationJobObject(NULL, JobObjectExtendedLimitInformation, &limits, sizeof(limits), NULL);
        printf("job[breakaway]=%d\n", in_job && (limits.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_BREAKAWAY_OK) != 0);
    }
    /* FAKE_VM_ENV=A,B: each one's value, `env[A]=<value>`, or `env[A] unset` */
    static wchar_t names[1024], value[4096];
    DWORD k = GetEnvironmentVariableW(L"FAKE_VM_ENV", names, 1024);
    if (k > 0 && k < 1024) {
        wchar_t* ctx = NULL;
        for (wchar_t* name = wcstok(names, L",", &ctx); name != NULL; name = wcstok(NULL, L",", &ctx)) {
            char n8[256], v8[4096 * 3];
            WideCharToMultiByte(CP_UTF8, 0, name, -1, n8, sizeof(n8), NULL, NULL);
            DWORD vn = GetEnvironmentVariableW(name, value, 4096);
            if (vn == 0 || vn >= 4096) {
                printf("env[%s] unset\n", n8);
            } else {
                WideCharToMultiByte(CP_UTF8, 0, value, -1, v8, sizeof(v8), NULL, NULL);
                printf("env[%s]=%s\n", n8, v8);
            }
        }
    }
    fflush(stdout);
    wchar_t code[16];
    DWORD n = GetEnvironmentVariableW(L"FAKE_VM_EXIT", code, 16);
    return (n > 0 && n < 16) ? _wtoi(code) : 0;
}
