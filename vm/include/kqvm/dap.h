/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_DAP_H
#define KQVM_DAP_H

/* The Debug Adapter Protocol server of `kqvm-dbg`.
 * Only compiled with KQVM_ENABLE_DEBUG; `kqvm` has none of it.
 *
 * Launched as `kqvm-dbg --dap-server [program.kqx]` by a DAP client (the
 * `koloq-dbg` TUI, the VS Code extension). The protocol runs over the process's
 * original stdin/stdout, `Content-Length` framed. The program itself runs in
 * the same process: its stdout/stderr are redirected into pipes and relayed
 * as `output` events, its stdin is detached.
 *
 * Threads: a REQUEST thread reads and answers requests at once; the VM runs
 * on the main thread. What clients rely on is the DAP protocol
 * (request/response/event bodies), not its synchronous execution model --
 * so `stopped`/`terminated` are sent when they happen, and a `pause` reaches
 * a running program.
 *
 * main.c drives a session in this order: start, wait_launch, launch_result,
 * wait_configuration_done, run the program, program_finished.
 *
 * Launched as `kqvm-dbg --dap-listen <address> <program.kqx>` (a node's agent), the program
 * starts at once and keeps its own streams; a client connects to the address when it
 * likes, sends `attach`, and leaves with `disconnect`: what it set is removed and the
 * program runs on. One client at a time. main.c: listen_open, attach, listen_serve, run
 * the program, program_finished.
 */

#include <stddef.h>
#include <stdint.h>

#include "kqvm/kqvm_config.h"

#if KQVM_ENABLE_DEBUG

/* Takes over stdin/stdout/stderr and starts the request thread. 0 on
 * failure (nothing to talk to). */
int kqvm_dap_start(void);

/* An `output` event of the category `console`, with `text` and a line's end: what the VM
 * says to the client of itself (an interception under `--isolated`). Nothing without a
 * client. */
void kqvm_dap_console(const char* text);

/* `--dap-listen`: listens on `address` -- a Unix socket's path, or `127.0.0.1:<port>`; any
 * other is refused. 1, or 0 with the reason in `error`. */
int kqvm_dap_listen_open(const char* address, char* error, size_t cap);

/* Starts taking clients, once the program is loaded and kqvm_dap_attach has run. 1/0. */
int kqvm_dap_listen_serve(const char* program);

/* Blocks until a `launch` request names the program. Returns its resolved
 * path (valid until the session ends), and the program arguments from the
 * request's `args` in *out_args / *out_count. NULL when the client
 * disconnected first. `default_program` (the command-line argument, may be
 * NULL) is used when the request names none. */
const char* kqvm_dap_wait_launch(const char* default_program, const char* const** out_args, int* out_count);

/* Answers the pending `launch`: success (then the `process` event), or a
 * failure with `message`. */
void kqvm_dap_launch_result(int ok, const char* message);

/* Blocks until `configurationDone` (breakpoints are set by then). */
void kqvm_dap_wait_configuration_done(void);

struct kqvm_cpu;
struct kqvm_debug;

/* Set while a DAP session debugs the program: the per-instruction hook
 * (src/core/debug.c) calls kqvm_dap_on_instruction only then. */
extern volatile int kqvm_dap_active;

/* Attaches the session to the program about to run: its root CPU and its
 * DEBUG section (source lines). Called before the `launch` is answered, so
 * breakpoints set in reply to `initialized` resolve at once. */
void kqvm_dap_attach(struct kqvm_cpu* root_cpu, const struct kqvm_debug* debug);

/* The per-instruction hook: stops on a breakpoint, a step, a pause or on
 * entry, parks while another CPU is stopped. Returns 1 when `cpu` is an
 * actor terminated by `terminateThreads` (its status is then
 * KQVM_STATUS_TERMINATED: it must not run this instruction). */
int kqvm_dap_on_instruction(struct kqvm_cpu* cpu);

/* An exception thrown at TEXT word `word`, `caught` when a handler of the program takes it. */
void kqvm_dap_on_exception(struct kqvm_cpu* cpu, uint64_t exc_obj_addr, uint32_t word, int caught);

/* A thread starts running `cpu` (`running`) or stops: a CPU no thread runs is read by the
 * requests, its position and frames still; one that starts during a stop waits for the resume. */
void kqvm_dap_on_exec(struct kqvm_cpu* cpu, int running);

/* A new actor, before its first instruction: a `thread` started event. */
void kqvm_dap_on_actor_spawned(struct kqvm_cpu* cpu);

/* The actors are going away (main.c, before the registry is destroyed):
 * `thread` exited events, and the registry is never read again. */
void kqvm_dap_actors_done(void);

struct kqvm_mem;
/* The memory hook (data breakpoints), while kqvm_debug_mem_watch is set. */
void kqvm_dap_on_mem_access(struct kqvm_mem* mem, size_t address, size_t size, int is_write);
/* The heap objects watched in `mem` (GC roots while watched). */
size_t kqvm_dap_gc_pins(struct kqvm_mem* mem, uint64_t* out, size_t cap);

/* The program ended with `exit_code`: relays the rest of its output, sends
 * `exited` then `terminated`, and waits for the client's `disconnect` -- under
 * `--dap-listen`, sends them to the client attached, if any, and returns. */
void kqvm_dap_program_finished(int exit_code);

#endif /* KQVM_ENABLE_DEBUG */

#endif /* KQVM_DAP_H */
