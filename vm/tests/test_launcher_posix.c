/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The tool launcher of macOS and Linux (src/launcher/koloq_launcher_posix.c), run for
 * real: copied under a tool's name beside a fake VM (a shell script that prints the
 * arguments it receives and exits with $FAKE_VM_EXIT). Checks the contract it shares
 * with the Windows launcher -- arguments forwarded untouched, the heap default and its
 * environment override, the `--` after the program, the VM's exit code, the DAP form
 * (vm_args, no program), the error paths -- and what is POSIX's own: started through a
 * symbolic link, it still finds its files beside its target.
 *
 * KQVM_TEST_LAUNCHER is the launcher's path, given by the Makefile. */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char g_dir[1024];

static void path_in(char* out, size_t cap, const char* leaf) {
    snprintf(out, cap, "%s/%s", g_dir, leaf);
}

static void write_file(const char* leaf, const char* text, int executable) {
    char p[1200];
    path_in(p, sizeof(p), leaf);
    FILE* f = fopen(p, "wb");
    if (f == NULL) {
        printf("  FAIL: cannot write %s\n", p);
        failures++;
        return;
    }
    fputs(text, f);
    fclose(f);
    if (executable) {
        chmod(p, 0755);
    }
}

static void copy_file(const char* from, const char* leaf) {
    char to[1200];
    path_in(to, sizeof(to), leaf);
    FILE* in = fopen(from, "rb");
    FILE* out = fopen(to, "wb");
    if (in == NULL || out == NULL) {
        printf("  FAIL: cannot copy %s to %s\n", from, to);
        failures++;
        if (in) fclose(in);
        if (out) fclose(out);
        return;
    }
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        fwrite(buf, 1, n, out);
    }
    fclose(in);
    fclose(out);
    chmod(to, 0755);
}

/* Runs `path` with `args` (NULL-terminated, args[0] included); returns its exit code
 * and its stdout in `out`. */
static int run(const char* path, char* const args[], char* out, size_t cap) {
    int fd[2];
    if (pipe(fd) != 0) {
        return -1;
    }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(fd[1], 1);
        int null = open("/dev/null", O_WRONLY);   /* the error paths' messages, expected */
        if (null >= 0) {
            dup2(null, 2);
        }
        close(fd[0]);
        close(fd[1]);
        execv(path, args);
        _exit(127);
    }
    close(fd[1]);
    size_t len = 0;
    ssize_t got;
    while (len + 1 < cap && (got = read(fd[0], out + len, cap - 1 - len)) > 0) {
        len += (size_t)got;
    }
    out[len] = '\0';
    close(fd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int main(void) {
    const char* tmp = getenv("TMPDIR");
    snprintf(g_dir, sizeof(g_dir), "%s/kqvm_test_launcher_%ld", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp", (long)getpid());
    /* realpath: the launcher reports its directory with links resolved (/tmp on macOS). */
    mkdir(g_dir, 0755);
    char* real = realpath(g_dir, NULL);
    if (real != NULL) {
        snprintf(g_dir, sizeof(g_dir), "%s", real);
        free(real);
    }
    char sub[1200];
    path_in(sub, sizeof(sub), "kqx");
    mkdir(sub, 0755);
    path_in(sub, sizeof(sub), "links");
    mkdir(sub, 0755);

    copy_file(KQVM_TEST_LAUNCHER, "mytool");
    copy_file(KQVM_TEST_LAUNCHER, "my-dap");
    write_file("fakevm", "#!/bin/sh\ni=1\nfor a in \"$@\"; do printf 'argv[%d]=%s\\n' \"$i\" \"$a\"; i=$((i+1)); done\nexit ${FAKE_VM_EXIT:-0}\n", 1);
    write_file("mytool.launch", "# test\nvm=fakevm\nheap=512M\nkqx=kqx/mytool.kqx\n", 0);
    write_file("kqx/mytool.kqx", "not really a program", 0);
    write_file("my-dap.launch", "vm=fakevm\r\nvm_args=--dap-server\r\n", 0);

    char tool[1200], dap[1200], nxe[1200], link[1200];
    path_in(tool, sizeof(tool), "mytool");
    path_in(dap, sizeof(dap), "my-dap");
    path_in(nxe, sizeof(nxe), "kqx/mytool.kqx");
    path_in(link, sizeof(link), "links/othername");
    static char out[16384];
    static char want[16384];

    /* Arguments untouched -- spaces, a quote, an empty one -- after the heap, the program
     * and `--`; the VM's exit code comes back. */
    setenv("FAKE_VM_EXIT", "7", 1);
    char* a1[] = {"mytool", "a", "b c", "d\"e", "", NULL};
    int code = run(tool, a1, out, sizeof(out));
    snprintf(want, sizeof(want), "argv[1]=--heap-size\nargv[2]=512M\nargv[3]=%s\nargv[4]=--\nargv[5]=a\nargv[6]=b c\nargv[7]=d\"e\nargv[8]=\n", nxe);
    CHECK(code == 7, "exit code %d, expected 7", code);
    CHECK(strcmp(out, want) == 0, "arguments:\n%s\nexpected:\n%s", out, want);
    unsetenv("FAKE_VM_EXIT");

    /* KOLOQ_<NAME>_HEAP_SIZE overrides the default; no arguments at all. */
    setenv("KOLOQ_MYTOOL_HEAP_SIZE", "2G", 1);
    char* a2[] = {"mytool", NULL};
    code = run(tool, a2, out, sizeof(out));
    snprintf(want, sizeof(want), "argv[1]=--heap-size\nargv[2]=2G\nargv[3]=%s\nargv[4]=--\n", nxe);
    CHECK(code == 0 && strcmp(out, want) == 0, "heap override: %d\n%s", code, out);
    unsetenv("KOLOQ_MYTOOL_HEAP_SIZE");

    /* Through a symbolic link of another name: the files are found beside the target,
     * and the target's name chooses the .launch. */
    if (symlink(tool, link) == 0) {
        char* a3[] = {"othername", "x", NULL};
        code = run(link, a3, out, sizeof(out));
        snprintf(want, sizeof(want), "argv[1]=--heap-size\nargv[2]=512M\nargv[3]=%s\nargv[4]=--\nargv[5]=x\n", nxe);
        CHECK(code == 0 && strcmp(out, want) == 0, "through a link: %d\n%s", code, out);
        unlink(link);
    } else {
        CHECK(0, "cannot make the symbolic link %s", link);
    }

    /* The DAP form: vm_args, no program, no heap (CRLF configuration accepted). */
    char* a4[] = {"my-dap", "x", NULL};
    code = run(dap, a4, out, sizeof(out));
    CHECK(code == 0 && strcmp(out, "argv[1]=--dap-server\nargv[2]=x\n") == 0, "dap form: %d\n%s", code, out);

    /* A missing program fails loudly (1, nothing run). */
    unlink(nxe);
    code = run(tool, a1, out, sizeof(out));
    CHECK(code == 1 && out[0] == '\0', "missing program: %d\n%s", code, out);

    /* A missing VM, then a missing .launch. */
    char p[1200];
    path_in(p, sizeof(p), "fakevm");
    unlink(p);
    code = run(dap, a4, out, sizeof(out));
    CHECK(code == 1, "missing VM: %d", code);
    path_in(p, sizeof(p), "my-dap.launch");
    unlink(p);
    code = run(dap, a4, out, sizeof(out));
    CHECK(code == 1, "missing .launch: %d", code);

    const char* leaves[] = {"mytool", "my-dap", "mytool.launch", "kqx", "links"};
    for (size_t i = 0; i < sizeof(leaves) / sizeof(leaves[0]); i++) {
        path_in(p, sizeof(p), leaves[i]);
        if (remove(p) != 0) {
            rmdir(p);
        }
    }
    rmdir(g_dir);
    if (failures == 0) {
        printf("test_launcher_posix: all passed\n");
        return 0;
    }
    printf("test_launcher_posix: %d failure(s)\n", failures);
    return 1;
}
