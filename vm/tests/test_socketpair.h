/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* test_socketpair.h -- two connected local stream sockets for a test, through the PAL, so that the
 * same test runs on POSIX and on Windows: socketpair(AF_UNIX) on POSIX; on Windows, which has no
 * socketpair, a Unix socket listening at a path of its own in the temporary directory, connected,
 * accepted, then its path removed. pal_net_init() comes first. 1 made, 0 otherwise. */
#ifndef KQVM_TEST_SOCKETPAIR_H
#define KQVM_TEST_SOCKETPAIR_H

#include <stdio.h>

#include "kqvm/pal.h"

#ifdef _WIN32
#include <stdlib.h>
#include <windows.h>

static int test_socketpair(pal_socket_t sv[2]) {
    static unsigned long seq = 0;
    char dir[MAX_PATH];
    DWORD n = GetTempPathA(sizeof dir, dir);
    if (n == 0 || n >= sizeof dir) return 0;
    char path[MAX_PATH + 64];
    snprintf(path, sizeof path, "%skqvm-pair-%lu-%lu.sock", dir, (unsigned long)GetCurrentProcessId(),
             (unsigned long)InterlockedIncrement((volatile LONG*)&seq));
    DeleteFileA(path);
    int ok = 0;
    pal_socket_t l = pal_socket_open(PAL_NET_UNIX, PAL_NET_STREAM);
    pal_socket_t c = PAL_SOCKET_INVALID, a = PAL_SOCKET_INVALID;
    if (l != PAL_SOCKET_INVALID && pal_socket_bind(l, PAL_NET_UNIX, path, 0) && pal_socket_listen(l, 1)) {
        c = pal_socket_open(PAL_NET_UNIX, PAL_NET_STREAM);
        if (c != PAL_SOCKET_INVALID && pal_socket_connect(c, PAL_NET_UNIX, path, 0)) {
            a = pal_socket_accept(l);
            ok = a != PAL_SOCKET_INVALID;
        }
    }
    if (l != PAL_SOCKET_INVALID) pal_socket_close(l);
    DeleteFileA(path);
    if (!ok) {
        if (c != PAL_SOCKET_INVALID) pal_socket_close(c);
        return 0;
    }
    sv[0] = c;
    sv[1] = a;
    return 1;
}
#else
#include <sys/socket.h>

static int test_socketpair(pal_socket_t sv[2]) {
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return 0;
    sv[0] = fds[0];
    sv[1] = fds[1];
    return 1;
}
#endif

#endif
