/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What the parts of the DAP server share (dap_server.c and the dap_*.c beside it): the
 * session's state, and the functions one part defines and another calls. Internal to nvmdbg. */
#ifndef KQVM_DAP_INTERNAL_H
#define KQVM_DAP_INTERNAL_H

#include "kqvm/cpu.h"
#include "kqvm/opcode.h"
#include "kqvm/dap.h"
#include "kqvm/vm.h"
#include "kqvm/dap_json.h"
#include "kqvm/debuginfo.h"
#include "kqvm/pal.h"
#include "kqvm/memory.h"
#include "kqvm/actor.h"
#include "kqvm/rtti.h"
#include "kqvm/frozen.h"

/* Whether `addr` is a frozen object: in the frozen region every actor reads (frozen.h). */
static inline int kqvm_dap_is_frozen(const kqvm_mem_t* mem, uint64_t addr) {
    return mem->globals != NULL && kqvm_frozen_contains(mem->globals->frozen, addr);
}

/* The type of the object at `addr`: one of the heap of `mem`, or a frozen one. */
static inline int kqvm_dap_object_type(kqvm_mem_t* mem, uint64_t addr, kqvm_type_id_t* out) {
    if (kqvm_heap_resolve_object_type(mem, addr, out)) {
        return 1;
    }
    return kqvm_dap_is_frozen(mem, addr) && kqvm_heap_object_type_at(mem, addr, out);
}

/* ---- Session state -------------------------------------------------------- */

typedef struct {
    int proto_in;           /* the client's requests (the original stdin) */
    int proto_out;          /* our responses and events (the original stdout) */
    /* `--dap-listen`: the VM runs at once, and a client attaches over a local socket when it
     * likes, one at a time; `proto_sock` is that client's connection (PAL_SOCKET_INVALID when
     * none: what is sent then goes nowhere), and proto_in and proto_out are not used */
    int listening;
    pal_socket_t listen_sock;
    pal_socket_t proto_sock;
    char listen_path[1024];     /* the Unix socket's file, removed at the end; "" for a port */
    volatile int detach_requested;  /* `disconnect` received: the client's loop ends after it */
    pal_mutex_t* write_mx;  /* one message at a time on proto_out, and `seq` */
    int64_t seq;

    pal_mutex_t* mx;        /* everything below */
    pal_cond_t* cv;
    kqvm_json_t* launch_req; /* a `launch` waiting for the main thread */
    int configuration_done;
    int disconnected;       /* disconnect received, or the client went away */
    int program_state;      /* 0 not started, 1 running, 2 finished */

    /* The launched program, owned here for the whole session. */
    char program[4096];
    char** args;
    int arg_count;
    /* `sourceRoots` of `launch`: the directory of each
     * package's sources, which the DEBUG section's relative paths name. */
    char** root_names;
    char** root_dirs;
    size_t root_count;
    /* Each DEBUG file resolved once: its path on this machine, and whether
     * that file exists (-1 not resolved yet). */
    char** resolved;
    signed char* resolved_found;

    int out_pipe;           /* read ends of the program's stdout/stderr */
    int err_pipe;
    pal_thread_t* relay;

    /* ---- Debugging ---- */
    kqvm_cpu_t* root_cpu;            /* the program's own CPU (actor #0) */
    const kqvm_debug_t* debug;       /* its DEBUG section: source lines */
    int stop_on_entry;              /* from `launch` */
    volatile int entry_pending;     /* stop once at main's first instruction */
    uint32_t entry_offset;

    /* Breakpoints. `bp_mark[offset]` counts the breakpoints on the
     * instruction at that TEXT offset: the hook reads it without a lock (a
     * byte), the request thread writes it under `mx`. */
    volatile unsigned char* bp_mark;
    size_t text_size;
    volatile int bp_count;
    struct kqvm_dap_bp {
        int id;
        char source[1024];      /* the client's path, as given ("" for a function breakpoint) */
        int line;               /* where it actually is */
        uint32_t offset;        /* the line's first bytecode */
        uint32_t* copies;       /* the starts of its other runs (a finally copied at each exit
                                 * of its try, a generic's instances), owned; NULL when none */
        uint32_t copy_count;
        int is_function;        /* set by setFunctionBreakpoints */
        char* condition;        /* each owned, NULL when absent */
        char* hit_condition;
        char* log_message;
        int hit_count;
    }* bps;
    size_t bp_len, bp_cap;
    int next_bp_id;

    /* Stepping, set while stopped, read by the hook. */
    volatile int step_mode;         /* KQVM_DAP_STEP_* */
    const char* step_file;          /* the source location the step started on */
    uint32_t step_line;
    int step_depth;                 /* call depth there */
    int step_instr;                 /* granularity "instruction": stop at the next instruction, any line */
    int step_skip_first;            /* the step's CPU was parked before its current instruction: not run yet */
    /* a step into a line that emits a signal (`emit`) with subscribers in place: it ends where
     * a method receiving that signal starts its body, on any actor -- the signal's type and rank */
    int step_signal;
    kqvm_type_id_t step_signal_type;
    uint32_t step_signal_rank;
    /* a step into a line that calls another actor (`await a.m()`, `a.m()`): it ends where that
     * actor starts the body of the message -- of the function the call names, when it names
     * one; of its next message, when the method is reached through an interface or a slot */
    int step_call;
    uint64_t step_call_actor;       /* 0 until the caller reaches the call: then the actor its slot holds */
    const struct kqvm_fn* step_call_fn;
    uint32_t step_call_at;          /* the call's TEXT word, and the slot that holds the actor */
    uint32_t step_call_slot;
    /* a step out of the handler of a message that expects a reply: it ends where the sender
     * starts the method a reply call gave that reply to -- the message whose one argument is
     * the future of that correlation (`async a.m(x) replyto self.k`) */
    int step_reply;
    uint64_t step_reply_actor;
    uint64_t step_reply_correlation;
    volatile int pause_requested;

    /* Expandable values handed out while stopped (objects, arrays,
     * structs): variablesReference = KQVM_DAP_VAR_BASE + index. Valid until
     * the program resumes. */
    struct kqvm_dap_var {
        kqvm_type_id_t type_id;
        uint64_t place;             /* where the value is stored */
        kqvm_cpu_t* cpu;             /* whose memory */
    }* vars;
    size_t var_len, var_cap;

    /* Exception breakpoints: the filters, and what the last
     * exception stop reports through exceptionInfo. */
    int exc_all;
    int exc_uncaught;
    uint64_t last_exc_addr;         /* not stopped twice for one raise */
    kqvm_json_t* exc_info;

    /* A stop: the VM thread waits in kqvm_dap_stop until resumed. It stops
     * the whole program: every other CPU (actor) parks in the hook at its
     * next instruction while `stopped` is set. `stop_cpu` is
     * NULL for a pause the request thread declared itself, nothing running. */
    volatile int stopped;
    int stop_reported;              /* its `stopped` event is out (configurationDone waits for it) */
    kqvm_cpu_t* stop_cpu;
    pal_cond_t* resume_cv;

    /* Actors. A DAP thread is an actor: threadId = actor id +
     * 1 (the program itself is actor #0, thread 1). A request reads the CPU
     * `view_cpu` (set under mx before any walk or read: actors have heaps
     * of their own). */
    kqvm_cpu_t* view_cpu;
    /* kqvm: its functions as RTTI descriptors, sorted by their first word -- what
     * kqvm_dap_function_at searches (kqvm fills no RTTI function table); NULL when none */
    kqvm_function_desc_t* fns;
    size_t fns_len;
    /* the line of the breakpoint the program stopped on (0: another stop): kqvm shows it on a
     * function's first word when it is the declaration's (no word of its own there) */
    int hit_line;
    /* kqvm: the thread stopped on an exception, and the word of its throw (its position while the
     * exception is shown: the VM's pc is past the throw, maybe on the next line) */
    const kqvm_cpu_t* throw_cpu;
    uint32_t throw_word;
    kqvm_cpu_t* parked[256];         /* CPUs parked in the hook (their pc is exact) */
    size_t parked_len;
    /* The CPUs whose thread runs them (kqvm_dap_on_exec): the root from the start, an actor while a
     * worker runs its message; a wait in place (a reply, a blocking native on its own thread)
     * takes one out until it returns. A CPU absent, or at 0, is not running: its VM holds still,
     * and a request reads it. A count per CPU: runs and waits nest. */
    struct kqvm_dap_exec {
        kqvm_cpu_t* cpu;
        int depth;
    } exec[256];
    size_t exec_len;
    /* The last kqvm_dap_view_thread found its CPU running native code: nothing of it is read. */
    int view_native;
    kqvm_cpu_t* step_cpu;            /* the CPU a step belongs to */
    int exc_panic;                  /* `actor_panic` filter */
    kqvm_cpu_t* last_exc_cpu;
    int actors_done;                /* the registry is going away: never read again */
    uint64_t* started;              /* actors announced by a `thread` event */
    size_t started_len, started_cap;
    /* Actors terminated in the middle of a message: each
     * abandons it at its next instruction, on its own thread. */
    kqvm_cpu_t* terminating[64];
    size_t terminating_len;
    volatile int terminate_pending;

    /* Data breakpoints: a watched range of one heap (`mem`),
     * or of the globals every actor shares (`mem` NULL). A local is tied
     * to its frame (`frame_fp`, its window of slots, and `fn_start`): once that frame
     * returns the watch ends, rather than watching whatever reuses the
     * stack. An array element follows its array (`array`, `index`): the
     * elements move when the array grows. A heap object watched is kept
     * alive (`pin`, a GC root) so its memory is never another object's.
     * Hits come from the memory hook (loads and stores, per heap) and from
     * the owning CPU comparing `snapshot` before each instruction (a
     * store no hook sees: a native, a block copy); the CPU that owns the
     * heap stops at its next instruction. */
    struct kqvm_dap_watch {
        int id;
        kqvm_mem_t* mem;
        uint64_t addr;
        uint32_t size;
        int access;             /* KQVM_DAP_ACCESS_* bits */
        uint64_t frame_fp;      /* a local's frame, 0 otherwise */
        uint32_t fn_start;
        uint64_t array;         /* an element's array header, 0 otherwise */
        uint64_t index;
        uint64_t pin;           /* the heap object kept alive, 0 for none */
        uint8_t* snapshot;      /* the bytes last seen */
        char* condition;
        char* hit_condition;
        int hit_count;
    }* watches;
    size_t watch_len, watch_cap;
    volatile uint64_t watch_lo, watch_hi;   /* every watched byte is in [lo, hi) */
    struct kqvm_dap_hit {
        kqvm_mem_t* mem;
        int id;
    } hits[64];
    size_t hit_len;
    volatile int hit_pending;
    uint64_t globals_end;       /* [0, globals_end): the globals every actor shares */
} kqvm_dap_t;

enum { KQVM_DAP_STEP_NONE = 0, KQVM_DAP_STEP_IN, KQVM_DAP_STEP_OVER, KQVM_DAP_STEP_OUT };
enum { KQVM_DAP_ACCESS_READ = 1, KQVM_DAP_ACCESS_WRITE = 2 };

/* frameId: actor * 1000 + frame index; variablesReference: frame * 1000 +
 * scope (1 Locals, 2 Globals, 3 Registers, 4 Actor State, 5 Current Message,
 * 6 Mailbox),
 * so both decode by division -- actors numbered below 2000 stay under
 * KQVM_DAP_VAR_BASE, where the expandable values start (a DAP number is a
 * 32-bit int for most clients). */
#define KQVM_DAP_VAR_BASE 2000000000
#define KQVM_DAP_SCOPE_LOCALS 1
#define KQVM_DAP_SCOPE_GLOBALS 2
#define KQVM_DAP_SCOPE_REGISTERS 3
#define KQVM_DAP_SCOPE_STATE 4
#define KQVM_DAP_SCOPE_MESSAGE 5
#define KQVM_DAP_SCOPE_MAILBOX 6

/* A frame of the stopped program: its TEXT word, its function and window of slots. */
typedef struct {
    uint32_t offset;            /* the frame's TEXT word */
    const kqvm_fn_t* fn;       /* the frame's function and its window of slots */
    const kqvm_slot_t* base;
} kqvm_dap_frame_t;

/* Growable text for building values. */
typedef struct {
    char buf[512];
    size_t len;
} kqvm_dap_text_t;


/* `evaluate`: a value, and the state of one evaluation. */
enum { EV_NIL, EV_INT, EV_FLOAT, EV_BOOL, EV_STR, EV_PLACE };

typedef struct {
    int kind;
    int64_t i;
    double f;
    char* s;                /* EV_STR, owned */
    kqvm_type_id_t type;     /* EV_PLACE */
    uint64_t place;         /* EV_PLACE: where the value is stored */
} kqvm_ev_t;

typedef struct {
    const char* p;
    const kqvm_dap_frame_t* frame;   /* NULL: globals only */
    char error[160];
    /* The last `[i]` into an array: which array, which element (a data
     * breakpoint on it follows the array). */
    uint64_t elem_array;
    uint64_t elem_index;
    uint64_t elem_place;
} kqvm_ev_ctx_t;


extern kqvm_dap_t g_dap;

/* Functions one part defines and another calls. */
const char* kqvm_dap_basename(const char* path);
int kqvm_dap_cur_offset(const kqvm_cpu_t* cpu, uint32_t* out);
char* kqvm_dap_dup_opt(const kqvm_json_t* obj, const char* key);
int kqvm_dap_eval(const char* text, int frame_index, kqvm_ev_t* out, kqvm_ev_ctx_t* ctx);
int kqvm_dap_eval_text(const char* text, char* out, size_t cap, int* truthy, int raw_strings);
void kqvm_dap_event(const char* event, kqvm_json_t* body);
void kqvm_dap_exit_now(int code);
const char* kqvm_dap_file_path(uint16_t file_index);
int kqvm_dap_format(kqvm_type_id_t type_id, uint64_t place, kqvm_dap_text_t* out, uint64_t* mem_ref);
const kqvm_function_desc_t* kqvm_dap_function_at(uint32_t offset);
int kqvm_dap_hit_matches(const char* hc, int count);
int kqvm_dap_local_name(const kqvm_local_t* l, char* name, size_t cap);
uint64_t kqvm_dap_local_place(const kqvm_dap_frame_t* fr, const kqvm_local_t* l);
void kqvm_dap_on_continue(const kqvm_json_t* req);
void kqvm_dap_on_disconnect(const kqvm_json_t* req);
void kqvm_dap_on_evaluate(const kqvm_json_t* req);
void kqvm_dap_on_exception_info(const kqvm_json_t* req);
void kqvm_dap_on_initialize(const kqvm_json_t* req);
void kqvm_dap_on_pause(const kqvm_json_t* req);
void kqvm_dap_on_scopes(const kqvm_json_t* req);
void kqvm_dap_on_set_breakpoints(const kqvm_json_t* req);
void kqvm_dap_on_set_exception_breakpoints(const kqvm_json_t* req);
void kqvm_dap_on_set_function_breakpoints(const kqvm_json_t* req);
void kqvm_dap_on_stack_trace(const kqvm_json_t* req);
void kqvm_dap_on_step(const kqvm_json_t* req, int mode);
void kqvm_dap_on_terminate(const kqvm_json_t* req);
void kqvm_dap_on_terminate_threads(const kqvm_json_t* req);
void kqvm_dap_on_threads(const kqvm_json_t* req);
void kqvm_dap_on_variables(const kqvm_json_t* req);
void kqvm_dap_quote(kqvm_dap_text_t* t, const uint8_t* bytes, uint32_t len);
kqvm_json_t* kqvm_dap_read_message(void);
kqvm_actor_registry_t* kqvm_dap_registry(void);
void kqvm_dap_request_loop(void* arg);
const char* kqvm_dap_resolved_path(uint16_t file_index, int* found);
void kqvm_dap_respond(const kqvm_json_t* req, int success, kqvm_json_t* body, const char* message);
void kqvm_dap_on_attach(const kqvm_json_t* req);
void kqvm_dap_clear_all_bps(void);
void kqvm_dap_detach(void);
void kqvm_dap_client_gone(void);
const kqvm_rtti_table_t* kqvm_dap_rtti(void);
kqvm_type_id_t kqvm_dap_shown_type(kqvm_type_id_t type_id, uint64_t place);
kqvm_json_t* kqvm_dap_source_json(uint32_t offset, const char* path);
int kqvm_dap_source_of(uint32_t offset, const char** path, uint32_t* line, uint32_t* column);
void kqvm_dap_stop_at(kqvm_cpu_t* cpu, const char* reason, const char* text);
char* kqvm_dap_strdup(const char* s);
void kqvm_dap_text(kqvm_dap_text_t* t, const char* fmt, ...);
kqvm_cpu_t* kqvm_dap_thread_cpu(int64_t tid);
char* kqvm_dap_type_str(kqvm_type_id_t id);
int kqvm_dap_view_offset(uint32_t* out);
int kqvm_dap_view_thread(int64_t tid);
/* What a request that reads a thread answers when that thread runs native code. */
#define KQVM_DAP_RUNS_NATIVE "This thread runs native code: no frame until it reaches an instruction"
int kqvm_dap_cpu_readable(kqvm_cpu_t* cpu);
const kqvm_vm_t* kqvm_dap_vm(const kqvm_cpu_t* cpu);
int kqvm_dap_walk(kqvm_dap_frame_t* out, int max);
void kqvm_ev_free(kqvm_ev_t* v);

const char* kqvm_dap_breakpoint_decision(kqvm_cpu_t* cpu, uint32_t offset);
size_t kqvm_dap_data_hit(kqvm_cpu_t* cpu, int* hit_ids, size_t cap);
uint32_t kqvm_dap_function_body(const kqvm_function_desc_t* fn);

#endif /* KQVM_DAP_INTERNAL_H */
