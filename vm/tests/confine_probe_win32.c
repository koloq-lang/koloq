/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What test_confine_win32 starts confined in kqvm's place: one action, its exit status what
 * became of it -- 0 done, 1 refused, 2 a wrong use.
 *
 *     confine_probe read <file> | write <file> | spawn | connect <port> | channel <socket>
 *                 | closed <handle> <path> | alloc <megabytes> | sleep <milliseconds>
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
