/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* kqvm-confine (src/launcher/kqvm_confine_posix.c), run for real. In kqvm's place it starts
 * confine_probe, which tries one thing and says what became of it:
 *   - refused: reading outside --read, writing outside --temp (and in --read), a child process
 *     (fork, spawn), a network connection, a descriptor the caller did not give;
 *   - allowed: reading in --read, writing in --temp, speaking on the --channel socket;
 *   - each refusal code: KQVM-E401 to KQVM-E405, status 125, nothing started;
 *   - --check;
 *   - the real kqvm starts confined: its libraries are opened.
 * On Linux, --memory too, when the account has a delegated control group (a refusal, KQVM-E402,
 * otherwise). On a system kqvm-confine cannot confine -- a Linux kernel without Landlock, a system
 * not done yet -- only the refusal KQVM-E401 is checked.
 *
 * KQVM_TEST_CONFINE, KQVM_TEST_PROBE and KQVM_TEST_KQVM are paths the Makefile gives. */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define REFUSED 125
#define CHANNEL_FD 5
#define EXTRA_FD 6

static char g_dir[1024];
static long g_hard_files = 0; /* > 0: the hard limit of descriptors the caller sets first */
static long g_last_pid = 0;       /* the last kqvm-confine started */

/* Runs kqvm-confine with `args` (NULL-terminated, without argv[0]); its exit status, its stdout in
 * `out`, its stderr in `err`. `channel`, when >= 0, is given to it as CHANNEL_FD, and an open file
 * as EXTRA_FD, which it must not pass on. */
static int confine(const char* const* args, int channel, char* out, size_t cap, char* err, size_t err_cap) {
    const char* argv[64];
    int n = 0;
    argv[n++] = "kqvm-confine";
    for (; args[n - 1] != NULL && n < 63; n++) {
        argv[n] = args[n - 1];
    }
    argv[n] = NULL;
    int o[2], e[2];
    if (pipe(o) != 0 || pipe(e) != 0) {
        return -1;
    }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(o[1], 1);
        dup2(e[1], 2);
        close(o[0]);
        close(o[1]);
        close(e[0]);
        close(e[1]);
        if (channel >= 0) {
            dup2(channel, CHANNEL_FD);
        }
        if (g_hard_files > 0) {
            struct rlimit rl = {(rlim_t)g_hard_files, (rlim_t)g_hard_files};
            setrlimit(RLIMIT_NOFILE, &rl);
        }
        int extra = open("/dev/null", O_RDONLY);
        if (extra >= 0 && extra != EXTRA_FD) {
            dup2(extra, EXTRA_FD);
        }
        execv(KQVM_TEST_CONFINE, (char* const*)argv);
        _exit(127);
    }
    close(o[1]);
    close(e[1]);
    size_t len = 0, elen = 0;
    ssize_t got;
    while (len + 1 < cap && (got = read(o[0], out + len, cap - 1 - len)) > 0) {
        len += (size_t)got;
    }
    out[len] = '\0';
    while (elen + 1 < err_cap && (got = read(e[0], err + elen, err_cap - 1 - elen)) > 0) {
        elen += (size_t)got;
    }
    err[elen] = '\0';
    close(o[0]);
    close(e[0]);
    g_last_pid = pid;
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

#if defined(__linux__)
/* The control group kqvm-confine made for the process `pid`, beside this process's own, removed:
 * kqvm has ended. */
static void remove_control_group(long pid) {
    FILE* f = fopen("/proc/self/cgroup", "r");
    char line[1024], own[1024] = "";
    while (f != NULL && fgets(line, sizeof line, f) != NULL) {
        if (strncmp(line, "0::", 3) == 0) {
            snprintf(own, sizeof own, "%s", line + 3);
            own[strcspn(own, "\n")] = '\0';
        }
    }
    if (f != NULL) {
        fclose(f);
    }
    char* slash = strrchr(own, '/');
    if (slash == NULL) {
        return;
    }
    *slash = '\0';
    char group[1200];
    snprintf(group, sizeof group, "/sys/fs/cgroup%s/kqvm-confine-%ld", own, pid);
    rmdir(group);
}
#endif

static char g_out[16384], g_err[4096];

static int confine0(const char* const* args) {
    return confine(args, -1, g_out, sizeof g_out, g_err, sizeof g_err);
}

static void path_in(char* out, size_t cap, const char* leaf) {
    snprintf(out, cap, "%s/%s", g_dir, leaf);
}

static void write_text(const char* path, const char* text, int executable) {
    FILE* f = fopen(path, "wb");
    if (f == NULL) {
        printf("  FAIL: cannot write %s\n", path);
        failures++;
        return;
    }
    fputs(text, f);
    fclose(f);
    if (executable) {
        chmod(path, 0755);
    }
}

/* A refusal: status 125, its code on stderr, nothing started. */
static void expect_refusal(const char* const* args, const char* code, const char* what) {
    int st = confine0(args);
    CHECK(st == REFUSED, "%s: status %d, expected %d (stderr: %s)", what, st, REFUSED, g_err);
    CHECK(strstr(g_err, code) != NULL, "%s: stderr has no %s: %s", what, code, g_err);
    CHECK(g_out[0] == '\0', "%s: something ran: %s", what, g_out);
}

int main(void) {
    const char* tmp = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/kqvm_test_confine_%ld", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp", (long)getpid());
    mkdir(g_dir, 0755);
    char* real = realpath(g_dir, NULL);
    if (real != NULL) {
        snprintf(g_dir, sizeof g_dir, "%s", real);
        free(real);
    }
    char ro[1200], tmpd[1200], outside[1200], in_ro[1200], in_tmp[1200], in_ro_new[1200], out_new[1200], script[1200];
    path_in(ro, sizeof ro, "ro");
    path_in(tmpd, sizeof tmpd, "tmp");
    path_in(outside, sizeof outside, "outside.txt");
    path_in(script, sizeof script, "script-vm");
    mkdir(ro, 0755);
    mkdir(tmpd, 0755);
    snprintf(in_ro, sizeof in_ro, "%s/data.txt", ro);
    snprintf(in_tmp, sizeof in_tmp, "%s/new.txt", tmpd);
    snprintf(in_ro_new, sizeof in_ro_new, "%s/new.txt", ro);
    path_in(out_new, sizeof out_new, "new-outside.txt");
    write_text(in_ro, "data\n", 0);
    write_text(outside, "secret\n", 0);
    write_text(script, "#!/bin/sh\necho started\n", 1);

#if defined(__linux__)
    /* without Landlock, every launch is refused, and that is all there is to check */
    {
        const char* a[] = {"--check", NULL};
        (void)confine0(a);
        if (strstr(g_out, "NOT available") != NULL) {
            const char* r[] = {"--", KQVM_TEST_PROBE, "fork", NULL};
            expect_refusal(r, "KQVM-E401", "no Landlock on this kernel");
            printf("test_confine_posix: no Landlock here: only its refusal was checked\n");
            goto done;
        }
    }
#endif
#if defined(__APPLE__) || defined(__linux__)
#define CONFINED(...) {"--read", ro, "--temp", tmpd, "--", KQVM_TEST_PROBE, __VA_ARGS__, NULL}
    /* allowed */
    {
        const char* a[] = CONFINED("read", in_ro);
        CHECK(confine0(a) == 0, "reading in --read was refused: %s", g_err);
    }
    {
        const char* a[] = CONFINED("write", in_tmp);
        CHECK(confine0(a) == 0, "writing in --temp was refused: %s", g_err);
    }
    {
        int sv[2];
        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
        const char* a[] = {"--read", ro, "--channel", "5", "--", KQVM_TEST_PROBE, "channel", "5", NULL};
        int st = confine(a, sv[1], g_out, sizeof g_out, g_err, sizeof g_err);
        close(sv[1]);
        char got[16] = "";
        ssize_t n = read(sv[0], got, sizeof got - 1);
        if (n > 0) {
            got[n] = '\0';
        }
        close(sv[0]);
        CHECK(st == 0 && strcmp(got, "hello") == 0, "the --channel socket: status %d, read `%s` (%s)", st, got, g_err);
    }
    /* refused */
    {
        const char* a[] = CONFINED("read", outside);
        CHECK(confine0(a) == 1, "reading outside --read was allowed");
    }
    {
        const char* a[] = CONFINED("read", "/etc/hosts");
        CHECK(confine0(a) == 1, "reading /etc/hosts was allowed");
    }
    {
        const char* a[] = CONFINED("write", out_new);
        CHECK(confine0(a) == 1, "writing outside --temp was allowed");
    }
    {
        const char* a[] = CONFINED("write", in_ro_new);
        CHECK(confine0(a) == 1, "writing in --read was allowed");
    }
    {
        const char* a[] = CONFINED("fork");
        CHECK(confine0(a) == 1, "a fork was allowed");
    }
    {
        const char* a[] = CONFINED("spawn");
        CHECK(confine0(a) == 1, "a child process was started: %s", g_out);
    }
    {
        int l = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof addr);
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t alen = sizeof addr;
        int ok = l >= 0 && bind(l, (struct sockaddr*)&addr, sizeof addr) == 0 && listen(l, 4) == 0 &&
                 getsockname(l, (struct sockaddr*)&addr, &alen) == 0;
        CHECK(ok, "a listener for the network case");
        char port[16];
        snprintf(port, sizeof port, "%d", ntohs(addr.sin_port));
        const char* a[] = CONFINED("connect", port);
        CHECK(confine0(a) == 1, "a network connection was allowed");
        /* the same connection, unconfined, is made: the refusal is the confinement's */
        pid_t pid = fork();
        if (pid == 0) {
            execl(KQVM_TEST_PROBE, KQVM_TEST_PROBE, "connect", port, (char*)NULL);
            _exit(127);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "unconfined, the connection fails too");
        close(l);
    }
    {
        const char* a[] = CONFINED("closed", "6");
        CHECK(confine0(a) == 0, "a descriptor the caller did not give was passed on");
    }
    /* the refusals, one per code */
#if defined(__APPLE__)
    {
        const char* a[] = {"--memory", "1G", "--", KQVM_TEST_PROBE, "fork", NULL};
        expect_refusal(a, "KQVM-E401", "--memory on macOS");
    }
    {
        const char* a[] = {"--cpu", "1", "--", KQVM_TEST_PROBE, "fork", NULL};
        expect_refusal(a, "KQVM-E401", "--cpu on macOS");
    }
#else
    /* --memory: a control group, when this account has one delegated; the probe that goes past it
     * is stopped by the system */
    {
        const char* a[] = {"--memory", "32M", "--", KQVM_TEST_PROBE, "alloc", "256", NULL};
        int st = confine0(a);
        if (st == REFUSED && strstr(g_err, "KQVM-E402") != NULL) {
            printf("  (--memory: no delegated control group here, refused as it must be: %s)\n", g_err);
        } else {
            CHECK(st != 0, "--memory 32M: 256 MB were allocated");
            remove_control_group(g_last_pid);
        }
    }
#endif
    {
        /* above the hard limit the caller set: only the administrator may raise it */
        g_hard_files = 64;
        const char* a[] = {"--files", "1000", "--", KQVM_TEST_PROBE, "fork", NULL};
        expect_refusal(a, "KQVM-E402", "--files above the hard limit");
        g_hard_files = 0;
    }
    {
        /* a VM that is a script: its interpreter is no exec the confinement allows */
        const char* a[] = {"--", script, NULL};
        expect_refusal(a, "KQVM-E403", "an exec the confinement refuses");
    }
    if (getuid() != 0) {
        const char* a[] = {"--user", "nobody", "--", KQVM_TEST_PROBE, "fork", NULL};
        expect_refusal(a, "KQVM-E404", "--user without the administrator's rights");
    }
    {
        const char* a[] = {"--read", ro, KQVM_TEST_PROBE, "fork", NULL};
        expect_refusal(a, "KQVM-E405", "no `--`");
    }
    {
        const char* a[] = {"--read", outside, "--", KQVM_TEST_PROBE, "fork", NULL};
        expect_refusal(a, "KQVM-E405", "--read of a file");
    }
    {
        const char* a[] = {"--frobnicate", "1", "--", KQVM_TEST_PROBE, "fork", NULL};
        expect_refusal(a, "KQVM-E405", "an unknown option");
    }
    {
        const char* a[] = {"--mem", "1", "--", KQVM_TEST_PROBE, "fork", NULL};
        expect_refusal(a, "unknown option --mem: did you mean --memory?", "the beginning of an option");
    }
    {
        const char* a[] = {"--channel", "6", "--", KQVM_TEST_PROBE, "fork", NULL};
        expect_refusal(a, "KQVM-E405", "--channel of a file");
    }
    {
        const char* a[] = {"--", "confine_probe", "fork", NULL};
        expect_refusal(a, "KQVM-E405", "kqvm looked up on PATH");
    }
    /* --check: what it applies, and the defaults it computed for this kqvm; nothing started */
    {
        const char* a[] = {"--check", "--", KQVM_TEST_KQVM, NULL};
        int st = confine0(a);
        CHECK(st == 0, "--check: status %d", st);
        CHECK(strstr(g_out, "--memory") != NULL && strstr(g_out, "/usr/lib") != NULL,
              "--check does not say what it applies: %s", g_out);
        CHECK(strstr(g_out, "exec") != NULL && strstr(g_out, KQVM_TEST_KQVM) != NULL, "--check does not name kqvm: %s", g_out);
    }
    /* the real kqvm, confined: its libraries load */
    {
        const char* a[] = {"--temp", tmpd, "--", KQVM_TEST_KQVM, "--version", NULL};
        int st = confine0(a);
        CHECK(st == 0 && strncmp(g_out, "kqvm ", 4) == 0, "the confined kqvm: status %d, `%s` (%s)", st, g_out, g_err);
    }
#else
    {
        const char* a[] = {"--", KQVM_TEST_PROBE, "fork", NULL};
        expect_refusal(a, "KQVM-E401", "no confinement on this system");
    }
#endif
#if defined(__linux__)
done:
#endif

    remove(in_ro);
    remove(in_tmp);
    remove(in_ro_new);
    remove(out_new);
    remove(outside);
    remove(script);
    rmdir(ro);
    rmdir(tmpd);
    rmdir(g_dir);
    if (failures == 0) {
        printf("test_confine_posix: all passed\n");
        return 0;
    }
    printf("test_confine_posix: %d failure(s)\n", failures);
    return 1;
}
