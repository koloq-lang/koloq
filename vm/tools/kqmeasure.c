/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* kqmeasure: the measuring helper of the signing bench (vm/bench/signature/).
 * Not part of the VM.
 *
 *   kqmeasure -r <result> [-o <stdout>] [-e <stderr>] -- <command> [args...]
 *       runs the command, its standard output and error to the files given (else
 *       inherited), and writes one line to <result>:
 *           <wall_ns> <peak_rss_bytes> <status> <peak_private_bytes>
 *       status: the exit code, or 128 + the signal; peak_private_bytes is, on Windows, the
 *       largest private commit of any process the command started (a job holds them all:
 *       a tool runs through its launcher), 0 elsewhere. The peak RSS is
 *       the child's own (wait4's ru_maxrss on POSIX: bytes on macOS, kilobytes on Linux;
 *       PeakWorkingSetSize on Windows) -- a helper in C, so no interpreter's peak is
 *       mixed into the child's, as Python's was on Linux.
 *
 *   kqmeasure --sections <executable>
 *       prints "<code> <rodata> <file>": the bytes of code (__text; .text) and of read-only
 *       data (__const + __cstring; .rodata; .rdata) of a Mach-O 64, ELF 64 or PE32+ file,
 *       and its size on disk. The on-disk size is quantized to pages: compare code and
 *       rodata, not files.
 */
#if !defined(_WIN32)
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

static int usage(void) {
    fprintf(stderr, "usage: kqmeasure -r <result> [-o <stdout>] [-e <stderr>] -- <command> [args...]\n"
                    "       kqmeasure --sections <executable>\n");
    return 2;
}

/* ---- Sections ---------------------------------------------------------------------------- */

static unsigned char* read_file(const char* path, size_t* size) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    unsigned char* buf = malloc((size_t)n + 1);
    if (buf == NULL || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return buf;
}

static uint16_t rd16(const unsigned char* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const unsigned char* p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

/* Mach-O 64 (little-endian: arm64, x86_64): the sections of LC_SEGMENT_64 commands. */
static int macho_sections(const unsigned char* b, size_t n, uint64_t* code, uint64_t* ro) {
    if (n < 32) return 0;
    uint32_t ncmds = rd32(b + 16);
    size_t off = 32;
    for (uint32_t c = 0; c < ncmds && off + 8 <= n; c++) {
        uint32_t cmd = rd32(b + off), size = rd32(b + off + 4);
        if (size < 8 || off + size > n) return 0;
        if (cmd == 0x19 && size >= 72) {                 /* LC_SEGMENT_64 */
            uint32_t nsects = rd32(b + off + 64);
            size_t s = off + 72;
            for (uint32_t k = 0; k < nsects && s + 80 <= off + size; k++, s += 80) {
                char sect[17] = {0}, seg[17] = {0};
                memcpy(sect, b + s, 16);
                memcpy(seg, b + s + 16, 16);
                uint64_t sz = rd64(b + s + 40);
                if (strcmp(seg, "__TEXT") == 0 && strcmp(sect, "__text") == 0) *code += sz;
                if (strcmp(sect, "__const") == 0 || strcmp(sect, "__cstring") == 0) *ro += sz;
            }
        }
        off += size;
    }
    return 1;
}

/* ELF 64 little-endian: .text and .rodata by name. */
static int elf_sections(const unsigned char* b, size_t n, uint64_t* code, uint64_t* ro) {
    if (n < 64 || b[4] != 2 || b[5] != 1) return 0;
    uint64_t shoff = rd64(b + 40);
    uint16_t shentsize = rd16(b + 58), shnum = rd16(b + 60), shstrndx = rd16(b + 62);
    if (shoff == 0 || shentsize < 64 || shoff + (uint64_t)shnum * shentsize > n || shstrndx >= shnum) return 0;
    const unsigned char* strhdr = b + shoff + (uint64_t)shstrndx * shentsize;
    uint64_t stroff = rd64(strhdr + 24), strsize = rd64(strhdr + 32);
    if (stroff + strsize > n) return 0;
    for (uint16_t i = 0; i < shnum; i++) {
        const unsigned char* h = b + shoff + (uint64_t)i * shentsize;
        uint32_t name = rd32(h);
        if (name >= strsize) continue;
        const char* nm = (const char*)(b + stroff + name);
        uint64_t sz = rd64(h + 32);
        if (strcmp(nm, ".text") == 0) *code += sz;
        if (strcmp(nm, ".rodata") == 0) *ro += sz;
    }
    return 1;
}

/* PE32+: .text and .rdata (their virtual sizes: what the image holds). */
static int pe_sections(const unsigned char* b, size_t n, uint64_t* code, uint64_t* ro) {
    if (n < 0x40 || b[0] != 'M' || b[1] != 'Z') return 0;
    uint32_t pe = rd32(b + 0x3C);
    if ((uint64_t)pe + 24 > n || memcmp(b + pe, "PE\0\0", 4) != 0) return 0;
    uint16_t nsect = rd16(b + pe + 6), optsize = rd16(b + pe + 20);
    size_t s = pe + 24 + optsize;
    for (uint16_t i = 0; i < nsect && s + 40 <= n; i++, s += 40) {
        char nm[9] = {0};
        memcpy(nm, b + s, 8);
        uint32_t vsize = rd32(b + s + 8);
        if (strcmp(nm, ".text") == 0) *code += vsize;
        if (strcmp(nm, ".rdata") == 0) *ro += vsize;
    }
    return 1;
}

static int sections(const char* path) {
    size_t n = 0;
    unsigned char* b = read_file(path, &n);
    if (b == NULL) {
        fprintf(stderr, "kqmeasure: cannot read %s\n", path);
        return 1;
    }
    uint64_t code = 0, ro = 0;
    int ok = 0;
    if (n >= 4 && rd32(b) == 0xFEEDFACFu) ok = macho_sections(b, n, &code, &ro);
    else if (n >= 4 && memcmp(b, "\x7f" "ELF", 4) == 0) ok = elf_sections(b, n, &code, &ro);
    else if (n >= 2 && b[0] == 'M' && b[1] == 'Z') ok = pe_sections(b, n, &code, &ro);
    free(b);
    if (!ok) {
        fprintf(stderr, "kqmeasure: %s is not a Mach-O 64, ELF 64 or PE32+ file it can read\n", path);
        return 1;
    }
    printf("%llu %llu %llu\n", (unsigned long long)code, (unsigned long long)ro, (unsigned long long)n);
    return 0;
}

/* ---- Running ----------------------------------------------------------------------------- */

#if defined(_WIN32)
/* The command line of argv, quoted as CommandLineToArgvW reads it back. */
static char* command_line(char** argv) {
    size_t cap = 1;
    for (char** a = argv; *a != NULL; a++) cap += strlen(*a) * 2 + 3;
    char* out = malloc(cap);
    if (out == NULL) return NULL;
    char* p = out;
    for (char** a = argv; *a != NULL; a++) {
        if (a != argv) *p++ = ' ';
        *p++ = '"';
        size_t backslashes = 0;
        for (const char* c = *a; *c != '\0'; c++) {
            if (*c == '\\') {
                backslashes++;
                *p++ = '\\';
                continue;
            }
            if (*c == '"') {
                for (size_t k = 0; k < backslashes + 1; k++) *p++ = '\\';
            }
            backslashes = 0;
            *p++ = *c;
        }
        for (size_t k = 0; k < backslashes; k++) *p++ = '\\';
        *p++ = '"';
    }
    *p = '\0';
    return out;
}

static HANDLE open_out(const char* path) {
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    return CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

static int run(char** argv, const char* out, const char* err, uint64_t* wall_ns, uint64_t* rss, int* status, uint64_t* priv) {
    char* cmd = command_line(argv);
    if (cmd == NULL) return 0;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = out != NULL ? open_out(out) : GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = err != NULL ? open_out(err) : GetStdHandle(STD_ERROR_HANDLE);
    /* A job holds the child and all it starts: a tool runs through its launcher, which starts
     * kqvm.exe -- the job's peak per-process commit is kqvm's, where the launcher's own working
     * set would say nothing. */
    HANDLE job = CreateJobObjectA(NULL, NULL);
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi);
    free(cmd);
    if (!ok) {
        fprintf(stderr, "kqmeasure: cannot start %s (error %lu)\n", argv[0], GetLastError());
        if (job != NULL) CloseHandle(job);
        return 0;
    }
    if (job != NULL && !AssignProcessToJobObject(job, pi.hProcess)) {
        CloseHandle(job);   /* inside a job that forbids nesting: the child's own counters only */
        job = NULL;
    }
    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    QueryPerformanceCounter(&t1);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    PROCESS_MEMORY_COUNTERS pmc;
    memset(&pmc, 0, sizeof pmc);
    K32GetProcessMemoryInfo(pi.hProcess, &pmc, sizeof pmc);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (out != NULL) CloseHandle(si.hStdOutput);
    if (err != NULL) CloseHandle(si.hStdError);
    *wall_ns = (uint64_t)((double)(t1.QuadPart - t0.QuadPart) * 1e9 / (double)f.QuadPart);
    *rss = (uint64_t)pmc.PeakWorkingSetSize;
    *priv = (uint64_t)pmc.PeakPagefileUsage;
    if (job != NULL) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
        memset(&info, 0, sizeof info);
        if (QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof info, NULL) &&
            (uint64_t)info.PeakProcessMemoryUsed > *priv) {
            *priv = (uint64_t)info.PeakProcessMemoryUsed;   /* the largest process of the tree */
        }
        CloseHandle(job);
    }
    *status = (int)code;
    return 1;
}
#else
static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static int run(char** argv, const char* out, const char* err, uint64_t* wall_ns, uint64_t* rss, int* status, uint64_t* priv) {
    uint64_t t0 = now_ns();
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        if (out != NULL) {
            int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0 || dup2(fd, 1) < 0) _exit(127);
            close(fd);
        }
        if (err != NULL) {
            int fd = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0 || dup2(fd, 2) < 0) _exit(127);
            close(fd);
        }
        execvp(argv[0], argv);
        fprintf(stderr, "kqmeasure: cannot start %s\n", argv[0]);
        _exit(127);
    }
    int st = 0;
    struct rusage ru;
    memset(&ru, 0, sizeof ru);
    if (wait4(pid, &st, 0, &ru) < 0) return 0;
    *wall_ns = now_ns() - t0;
#if defined(__APPLE__)
    *rss = (uint64_t)ru.ru_maxrss;                  /* bytes */
#else
    *rss = (uint64_t)ru.ru_maxrss * 1024u;          /* kilobytes */
#endif
    *priv = 0;
    *status = WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : 255;
    return 1;
}
#endif

int main(int argc, char** argv) {
    if (argc == 3 && strcmp(argv[1], "--sections") == 0) return sections(argv[2]);
    const char *result = NULL, *out = NULL, *err = NULL;
    int i = 1;
    for (; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        }
        if (i + 1 >= argc) return usage();
        if (strcmp(argv[i], "-r") == 0) result = argv[++i];
        else if (strcmp(argv[i], "-o") == 0) out = argv[++i];
        else if (strcmp(argv[i], "-e") == 0) err = argv[++i];
        else return usage();
    }
    if (result == NULL || i >= argc) return usage();
    uint64_t wall = 0, rss = 0, priv = 0;
    int status = 0;
    if (!run(argv + i, out, err, &wall, &rss, &status, &priv)) return 1;
    FILE* f = fopen(result, "w");
    if (f == NULL) {
        fprintf(stderr, "kqmeasure: cannot write %s\n", result);
        return 1;
    }
    fprintf(f, "%llu %llu %d %llu\n", (unsigned long long)wall, (unsigned long long)rss, status, (unsigned long long)priv);
    fclose(f);
    return 0;
}
