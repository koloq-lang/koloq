/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The PAL's poller: a socket reported when ready, once per arming; a wake that ends a wait;
 * a wait that ends at its time limit; a removed socket never reported; a closed peer seen as
 * the end; many sockets reported by their own tokens. Where the system has no poller,
 * pal_poller_open returns NULL and the test passes on that alone. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE

#include <stdint.h>
#include <stdio.h>

#include "kqvm/pal.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#if defined(_WIN32)

int main(void) {
    pal_poller_t* p = pal_poller_open();
    CHECK(p == NULL, "Windows has no poller yet");
    pal_poller_close(p);
    printf("test_poller: %s (no poller on this system)\n", failures ? "FAILED" : "PASS");
    return failures ? 1 : 0;
}

#else

#include <sys/socket.h>
#include <unistd.h>

static uint64_t now_ms(void) {
    return pal_time_monotonic_ns() / 1000000u;
}

static int pair(int fds[2]) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        return 0;
    }
    pal_socket_set_blocking(fds[0], 0);
    pal_socket_set_blocking(fds[1], 0);
    return 1;
}

static void put(int fd) {
    char c = 'x';
    (void)!write(fd, &c, 1);
}

static void drain(int fd) {
    char buf[64];
    while (read(fd, buf, sizeof(buf)) > 0) {
    }
}

static void test_ready_once(pal_poller_t* p) {
    int s[2];
    int tok;
    pal_poll_event_t ev[4];
    if (!pair(s)) {
        CHECK(0, "socketpair");
        return;
    }
    CHECK(pal_poller_add(p, s[0], PAL_POLL_READ, &tok), "add read");
    CHECK(pal_poller_wait(p, ev, 4, 0) == 0, "nothing to read yet");

    put(s[1]);
    int n = pal_poller_wait(p, ev, 4, 1000);
    CHECK(n == 1, "readable: %d events", n);
    CHECK(n >= 1 && ev[0].token == &tok, "the socket's token");
    CHECK(n >= 1 && (ev[0].events & PAL_POLL_READ), "a read event: %u", n >= 1 ? ev[0].events : 0);

    /* Still readable, but reported once: disarmed until armed again. */
    n = pal_poller_wait(p, ev, 4, 50);
    CHECK(n == 0, "one shot: %d events after the first", n);
    CHECK(pal_poller_add(p, s[0], PAL_POLL_READ, &tok), "re-arm");
    n = pal_poller_wait(p, ev, 4, 1000);
    CHECK(n == 1 && ev[0].token == &tok, "re-armed: %d events", n);

    drain(s[0]);
    CHECK(pal_poller_remove(p, s[0]), "remove");
    close(s[0]);
    close(s[1]);
}

static void test_write(pal_poller_t* p) {
    int s[2];
    int tok;
    pal_poll_event_t ev[4];
    if (!pair(s)) {
        CHECK(0, "socketpair");
        return;
    }
    CHECK(pal_poller_add(p, s[0], PAL_POLL_WRITE, &tok), "add write");
    int n = pal_poller_wait(p, ev, 4, 1000);
    CHECK(n == 1 && ev[0].token == &tok && (ev[0].events & PAL_POLL_WRITE), "writable: %d", n);
    CHECK(pal_poller_remove(p, s[0]), "remove");
    close(s[0]);
    close(s[1]);
}

static void wake_later(void* arg) {
    pal_sleep_ms(50);
    pal_poller_wake((pal_poller_t*)arg);
}

static void test_wake(pal_poller_t* p) {
    pal_poll_event_t ev[4];

    /* A wake from another thread ends a wait in progress. */
    uint64_t t0 = now_ms();
    pal_thread_t* th = pal_thread_create(wake_later, p);
    CHECK(th != NULL, "thread");
    int n = pal_poller_wait(p, ev, 4, 5000);
    uint64_t took = now_ms() - t0;
    pal_thread_join(th);
    CHECK(n == 0, "woken: %d events", n);
    CHECK(took < 2000, "woken after %llu ms", (unsigned long long)took);

    /* Wakes before a wait end that one only. */
    pal_poller_wake(p);
    pal_poller_wake(p);
    t0 = now_ms();
    n = pal_poller_wait(p, ev, 4, 5000);
    took = now_ms() - t0;
    CHECK(n == 0 && took < 2000, "pending wake: %d events after %llu ms", n, (unsigned long long)took);
    t0 = now_ms();
    n = pal_poller_wait(p, ev, 4, 60);
    took = now_ms() - t0;
    CHECK(n == 0 && took >= 40, "wakes consumed: the next wait ran %llu ms", (unsigned long long)took);
}

static void test_deadline(pal_poller_t* p) {
    pal_poll_event_t ev[4];
    uint64_t t0 = now_ms();
    int n = pal_poller_wait(p, ev, 4, 100);
    uint64_t took = now_ms() - t0;
    CHECK(n == 0, "time up: %d events", n);
    CHECK(took >= 90 && took < 2000, "waited %llu ms for 100", (unsigned long long)took);
}

static void test_remove(pal_poller_t* p) {
    int s[2];
    int tok;
    pal_poll_event_t ev[4];
    if (!pair(s)) {
        CHECK(0, "socketpair");
        return;
    }
    CHECK(pal_poller_add(p, s[0], PAL_POLL_READ | PAL_POLL_WRITE, &tok), "add both");
    CHECK(pal_poller_remove(p, s[0]), "remove");
    CHECK(pal_poller_remove(p, s[0]), "remove again: not an error");
    put(s[1]);
    int n = pal_poller_wait(p, ev, 4, 50);
    CHECK(n == 0, "removed: %d events", n);
    close(s[0]);
    close(s[1]);
}

static void test_hangup(pal_poller_t* p) {
    int s[2];
    int tok;
    pal_poll_event_t ev[4];
    if (!pair(s)) {
        CHECK(0, "socketpair");
        return;
    }
    CHECK(pal_poller_add(p, s[0], PAL_POLL_READ, &tok), "add read");
    close(s[1]);
    int n = pal_poller_wait(p, ev, 4, 1000);
    CHECK(n == 1 && ev[0].token == &tok, "peer closed: %d events", n);
    CHECK(n >= 1 && (ev[0].events & PAL_POLL_HUP), "the end seen: %u", n >= 1 ? ev[0].events : 0);
    CHECK(pal_poller_remove(p, s[0]), "remove");
    close(s[0]);
}

enum { MANY = 200, READY = 17 };

static void test_many(pal_poller_t* p) {
    int s[MANY][2];
    int tok[MANY];
    int seen[MANY] = {0};
    pal_poll_event_t ev[8];
    int made = 0;
    for (; made < MANY; ++made) {
        if (!pair(s[made])) {
            break;
        }
        CHECK(pal_poller_add(p, s[made][0], PAL_POLL_READ, &tok[made]), "add %d", made);
    }
    CHECK(made == MANY, "%d pairs of %d", made, MANY);
    for (int i = 0; i < made; i += made / READY + 1) {
        put(s[i][1]);
    }
    int want = 0;
    for (int i = 0; i < made; i += made / READY + 1) {
        ++want;
    }
    /* A small buffer: the events come over several waits, none twice. */
    int got = 0;
    for (int round = 0; round < 20 && got < want; ++round) {
        int n = pal_poller_wait(p, ev, 8, 1000);
        for (int k = 0; k < n; ++k) {
            int idx = (int)((int*)ev[k].token - tok);
            CHECK(idx >= 0 && idx < made, "a known token");
            if (idx >= 0 && idx < made) {
                CHECK(idx % (made / READY + 1) == 0, "socket %d was not written to", idx);
                CHECK(!seen[idx], "socket %d reported twice", idx);
                seen[idx] = 1;
                ++got;
            }
        }
    }
    CHECK(got == want, "%d of %d ready sockets reported", got, want);
    CHECK(pal_poller_wait(p, ev, 8, 30) == 0, "nothing more");
    for (int i = 0; i < made; ++i) {
        pal_poller_remove(p, s[i][0]);
        close(s[i][0]);
        close(s[i][1]);
    }
}

int main(void) {
    pal_poller_t* p = pal_poller_open();
    if (p == NULL) {
        printf("test_poller: PASS (no poller on this system)\n");
        return 0;
    }
    test_ready_once(p);
    test_write(p);
    test_wake(p);
    test_deadline(p);
    test_remove(p);
    test_hangup(p);
    test_many(p);
    pal_poller_close(p);
    printf("test_poller: %s\n", failures ? "FAILED" : "PASS");
    return failures ? 1 : 0;
}

#endif
