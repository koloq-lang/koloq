#include <assert.h>
#include <stddef.h>
#include <string.h>

#include "kqvm/pal.h"

#ifndef _WIN32
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#endif

static volatile int g_thread_ran = 0;

static void thread_entry(void* arg) {
    int* flag = (int*)arg;
    *flag = 1;
}

typedef struct {
    pal_mutex_t* mutex;
    pal_cond_t* cond;
    int ready;
} signal_ctx_t;

static void signal_after_delay(void* arg) {
    signal_ctx_t* ctx = (signal_ctx_t*)arg;
    pal_sleep_ms(20);
    pal_mutex_lock(ctx->mutex);
    ctx->ready = 1;
    pal_cond_signal(ctx->cond);
    pal_mutex_unlock(ctx->mutex);
}

static void count_test_name(const char* name, size_t len, void* ctx) {
    static const char want[] = "KQVM_PAL_TEST_VAR";
    if (len == sizeof(want) - 1 && memcmp(name, want, len) == 0) {
        ++*(int*)ctx;
    }
}

static void check_join(const char* dir, const char* rel, const char* want) {
    char out[256];
    assert(pal_path_join(dir, rel, out, sizeof(out)));
    assert(strcmp(out, want) == 0);
}

/* pal_path_join against os.path.join's own answers on each platform. */
static void test_path_join(void) {
#ifdef _WIN32
    check_join("C:\\work", "a.kqx", "C:\\work\\a.kqx");
    check_join("C:\\work\\", "a.kqx", "C:\\work\\a.kqx");
    check_join("C:\\work", "D:\\x\\a.kqx", "D:\\x\\a.kqx");
    check_join("C:\\work", "/x/a.kqx", "C:/x/a.kqx");         /* rooted: keeps the drive */
    check_join("\\\\srv\\share\\dir", "\\x", "\\\\srv\\share\\x");
    check_join("C:", "a", "C:a");
#else
    check_join("/work", "a.kqx", "/work/a.kqx");
    check_join("/work", "/x/a.kqx", "/x/a.kqx");
#endif
    char tiny[4];
    assert(!pal_path_join("dir", "name", tiny, sizeof(tiny)));
}

/* A library installed under its versioned soname only (libm.so.6) opens by
 * its logical name on Linux -- under musl, from the libc that holds it;
 * elsewhere the patterns cover it. */
static void test_dynlib_open_installed(void) {
#if defined(__linux__)
    pal_dynlib_t m = pal_dynlib_open_installed("m");
    assert(m != NULL);
    assert(pal_dynlib_symbol(m, "cos") != NULL);
    pal_dynlib_close(m);
#else
    assert(pal_dynlib_open_installed("m") == NULL);
#endif
    assert(pal_dynlib_open_installed("kqvm_no_such_library") == NULL);
    assert(pal_dynlib_open_installed("") == NULL);
}

/* pal_fopen_read_write: a missing file created, an existing one kept, read and written. */
static void test_fopen_read_write(void) {
    char dir[512];
    char tmp[512];
    char path[600];
    assert(pal_fs_default_temp_dir(tmp, sizeof(tmp)));
    assert(pal_fs_mkdtemp(tmp, "kqvm_pal_rw_", "", dir, sizeof(dir)));
    assert(pal_path_join(dir, "data", path, sizeof(path)));
    FILE* f = pal_fopen_read_write(path);              /* missing: created */
    assert(f != NULL);
    assert(fwrite("hello", 1, 5, f) == 5);
    fclose(f);
    f = pal_fopen_read_write(path);                    /* existing: not truncated */
    assert(f != NULL);
    char got[8] = {0};
    assert(fread(got, 1, 5, f) == 5 && memcmp(got, "hello", 5) == 0);
    assert(fseek(f, 0, SEEK_SET) == 0);
    assert(fwrite("J", 1, 1, f) == 1);
    fclose(f);
    f = pal_fopen(path, "rb");
    memset(got, 0, sizeof(got));
    assert(f != NULL && fread(got, 1, 8, f) == 5 && memcmp(got, "Jello", 5) == 0);
    fclose(f);
    assert(pal_fs_remove(path));
    assert(pal_fs_rmdir(dir, 0));
    assert(pal_path_join(dir, "data", path, sizeof(path)));
    assert(pal_fopen_read_write(path) == NULL);        /* its directory is gone */
}

#ifdef _WIN32
#include <windows.h>

typedef struct {
    HANDLE file;
    DWORD hold_ms;
} holder_t;

static void release_after(void* arg) {
    holder_t* h = (holder_t*)arg;
    Sleep(h->hold_ms);
    CloseHandle(h->file);
}

/* `path` opened without FILE_SHARE_DELETE, as an antivirus scanning it does: no rename meanwhile. */
static HANDLE hold(const char* path) {
    wchar_t w[600];
    MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 600);
    HANDLE f = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    assert(f != INVALID_HANDLE_VALUE);
    return f;
}

/* pal_fs_rename under Windows: a file held for a moment is renamed once released; one held
 * throughout fails after the bound, with the system's error; an existing file is replaced,
 * as rename(2) does, and an existing directory is not. */
static void test_rename_retry(void) {
    char tmp[512], dir[512], a[600], b[600], c[600];
    assert(pal_fs_default_temp_dir(tmp, sizeof(tmp)));
    assert(pal_fs_mkdtemp(tmp, "kqvm_pal_mv_", "", dir, sizeof(dir)));
    assert(pal_path_join(dir, "a", a, sizeof(a)) && pal_path_join(dir, "b", b, sizeof(b)) && pal_path_join(dir, "c", c, sizeof(c)));
    FILE* f = pal_fopen(a, "wb");
    assert(f != NULL);
    fclose(f);
    f = pal_fopen(c, "wb");
    assert(f != NULL);
    fclose(f);

    holder_t h = {hold(a), 200};
    pal_thread_t* t = pal_thread_create(release_after, &h);
    uint64_t t0 = pal_time_monotonic_ns();
    assert(pal_fs_rename(a, b));                              /* held 200 ms: renamed after */
    assert(pal_time_monotonic_ns() - t0 >= 100000000ULL);
    pal_thread_join(t);

    HANDLE held = hold(b);
    t0 = pal_time_monotonic_ns();
    assert(!pal_fs_rename(b, a));                             /* held throughout: given up */
    DWORD err = GetLastError();
    uint64_t took = pal_time_monotonic_ns() - t0;
    assert(err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION);
    assert(took >= 2500000000ULL && took < 6000000000ULL);
    CloseHandle(held);

    t0 = pal_time_monotonic_ns();
    assert(pal_fs_rename(b, c));                              /* an existing file: replaced */
    assert(pal_time_monotonic_ns() - t0 < 500000000ULL);
    assert(pal_fopen(b, "rb") == NULL);

    char sub[600];
    assert(pal_path_join(dir, "sub", sub, sizeof(sub)) && pal_fs_mkdir(sub, 0));
    assert(!pal_fs_rename(c, sub));                           /* an existing directory: kept */
    f = pal_fopen(c, "rb");
    assert(f != NULL);
    fclose(f);

    assert(pal_fs_rmdir(dir, 1));
}

int pal_win32_term_events(DWORD pid, HANDLE* term_ev, HANDLE* ready_ev);

/* The SIGTERM events a parent makes for a child (pal_process_spawn): refused when another
 * process made either name first, as a squatter waiting for that pid would. The pid is
 * one no process has (pids are below 2^26). */
static void test_term_events_squatted(void) {
    const DWORD pid = 0xFFFFFFF0u;
    wchar_t name[64];
    HANDLE t = NULL, r = NULL;

    assert(pal_win32_term_events(pid, &t, &r) && t != NULL && r != NULL);
    HANDLE t2 = NULL, r2 = NULL;
    assert(!pal_win32_term_events(pid, &t2, &r2));            /* they exist: ours, held */
    assert(GetLastError() == ERROR_ALREADY_EXISTS && t2 == NULL && r2 == NULL);
    CloseHandle(t);
    CloseHandle(r);

    swprintf(name, 64, L"Local\\kqvm-term-%lu", (unsigned long)pid);
    HANDLE squat = CreateEventW(NULL, FALSE, FALSE, name);
    assert(squat != NULL);
    assert(!pal_win32_term_events(pid, &t, &r));              /* the stop event squatted */
    assert(GetLastError() == ERROR_ALREADY_EXISTS && t == NULL && r == NULL);
    CloseHandle(squat);

    swprintf(name, 64, L"Local\\kqvm-ready-%lu", (unsigned long)pid);
    squat = CreateEventW(NULL, TRUE, TRUE, name);
    assert(squat != NULL);
    assert(!pal_win32_term_events(pid, &t, &r));              /* the ready event squatted */
    assert(GetLastError() == ERROR_ALREADY_EXISTS && t == NULL && r == NULL);
    CloseHandle(squat);

    assert(pal_win32_term_events(pid, &t, &r));               /* free again */
    CloseHandle(t);
    CloseHandle(r);
}
#endif

#ifndef _WIN32
/* A reader of a pipe nothing is written to yet, as kqvm's read natives read: the wait for input
 * in pal_stdio_wait_input, then getc. */
typedef struct {
    FILE* in;
    char got[8];
    volatile int done;
} reader_ctx_t;

static void read_all_of_pipe(void* arg) {
    reader_ctx_t* r = (reader_ctx_t*)arg;
    size_t n = 0;
    size_t buffered = 0;
    for (;;) {
        if (buffered == 0) {
            buffered = pal_stdio_wait_input(r->in);
        }
        int ch = getc(r->in);
        if (buffered > 0 && buffered != SIZE_MAX) {
            buffered--;
        }
        if (ch == EOF) {
            break;
        }
        if (n + 1 < sizeof(r->got)) {
            r->got[n++] = (char)ch;
        }
    }
    r->got[n] = '\0';
    r->done = 1;
}

static volatile int g_flushed_all = 0;

static void flush_all(void* arg) {
    (void)arg;
    fflush(NULL);   /* takes every stream's lock, as an at-exit hook does (leaks --atExit) */
    g_flushed_all = 1;
}

/* While a reader waits for input, another thread's fflush(NULL) returns (the reader holds no
 * stream lock): an os.exit then ends the process even under `leaks --atExit`. Then the reader
 * reads what comes, and the end of the input. */
static void test_wait_input_holds_no_lock(void) {
    int fds[2];
    assert(pipe(fds) == 0);
    reader_ctx_t r;
    memset(&r, 0, sizeof(r));
    r.in = fdopen(fds[0], "r");
    assert(r.in != NULL);
    pal_thread_t* reader = pal_thread_create(read_all_of_pipe, &r);
    assert(reader != NULL);
    pal_sleep_ms(100);   /* the reader waits */
    assert(pal_thread_create_detached(flush_all, NULL));
    for (int i = 0; i < 500 && !g_flushed_all; i++) {
        pal_sleep_ms(10);
    }
    assert(g_flushed_all);   /* not: the reader held the pipe's lock while it waited */
    assert(!r.done);
    assert(write(fds[1], "ab\n", 3) == 3);
    assert(close(fds[1]) == 0);
    pal_thread_join(reader);
    assert(r.done && strcmp(r.got, "ab\n") == 0);
    /* at the end of the input: no wait, the buffer empty */
    assert(pal_stdio_wait_input(r.in) == 0 || pal_stdio_wait_input(r.in) == SIZE_MAX);
    fclose(r.in);
}
#endif

int main(void) {
    test_path_join();
    test_dynlib_open_installed();
    test_fopen_read_write();
#ifndef _WIN32
    test_wait_input_holds_no_lock();
#endif
#ifdef _WIN32
    test_rename_retry();
    test_term_events_squatted();
#endif

    void* mem = pal_alloc(64);
    assert(mem != NULL);
    pal_free(mem);

    void* aligned = pal_alloc_aligned(256, 64);
    assert(aligned != NULL);
    assert(((size_t)aligned % 64) == 0);
    pal_free_aligned(aligned);

    uint64_t t1 = pal_time_monotonic_ns();
    pal_sleep_ms(1);
    uint64_t t2 = pal_time_monotonic_ns();
    assert(t2 >= t1);

    assert(pal_time_wall_ms() > 0);

    pal_thread_t* thread = pal_thread_create(thread_entry, (void*)&g_thread_ran);
    assert(thread != NULL);
    pal_thread_join(thread);
    assert(g_thread_ran == 1);

    /* pal_cond_timedwait: a deadline that's already passed returns 0
     * (timed out) without blocking. */
    {
        pal_mutex_t* mutex = pal_mutex_create();
        pal_cond_t* cond = pal_cond_create();
        assert(mutex != NULL && cond != NULL);
        uint64_t past_deadline = pal_time_monotonic_ns();
        pal_sleep_ms(2);
        pal_mutex_lock(mutex);
        int woke = pal_cond_timedwait(cond, mutex, past_deadline);
        pal_mutex_unlock(mutex);
        assert(woke == 0);
        pal_cond_destroy(cond);
        pal_mutex_destroy(mutex);
    }

    /* pal_cond_timedwait: a signal delivered before the deadline wakes it
     * (returns 1), well before a deliberately long deadline would have.
     */
    {
        signal_ctx_t ctx;
        ctx.mutex = pal_mutex_create();
        ctx.cond = pal_cond_create();
        ctx.ready = 0;
        assert(ctx.mutex != NULL && ctx.cond != NULL);

        pal_thread_t* signaller = pal_thread_create(signal_after_delay, (void*)&ctx);
        assert(signaller != NULL);

        uint64_t deadline = pal_time_monotonic_ns() + 5000000000ULL; /* 5s -- must not be reached */
        pal_mutex_lock(ctx.mutex);
        int woke = 0;
        while (!ctx.ready) {
            woke = pal_cond_timedwait(ctx.cond, ctx.mutex, deadline);
            if (!woke && !ctx.ready) {
                break; /* would only happen on a genuine (unexpected) timeout */
            }
        }
        pal_mutex_unlock(ctx.mutex);
        assert(ctx.ready == 1);
        assert(woke == 1);

        pal_thread_join(signaller);
        pal_cond_destroy(ctx.cond);
        pal_mutex_destroy(ctx.mutex);
    }

    /* Environment: a UTF-8 value survives the round trip -- on
     * Windows that means the wide environment, not the ANSI one -- and the
     * name shows up exactly once in the enumeration. Escaped bytes, so the
     * test does not depend on the compiler's source charset. */
    {
        const char* value = "J\xC3\xA9r\xC3\xB4me \xE2\x9C\x93";
        assert(pal_env_get("KQVM_PAL_TEST_UNSET_VAR") == NULL);
        assert(pal_env_set("KQVM_PAL_TEST_VAR", value));
        char* got = pal_env_get("KQVM_PAL_TEST_VAR");
        assert(got != NULL && strcmp(got, value) == 0);
        pal_free(got);
        int seen = 0;
        pal_env_for_each_name(count_test_name, &seen);
        assert(seen == 1);
    }

    pal_print("pal smoke test: OK\n");
    return 0;
}
