/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The deterministic mode (`kqvm --deterministic [--seed N]`): one run of a program made
 * reproducible from a seed. What it fixes is drawn from the seed, each use from a stream of
 * its own, so that one use does not shift another: the program's `random` does not change
 * which actor runs next.
 *
 * Off unless the command line asks for it; set once, before any thread starts, and only
 * read afterwards. A run without the option pays a test of `kqvm_det_on()` where a use
 * would draw, never in the interpreter's loop. */
#ifndef KQVM_DETERMINISM_H
#define KQVM_DETERMINISM_H

#include <stddef.h>
#include <stdint.h>

/* The uses that draw from the seed, each from its own stream. */
typedef enum kqvm_det_stream {
    KQVM_DET_STREAM_RANDOM = 1,   /* the program's `random`, when it does not seed it itself */
    KQVM_DET_STREAM_SCHEDULE = 2, /* the next ready actor, the order between senders */
    KQVM_DET_STREAM_FAULTS = 3,   /* the faults injected */
    KQVM_DET_STREAM_CRYPTO = 4    /* `crypto`'s random bytes: reproducible, and so never secret */
} kqvm_det_stream_t;

/* Turns the mode on with `seed`. Called by kqvm's main before the runtime starts. */
void kqvm_det_configure(uint64_t seed);

/* Whether the run is deterministic. */
int kqvm_det_on(void);

/* The run's seed (0 when the mode is off). */
uint64_t kqvm_det_seed(void);

/* The first state of `stream`'s generator: the seed mixed with the stream, so that two
 * streams of one seed, and one stream of two seeds, start apart. */
uint64_t kqvm_det_stream_start(kqvm_det_stream_t stream);

/* A seed for a run that names none: from the clock, printed so that the run can be
 * replayed. */
uint64_t kqvm_det_draw_seed(void);

/* `n` bytes of `stream`, in `out`. */
void kqvm_det_fill(kqvm_det_stream_t stream, uint8_t* out, size_t n);

/* The next value of `stream`'s generator (SplitMix64). The deterministic mode runs the
 * program on one thread: the streams are not locked. */
uint64_t kqvm_det_next(kqvm_det_stream_t stream);

/* The clock the program sees -- its timers, its timeouts, `within`, `time.*`. The machine's
 * clock, or under the deterministic mode a virtual one: it starts at the same instant on
 * every run (KQVM_DET_WALL_START_NS) and moves only when the run moves it -- to the next
 * deadline when every actor waits (kqvm_det_step), or by a `sleep`. What only measures the
 * VM itself (the collector's statistics, the profiler, the debugger) keeps the machine's. */
uint64_t kqvm_clock_monotonic_ns(void);
uint64_t kqvm_clock_wall_ns(void);

/* 2026-01-01T00:00:00Z, the virtual clock's first wall instant. */
#define KQVM_DET_WALL_START_NS 1767225600000000000ULL

/* What the run waits for from outside -- a blocking native call on its own thread (a socket, a
 * file, a process): begun and ended around that thread. While one is in flight and nothing else
 * can run, the virtual clock follows the machine's instead of jumping to the next deadline: a
 * reply on its way over the network would otherwise come after every `within` expired, and an
 * `accept` no client reaches would stop the clock for good. Locked: the calls' own threads end
 * them. */
void kqvm_det_external_begin(void);
void kqvm_det_external_end(void);
int kqvm_det_external_pending(void);

/* Moves the virtual clock to `monotonic_ns` (never back), or forward by `ns`. */
void kqvm_det_clock_advance_to(uint64_t monotonic_ns);
void kqvm_det_clock_advance_by(uint64_t ns);

/* The faults the deterministic mode injects (`--faults drop=P,full=P,reorder=P,delay=P[:MS],kill=P`), each drawn
 * from the seed with its probability P, on the messages the program sends. */
typedef enum kqvm_det_fault {
    KQVM_DET_FAULT_DROP = 0,    /* the message is lost on its way: its sender is not told */
    KQVM_DET_FAULT_FULL = 1,    /* the mailbox is found full: its class's `when_full` applies */
    KQVM_DET_FAULT_REORDER = 2, /* the message overtakes others waiting in the mailbox */
    KQVM_DET_FAULT_DELAY = 3,   /* the message arrives later, by the delay asked (`delay=P:MS`) */
    KQVM_DET_FAULT_KILL = 4,    /* the actor fails as its message starts, as if it had raised */
    KQVM_DET_FAULT_COUNT = 5
} kqvm_det_fault_t;

/* Reads `spec`; 0 with `why` written when it is not one. Called by kqvm's main, after the mode. */
int kqvm_det_faults_configure(const char* spec, char* why, size_t why_size);

/* Whether any fault is asked for: the one test a send pays without them. */
extern int g_kqvm_det_faults_any;
static inline int kqvm_det_faults_any(void) {
    return g_kqvm_det_faults_any;
}

/* Whether `fault` strikes now, drawn from the faults' stream. */
int kqvm_det_fault(kqvm_det_fault_t fault);

/* How much later a delayed message arrives, in nanoseconds of the virtual clock. */
uint64_t kqvm_det_fault_delay_ns(void);

/* A number in [0, n), drawn from the faults' stream (n > 0). */
uint64_t kqvm_det_fault_pick(uint64_t n);

/* The log of the deterministic mode's decisions (`--schedule-log FILE`): one line each -- the
 * actor run, what fired, where the clock moved, the fault injected --, the virtual time first.
 * Two runs of one seed write the same file, byte for byte: what proves the mode. The waits for
 * the outside, which follow the machine's clock, are not written. 0 when the file cannot be
 * made. */
int kqvm_det_log_open(const char* path);
void kqvm_det_log(const char* fmt, ...);
extern int g_kqvm_det_logging;

#endif
