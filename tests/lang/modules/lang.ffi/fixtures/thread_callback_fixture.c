/*
 * Minimal native fixture for lang.ffi's callback() cross-thread guard test
 * (90-lang.ffi.md): spawns a REAL OS thread
 * (pthread; a Win32 thread under Windows) and invokes the given callback FROM
 * that thread, returning whatever the callback itself returned - lets the .kq
 * test prove the VM's fail-loud cross-thread check actually fires (returns 0,
 * not the "real" computed result) rather than crashing or silently corrupting
 * state.
 */

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

/* Windows exports only what a DLL declares: dllexport there. */
#ifdef _WIN32
#define FFI_EXPORT __declspec(dllexport)
#else
#define FFI_EXPORT
#endif

typedef int (*IntCallback)(int);

typedef struct {
    IntCallback cb;
    int arg;
    int result;
} ThreadArgs;

#ifdef _WIN32
static DWORD WINAPI call_from_thread(LPVOID raw) {
    ThreadArgs *args = (ThreadArgs *)raw;
    args->result = args->cb(args->arg);
    return 0;
}
#else
static void *call_from_thread(void *raw) {
    ThreadArgs *args = (ThreadArgs *)raw;
    args->result = args->cb(args->arg);
    return NULL;
}
#endif

/* Calls `cb(arg)` from a brand-new OS thread (not the caller's own thread),
 * joins it, and returns the callback's result. */
FFI_EXPORT int call_callback_from_new_thread(IntCallback cb, int arg) {
    ThreadArgs args;
    args.cb = cb;
    args.arg = arg;
    args.result = -999;

#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, 0, call_from_thread, &args, 0, NULL);
    if (thread != NULL) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
#else
    pthread_t thread;
    pthread_create(&thread, NULL, call_from_thread, &args);
    pthread_join(thread, NULL);
#endif

    return args.result;
}

/* Same shape, but calls `cb` on THIS (the caller's own) thread - the
 * baseline/control case, expected to work normally. */
FFI_EXPORT int call_callback_same_thread(IntCallback cb, int arg) {
    return cb(arg);
}
