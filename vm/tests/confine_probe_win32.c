/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What test_confine_win32 starts confined in kqvm's place: one action, its exit status what
 * became of it -- 0 done, 1 refused, 2 a wrong use.
 *
 *     confine_probe read <file> | write <file> | spawn | connect <port> | channel <socket>
 *                 | closed <handle> <path> | alloc <megabytes> | sleep <milliseconds>
 *                 | forge <directory> <file>
 *
 * forge: a token of this process's container, made by this process, that holds the capability
 * kqvm-confine derives for <directory>; then <file> read under it. Unconfined, the token is
 * one of a container of its own. 1 when the file was read, 0 when the token or the read was
 * refused.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* Whether `h` names a handle of this process. In an AppContainer, Windows checks handles
 * strictly: an invalid one raises STATUS_INVALID_HANDLE instead of failing the call. */
static int handle_exists(HANDLE h) {
    DWORD flags = 0;
    __try {
        return GetHandleInformation(h, &flags) ? 1 : 0;
    } __except (GetExceptionCode() == STATUS_INVALID_HANDLE ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return 0;
    }
}

typedef LONG(NTAPI* create_lowbox_fn)(PHANDLE, HANDLE, ACCESS_MASK, PVOID, PSID, ULONG, PSID_AND_ATTRIBUTES, ULONG, PHANDLE);
typedef BOOL(WINAPI* derive_capability_fn)(LPCWSTR, PSID**, DWORD*, PSID**, DWORD*);
typedef HRESULT(WINAPI* derive_container_fn)(PCWSTR, PSID*);

static int forge(const wchar_t* dir, const wchar_t* file) {
    HMODULE nt = GetModuleHandleW(L"ntdll.dll"), kb = GetModuleHandleW(L"kernelbase.dll");
    HMODULE ue = LoadLibraryW(L"userenv.dll");
    create_lowbox_fn create = nt ? (create_lowbox_fn)(void (*)(void))GetProcAddress(nt, "NtCreateLowBoxToken") : NULL;
    derive_capability_fn derive = kb ? (derive_capability_fn)(void (*)(void))GetProcAddress(kb, "DeriveCapabilitySidsFromName") : NULL;
    derive_container_fn container = ue ? (derive_container_fn)(void (*)(void))GetProcAddress(ue, "DeriveAppContainerSidFromAppContainerName") : NULL;
    if (create == NULL || derive == NULL || container == NULL) {
        printf("forge: no NtCreateLowBoxToken here\n");
        return 0;
    }
    static wchar_t name[32768 + 32];
    swprintf(name, 32768 + 32, L"kqvm-confine read %ls", dir);
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, name, -1, name, 32768 + 32, NULL, NULL, 0);
    PSID* groups = NULL;
    PSID* caps = NULL;
    DWORD gn = 0, cn = 0;
    if (!derive(name, &groups, &gn, &caps, &cn) || cn < 1) {
        printf("forge: no capability derived\n");
        return 0;
    }
    HANDLE self = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &self) &&
        !OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_IMPERSONATE, &self)) {
        printf("forge: own token refused (%lu)\n", GetLastError());
        return 0;
    }
    /* the container's own SID when it runs in one; else one of its own */
    BYTE buf[256];
    DWORD size = 0;
    PSID package = NULL;
    if (GetTokenInformation(self, TokenAppContainerSid, buf, sizeof buf, &size) &&
        ((TOKEN_APPCONTAINER_INFORMATION*)buf)->TokenAppContainer != NULL) {
        package = ((TOKEN_APPCONTAINER_INFORMATION*)buf)->TokenAppContainer;
    } else if (FAILED(container(L"kqvm-confine-forge-probe", &package))) {
        printf("forge: no container SID\n");
        return 0;
    }
    SID_AND_ATTRIBUTES cap = {caps[0], SE_GROUP_ENABLED};
    HANDLE token = NULL;
    LONG st = create(&token, self, TOKEN_ALL_ACCESS, NULL, package, 1, &cap, 0, NULL);
    if (st < 0) {
        printf("forge: token refused (0x%08lx)\n", (unsigned long)st);
        return 0;
    }
    if (!ImpersonateLoggedOnUser(token)) {
        printf("forge: impersonation refused (%lu)\n", GetLastError());
        return 0;
    }
    HANDLE h = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD err = GetLastError();
    RevertToSelf();
    if (h == INVALID_HANDLE_VALUE) {
        printf("forge: read refused (%lu)\n", err);
        return 0;
    }
    CloseHandle(h);
    printf("forge: read %ls\n", file);
    return 1;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        return 2;
    }
    const wchar_t* what = argv[1];
    if (wcscmp(what, L"read") == 0 && argc == 3) {
        HANDLE f = CreateFileW(argv[2], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        char c;
        DWORD got = 0;
        int ok = f != INVALID_HANDLE_VALUE && ReadFile(f, &c, 1, &got, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            CloseHandle(f);
        }
        return ok ? 0 : 1;
    }
    if (wcscmp(what, L"write") == 0 && argc == 3) {
        HANDLE f = CreateFileW(argv[2], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        DWORD put = 0;
        int ok = f != INVALID_HANDLE_VALUE && WriteFile(f, "x", 1, &put, NULL) && put == 1;
        if (f != INVALID_HANDLE_VALUE) {
            CloseHandle(f);
        }
        return ok ? 0 : 1;
    }
    if (wcscmp(what, L"spawn") == 0) {
        wchar_t cmd[] = L"cmd.exe /c exit 0";
        wchar_t sys[MAX_PATH], exe[MAX_PATH];
        if (GetSystemDirectoryW(sys, MAX_PATH) == 0 || swprintf(exe, MAX_PATH, L"%ls\\cmd.exe", sys) < 0) {
            return 2;
        }
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        ZeroMemory(&si, sizeof si);
        si.cb = sizeof si;
        if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            return 1;
        }
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        return code == 0 ? 0 : 1;
    }
    WSADATA wsa;
    if (wcscmp(what, L"connect") == 0 && argc == 3) {
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            return 1;
        }
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) {
            return 1;
        }
        struct sockaddr_in a;
        ZeroMemory(&a, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons((unsigned short)_wtoi(argv[2]));
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int ok = connect(s, (struct sockaddr*)&a, sizeof a) == 0;
        closesocket(s);
        return ok ? 0 : 1;
    }
    if (wcscmp(what, L"channel") == 0 && argc == 3) {
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            return 1;
        }
        SOCKET s = (SOCKET)_wcstoui64(argv[2], NULL, 10);
        return send(s, "hello", 5, 0) == 5 ? 0 : 1;
    }
    if (wcscmp(what, L"closed") == 0 && argc == 4) {
        /* Handle numbers belong to each process: this one may hold a handle of its own by
         * that number. Only the caller's file, by its final path, says it was passed on. */
        HANDLE h = (HANDLE)(ULONG_PTR)_wcstoui64(argv[2], NULL, 10);
        if (!handle_exists(h) || GetFileType(h) != FILE_TYPE_DISK) {
            return 0;
        }
        wchar_t name[MAX_PATH] = L"";
        DWORD n = GetFinalPathNameByHandleW(h, name, MAX_PATH, 0);
        if (n == 0 || n >= MAX_PATH || _wcsicmp(name, argv[3]) != 0) {
            return 0;
        }
        printf("handle %llu: %ls\n", (unsigned long long)(ULONG_PTR)h, name);
        return 1;
    }
    if (wcscmp(what, L"forge") == 0 && argc == 4) {
        return forge(argv[2], argv[3]);
    }
    if (wcscmp(what, L"alloc") == 0 && argc == 3) {
        /* megabytes, each page written: memory the system must give. Each block is kept and
         * summed, so that no compiler drops the malloc and the memset. */
        long mb = _wtol(argv[2]);
        volatile unsigned char sum = 0;
        for (long i = 0; i < mb; i++) {
            char* p = (char*)malloc(1 << 20);
            if (p == NULL) {
                return 1;
            }
            memset(p, 1, 1 << 20);
            sum = (unsigned char)(sum + (unsigned char)p[i % (1 << 20)]);
        }
        return sum == (unsigned char)mb ? 0 : 3;
    }
    if (wcscmp(what, L"sleep") == 0 && argc == 3) {
        Sleep((DWORD)_wtol(argv[2]));
        return 0;
    }
    return 2;
}
