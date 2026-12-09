/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What test_confine_posix starts confined in kqvm's place: one action, its exit status what
 * became of it -- 0 done, 1 refused, 2 a wrong use.
 *
 *     confine_probe read <file> | write <file> | fork | spawn | connect <port> | channel <fd>
 *                 | closed <fd> | alloc <megabytes>
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

int main(int argc, char** argv) {
    if (argc < 2) {
        return 2;
    }
    const char* what = argv[1];
    if (strcmp(what, "read") == 0 && argc == 3) {
        int fd = open(argv[2], O_RDONLY);
        char c;
        return fd >= 0 && read(fd, &c, 1) >= 0 ? 0 : 1;
    }
    if (strcmp(what, "write") == 0 && argc == 3) {
        int fd = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0644);
        return fd >= 0 && write(fd, "x", 1) == 1 ? 0 : 1;
    }
    if (strcmp(what, "fork") == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            _exit(0);
        }
        if (pid < 0) {
            return 1;
        }
        int status = 0;
        waitpid(pid, &status, 0);
        return 0;
    }
    if (strcmp(what, "spawn") == 0) {
        pid_t pid;
        char* args[] = {(char*)"/bin/echo", (char*)"spawned", NULL};
        if (posix_spawn(&pid, "/bin/echo", NULL, NULL, args, environ) != 0) {
            return 1;
        }
        int status = 0;
        waitpid(pid, &status, 0);
        return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : 1;
    }
    if (strcmp(what, "connect") == 0 && argc == 3) {
        int s = socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0) {
            return 1;
        }
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons((unsigned short)atoi(argv[2]));
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        return connect(s, (struct sockaddr*)&a, sizeof a) == 0 ? 0 : 1;
    }
    if (strcmp(what, "channel") == 0 && argc == 3) {
        int fd = atoi(argv[2]);
        return write(fd, "hello", 5) == 5 ? 0 : 1;
    }
    if (strcmp(what, "alloc") == 0 && argc == 3) {
        /* megabytes, each page written: memory the system must give */
        long mb = atol(argv[2]);
        /* Each block is kept and summed: a compiler that sees the memory never read drops the
         * malloc and the memset (clang -O2 does), and the probe would allocate nothing. */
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
    if (strcmp(what, "closed") == 0 && argc == 3) {
        return fcntl(atoi(argv[2]), F_GETFD) < 0 ? 0 : 1;
    }
    return 2;
}
