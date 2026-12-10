/* fuzz_loader.c -- the fuzzing harness of the loader and the load-time verifier: no input file,
 * however malformed, may crash the loader or get past the verifier unchecked.
 *
 *   bin/fuzz_loader <seed-list> <out-dir> <iterations> <seed>
 *
 * <seed-list> names one `.kqx` or `.kqd` per line; with 0 iterations, each is loaded as it is
 * (a finding replayed). Each iteration takes a seed file, mutates
 * it (bits flipped, bytes and words overwritten with telling values, a chunk copied, the end
 * cut), writes it to <out-dir>/current.bin, then loads it -- an executable through
 * kqvm_load_kqx_bytes, a library through a fresh registry and kqvm_dynlib_load_bytes -- which
 * runs the verifier. Nothing is run: a mutated `calln` could call any native. The build is
 * ASan + UBSan (make bin/fuzz_loader): a memory error stops the run on its report, the input
 * left in current.bin. The run is reproducible: the same seed makes the same inputs.
 *
 * Without libFuzzer (Apple's clang has none): a mutation loop, not guided by coverage.
 */
/* setenv (POSIX): glibc declares it under -std=c99 only with a feature-test macro, which must
 * precede every system header (macOS declares it without). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>

#include "kqvm/loader.h"
#include "kqvm/program.h"
#include "kqvm/dynlib.h"
#include "kqvm/rtti.h"
#include "kqvm/verify.h"

static uint64_t g_rng;

/* One input that takes this long to load is a finding (a loop the file's counts drive): the run
 * stops with the input left in current.bin, as for a crash. */
#define FUZZ_INPUT_SECONDS 5u
static void on_alarm(int sig) {
    (void)sig;
    static const char msg[] = "fuzz_loader: one input took more than 5 s to load (see current.bin)\n";
    ssize_t written = write(2, msg, sizeof msg - 1);   /* gcc warns on a cast to void: warn_unused_result */
    (void)written;
    _exit(124);
}

static uint64_t next(void) {                    /* xorshift64* */
    g_rng ^= g_rng >> 12; g_rng ^= g_rng << 25; g_rng ^= g_rng >> 27;
    return g_rng * 2685821657736338717ull;
}
static size_t below(size_t n) { return n == 0 ? 0 : (size_t)(next() % n); }

typedef struct seed { uint8_t* data; size_t size; int is_kqd; } seed_t;

static uint8_t* read_all(const char* path, size_t* size) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* d = n > 0 ? (uint8_t*)malloc((size_t)n) : NULL;
    if (d != NULL && fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); d = NULL; }
    fclose(f);
    *size = d != NULL ? (size_t)n : 0;
    return d;
}

static const uint8_t interesting8[] = { 0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF, 0x10, 0x20, 0x40 };
static const uint32_t interesting32[] = { 0u, 1u, 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 0xFFFFu, 0x10000u, 0xFFu, 0x100u };

static size_t mutate(uint8_t* b, size_t n, size_t cap) {
    int rounds = 1 + (int)below(8);
    for (int r = 0; r < rounds && n > 0; r++) {
        switch (below(7)) {
            case 0: b[below(n)] ^= (uint8_t)(1u << below(8)); break;
            case 1: b[below(n)] = interesting8[below(sizeof interesting8)]; break;
            case 2: {                                   /* a word: an instruction, an index, a size */
                size_t at = below(n / 4) * 4;
                uint32_t v = below(2) ? interesting32[below(sizeof interesting32 / 4)] : (uint32_t)next();
                if (at + 4 <= n) memcpy(b + at, &v, 4);
                break;
            }
            case 3: {                                   /* a word's low byte: an opcode */
                size_t at = below(n / 4) * 4;
                if (at < n) b[at] = (uint8_t)next();
                break;
            }
            case 4: {                                   /* a chunk copied over another place */
                size_t len = 1 + below(64), from = below(n), to = below(n);
                if (from + len > n) len = n - from;
                if (to + len > n) len = n - to;
                memmove(b + to, b + from, len);
                break;
            }
            case 5: if (below(4) == 0) n = below(n) + 1; break;   /* the end cut */
            default: {                                  /* a chunk duplicated (grows) */
                size_t len = 1 + below(32), from = below(n);
                if (from + len > n) len = n - from;
                if (n + len <= cap) { memmove(b + from + len, b + from, n - from); n += len; }
                break;
            }
        }
    }
    return n;
}

static int g_diff;                              /* FUZZ_DIFF=1: the fast path against the full one */

static void load_kqx(const uint8_t* d, size_t n, unsigned long* ok) {
    kqvm_program_t prog;
    if (kqvm_load_kqx_bytes(&prog, d, n, 1u << 20, 1u << 20) == KQVM_LOAD_OK) {
        (*ok)++;
        if (g_diff) {
            /* loaded without the check (KQVM_NO_VERIFY): the verdicts of the fast path (print 0)
             * and of the full one (print 1, which counts the dead words) must agree */
            kqvm_verify_report_t a, b;
            memset(&a, 0, sizeof a); memset(&b, 0, sizeof b);
            uint64_t fast = kqvm_verify_module(&prog.prog, prog.import_count, (uint32_t)prog.rtti.global_count, "fast", &a, 0);
            uint64_t full = kqvm_verify_module(&prog.prog, prog.import_count, (uint32_t)prog.rtti.global_count, "full", &b, 1);
            if ((fast == 0) != (full == 0)) {
                fprintf(stderr, "fuzz_loader: the fast path says %llu, the full one %llu (see current.bin)\n",
                        (unsigned long long)fast, (unsigned long long)full);
                abort();
            }
        }
        kqvm_program_destroy(&prog);
    }
}

static void load_kqd(const uint8_t* d, size_t n, unsigned long* ok) {
    static uint8_t region[1u << 20];
    kqvm_rtti_table_t prtti;
    if (!kqvm_rtti_init(&prtti, 16)) return;
    kqvm_rtti_freeze(&prtti);
    kqvm_dynlib_registry_t reg;
    kqvm_dynlib_registry_init(&reg, region, 4096, sizeof region);
    kqvm_dynlib_registry_attach_program(&reg, &prtti);
    kqvm_dynlib_load_hook = kqvm_dynlib_load_program;
    kqvm_dynlib_t* lib = NULL;
    if (kqvm_dynlib_load_bytes(&reg, "fuzz", "/fuzz/fuzz.kqd", d, n, &lib) == KQVM_DYNLIB_OK) (*ok)++;
    kqvm_dynlib_registry_destroy(&reg);
    kqvm_rtti_destroy(&prtti);
}

int main(int argc, char** argv) {
    if (argc != 5) {
        fprintf(stderr, "usage: %s <seed-list> <out-dir> <iterations> <seed>\n", argv[0]);
        return 2;
    }
    unsigned long iterations = strtoul(argv[3], NULL, 10);
    g_rng = strtoull(argv[4], NULL, 10) * 0x9E3779B97F4A7C15ull + 1u;
    FILE* list = fopen(argv[1], "r");
    if (list == NULL) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    seed_t* seeds = NULL;
    size_t count = 0, widest = 0;
    char line[4096];
    while (fgets(line, sizeof line, list) != NULL) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '\0') continue;
        seed_t s;
        s.data = read_all(line, &s.size);
        if (s.data == NULL) continue;
        size_t len = strlen(line);
        s.is_kqd = len > 4 && strcmp(line + len - 4, ".kqd") == 0;
        seeds = (seed_t*)realloc(seeds, (count + 1) * sizeof *seeds);
        seeds[count++] = s;
        if (s.size > widest) widest = s.size;
    }
    fclose(list);
    if (count == 0) { fprintf(stderr, "no seed files\n"); return 2; }
    signal(SIGALRM, on_alarm);
    g_diff = getenv("FUZZ_DIFF") != NULL;
    if (g_diff) setenv("KQVM_NO_VERIFY", "1", 1);
    char current[4096];
    snprintf(current, sizeof current, "%s/current.bin", argv[2]);
    size_t cap = widest + 4096;
    uint8_t* buf = (uint8_t*)malloc(cap);
    unsigned long accepted = 0, kqd_runs = 0;
    if (iterations == 0) {                       /* replay: each seed loaded as it is (a finding kept) */
        for (size_t k = 0; k < count; k++) {
            if (seeds[k].is_kqd) { load_kqd(seeds[k].data, seeds[k].size, &accepted); kqd_runs++; }
            else load_kqx(seeds[k].data, seeds[k].size, &accepted);
        }
        printf("fuzz_loader: %lu files replayed (%lu libraries), %lu loaded, 0 memory error\n", (unsigned long)count, kqd_runs, accepted);
        free(buf);
        return 0;
    }
    for (unsigned long i = 0; i < iterations; i++) {
        const seed_t* s = &seeds[below(count)];
        memcpy(buf, s->data, s->size);
        size_t n = mutate(buf, s->size, cap);
        FILE* f = fopen(current, "wb");
        if (f != NULL) { fwrite(buf, 1, n, f); fclose(f); }
        alarm(FUZZ_INPUT_SECONDS);
        if (s->is_kqd) { load_kqd(buf, n, &accepted); kqd_runs++; }
        else load_kqx(buf, n, &accepted);
        alarm(0);
    }
    printf("fuzz_loader: %lu inputs (%lu libraries), %lu loaded, 0 memory error\n", iterations, kqd_runs, accepted);
    free(buf);
    return 0;
}
