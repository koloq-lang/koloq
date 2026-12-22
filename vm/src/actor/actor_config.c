/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Actors' configuration: the `.actor` TOML descriptors (vm/dev 16.9), a package's runtime/
 * descriptors and runtime.toml. The actor engine itself is in actor.c.
 */
#include "kqvm/actor.h"
#include "kqvm/actor_glue.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/debug.h"
#include "kqvm/pal.h"
#include "kqvm/timespan.h"
#include "kqvm/names.h"

/* ---- `.actor` TOML config loading (vm/dev 16.9) ----------------------------
 * A deliberately MINIMAL, hand-rolled subset parser -- not a general TOML
 * parser: a `.actor` file needs only a small, fixed part of TOML, and
 * this reads exactly that part and nothing more
 * -- `[section]` headers, `key = value` lines (a double-quoted string
 * or a bare decimal integer), `#` comments (a line of their own, or after a
 * value or a header: kqvm_toml_strip_comment), blank lines skipped.
 * Only `[actor].name`/`pool`/`call_wait_timeout`, `[supervision].strategy`/
 * `max_restarts`/`within`, and `[restart].policy`/`backoff`/
 * `initial_delay`/`max_delay` are recognized (a time key takes a duration in a
 * string, timespan.h) -- `[actor].class` is
 * the index's, and neither `[health]`/`[circuit-breaker]`/
 * `[load-balancing]` nor groups are read (those sections are accepted and
 * ignored: nothing in the runtime acts on them yet). Any other
 * key/section is silently skipped, matching a real TOML parser's own
 * forward-compatible behavior for fields it doesn't understand yet.
 */
static void kqvm_toml_trim_slice(const char** s, size_t* len) {
    while (*len > 0 && (**s == ' ' || **s == '\t' || **s == '\r')) {
        (*s)++;
        (*len)--;
    }
    while (*len > 0 && ((*s)[*len - 1] == ' ' || (*s)[*len - 1] == '\t' || (*s)[*len - 1] == '\r')) {
        (*len)--;
    }
}

/* Drops a TOML comment from a trimmed line: from the first `#` outside a
 * double-quoted string (where `\"` does not end it) to the end, then the
 * spaces before it. A line that is only a comment becomes empty, so the
 * callers skip it like a blank line. */
static void kqvm_toml_strip_comment(const char* s, size_t* len) {
    int in_string = 0;
    for (size_t i = 0; i < *len; i++) {
        char c = s[i];
        if (in_string) {
            if (c == '\\' && i + 1 < *len) {
                i++;
            } else if (c == '"') {
                in_string = 0;
            }
        } else if (c == '"') {
            in_string = 1;
        } else if (c == '#') {
            *len = i;
            break;
        }
    }
    while (*len > 0 && (s[*len - 1] == ' ' || s[*len - 1] == '\t' || s[*len - 1] == '\r')) {
        (*len)--;
    }
}

static int kqvm_toml_slice_eq(const char* s, size_t len, const char* lit) {
    size_t lit_len = strlen(lit);
    return len == lit_len && memcmp(s, lit, lit_len) == 0;
}

static long kqvm_toml_slice_to_long(const char* s, size_t len) {
    char buf[32];
    size_t n = (len < sizeof(buf) - 1) ? len : sizeof(buf) - 1;
    memcpy(buf, s, n);
    buf[n] = '\0';
    return strtol(buf, NULL, 10);
}

/* The longest time a descriptor or runtime.toml holds, in milliseconds: 2^31-1, some 24 days. */
#define KQVM_CONFIG_SPAN_MAX_MS 0x7FFFFFFFLL

/* `val`, a TOML value, as a duration in a string (`"30s"`, timespan.h) of at least `min_ms`
 * milliseconds and at most KQVM_CONFIG_SPAN_MAX_MS: 1 and `*out_ms` set, or 0. A duration below
 * one millisecond counts as 0. */
static int kqvm_config_span_ms(const char* val, size_t val_len, long min_ms, uint32_t* out_ms) {
    if (val_len < 2 || val[0] != '"' || val[val_len - 1] != '"') {
        return 0;
    }
    int64_t ns = 0;
    if (!kqvm_timespan_parse_ns(val + 1, val_len - 2, &ns)) {
        return 0;
    }
    int64_t ms = ns / 1000000;
    if (ms < (int64_t)min_ms || ms > KQVM_CONFIG_SPAN_MAX_MS) {
        return 0;
    }
    if (out_ms != NULL) {
        *out_ms = (uint32_t)ms;
    }
    return 1;
}

typedef enum {
    KQVM_TOML_SECTION_NONE,
    KQVM_TOML_SECTION_ACTOR,
    KQVM_TOML_SECTION_SUPERVISION,
    KQVM_TOML_SECTION_RESTART,
    KQVM_TOML_SECTION_MAILBOX,
    KQVM_TOML_SECTION_STREAM,
    KQVM_TOML_SECTION_OTHER
} kqvm_toml_section_t;

static void kqvm_supervision_toml_parse(const uint8_t* data, size_t size, kqvm_supervision_config_t* cfg,
                                        char** out_actor_name, size_t* out_actor_name_len) {
    kqvm_toml_section_t section = KQVM_TOML_SECTION_NONE;
    size_t i = 0;
    while (i < size) {
        size_t line_start = i;
        while (i < size && data[i] != '\n') {
            i++;
        }
        const char* line = (const char*)data + line_start;
        size_t line_len = i - line_start;
        if (i < size) {
            i++; /* skip the '\n' itself */
        }

        kqvm_toml_trim_slice(&line, &line_len);
        kqvm_toml_strip_comment(line, &line_len);
        if (line_len == 0 || line[0] == '#') {
            continue;
        }
        if (line[0] == '[' && line_len >= 2 && line[line_len - 1] == ']') {
            const char* name = line + 1;
            size_t name_len = line_len - 2;
            if (kqvm_toml_slice_eq(name, name_len, "actor")) {
                section = KQVM_TOML_SECTION_ACTOR;
            } else if (kqvm_toml_slice_eq(name, name_len, "supervision")) {
                section = KQVM_TOML_SECTION_SUPERVISION;
            } else if (kqvm_toml_slice_eq(name, name_len, "restart")) {
                section = KQVM_TOML_SECTION_RESTART;
            } else if (kqvm_toml_slice_eq(name, name_len, "mailbox")) {
                section = KQVM_TOML_SECTION_MAILBOX;
            } else if (kqvm_toml_slice_eq(name, name_len, "stream")) {
                section = KQVM_TOML_SECTION_STREAM;
            } else {
                section = KQVM_TOML_SECTION_OTHER;
            }
            continue;
        }

        const char* eq = (const char*)memchr(line, '=', line_len);
        if (eq == NULL) {
            continue;
        }
        const char* key = line;
        size_t key_len = (size_t)(eq - line);
        const char* val = eq + 1;
        size_t val_len = line_len - key_len - 1;
        kqvm_toml_trim_slice(&key, &key_len);
        kqvm_toml_trim_slice(&val, &val_len);
        if (val_len == 0) {
            continue;
        }

        int is_string = (val[0] == '"' && val_len >= 2 && val[val_len - 1] == '"');
        const char* str_val = is_string ? val + 1 : val;
        size_t str_val_len = is_string ? val_len - 2 : val_len;

        if (section == KQVM_TOML_SECTION_ACTOR) {
            if (kqvm_toml_slice_eq(key, key_len, "name") && is_string && out_actor_name != NULL) {
                char* copy = (char*)pal_alloc(str_val_len > 0 ? str_val_len : 1);
                if (copy != NULL) {
                    if (str_val_len > 0) {
                        memcpy(copy, str_val, str_val_len);
                    }
                    pal_free(*out_actor_name); /* a repeated [actor] section -- last one wins */
                    *out_actor_name = copy;
                    *out_actor_name_len = str_val_len;
                }
            } else if (kqvm_toml_slice_eq(key, key_len, "pool") && is_string && str_val_len < sizeof(cfg->pool)) {
                memcpy(cfg->pool, str_val, str_val_len);
                cfg->pool[str_val_len] = '\0';
            } else if (kqvm_toml_slice_eq(key, key_len, "call_wait_timeout")) {
                uint32_t ms = 0;
                cfg->call_wait_timeout_ms = kqvm_config_span_ms(val, val_len, 1, &ms) ? ms : 0;
            } else if (kqvm_toml_slice_eq(key, key_len, "heap_size")) {
                cfg->heap_size = (size_t)kqvm_parse_size_text(str_val, str_val_len);
            } else if (kqvm_toml_slice_eq(key, key_len, "stack_size")) {
                cfg->stack_size = (size_t)kqvm_parse_size_text(str_val, str_val_len);
            }
        } else if (section == KQVM_TOML_SECTION_SUPERVISION) {
            if (kqvm_toml_slice_eq(key, key_len, "strategy") && is_string) {
                if (kqvm_toml_slice_eq(str_val, str_val_len, "one-for-all")) {
                    cfg->strategy = KQVM_SUPERVISION_ONE_FOR_ALL;
                } else if (kqvm_toml_slice_eq(str_val, str_val_len, "rest-for-one")) {
                    cfg->strategy = KQVM_SUPERVISION_REST_FOR_ONE;
                } else {
                    cfg->strategy = KQVM_SUPERVISION_ONE_FOR_ONE;
                }
            } else if (kqvm_toml_slice_eq(key, key_len, "max_restarts") && !is_string) {
                cfg->max_restarts = (int)kqvm_toml_slice_to_long(val, val_len);
            } else if (kqvm_toml_slice_eq(key, key_len, "within")) {
                uint32_t ms = 0;
                if (kqvm_config_span_ms(val, val_len, 1, &ms)) {
                    cfg->within_ns = (uint64_t)ms * 1000000ULL;
                }
            }
        } else if (section == KQVM_TOML_SECTION_RESTART) {
            if (kqvm_toml_slice_eq(key, key_len, "policy") && is_string) {
                /* Checked when the file was indexed (kqvm_runtime_dir_read): one
                 * of the three. */
                if (kqvm_toml_slice_eq(str_val, str_val_len, "always")) {
                    cfg->restart_policy = KQVM_RESTART_ALWAYS;
                } else if (kqvm_toml_slice_eq(str_val, str_val_len, "never")) {
                    cfg->restart_policy = KQVM_RESTART_NEVER;
                } else {
                    cfg->restart_policy = KQVM_RESTART_ON_FAILURE;
                }
            } else if (kqvm_toml_slice_eq(key, key_len, "backoff") && is_string) {
                if (kqvm_toml_slice_eq(str_val, str_val_len, "linear")) {
                    cfg->backoff = KQVM_SUPERVISION_BACKOFF_LINEAR;
                } else if (kqvm_toml_slice_eq(str_val, str_val_len, "exponential")) {
                    cfg->backoff = KQVM_SUPERVISION_BACKOFF_EXPONENTIAL;
                } else {
                    cfg->backoff = KQVM_SUPERVISION_BACKOFF_NONE;
                }
            } else if (kqvm_toml_slice_eq(key, key_len, "initial_delay")) {
                uint32_t ms = 0;
                if (kqvm_config_span_ms(val, val_len, 0, &ms)) {
                    cfg->initial_delay_ms = ms;
                }
            } else if (kqvm_toml_slice_eq(key, key_len, "max_delay")) {
                uint32_t ms = 0;
                if (kqvm_config_span_ms(val, val_len, 0, &ms)) {
                    cfg->max_delay_ms = ms;
                }
            }
        } else if (section == KQVM_TOML_SECTION_MAILBOX) {
            /* Checked when the file was indexed (kqvm_runtime_dir_read). */
            if (kqvm_toml_slice_eq(key, key_len, "limit") && !is_string) {
                cfg->mailbox_limit = (uint32_t)kqvm_toml_slice_to_long(val, val_len);
            } else if (kqvm_toml_slice_eq(key, key_len, "when_full") && is_string) {
                if (kqvm_toml_slice_eq(str_val, str_val_len, "wait")) {
                    cfg->when_full = KQVM_MAILBOX_WAIT;
                } else if (kqvm_toml_slice_eq(str_val, str_val_len, "drop-oldest")) {
                    cfg->when_full = KQVM_MAILBOX_DROP_OLDEST;
                } else {
                    cfg->when_full = KQVM_MAILBOX_REJECT;
                }
            } else if (kqvm_toml_slice_eq(key, key_len, "expired") && is_string) {
                cfg->expired_drop = kqvm_toml_slice_eq(str_val, str_val_len, "drop") ? 1 : 0;
            }
        } else if (section == KQVM_TOML_SECTION_STREAM) {
            /* Checked when the file was indexed (kqvm_runtime_dir_read). */
            if (kqvm_toml_slice_eq(key, key_len, "credits") && !is_string) {
                cfg->stream_credits = (uint32_t)kqvm_toml_slice_to_long(val, val_len);
            } else if (kqvm_toml_slice_eq(key, key_len, "when_full") && is_string) {
                cfg->stream_drop_oldest = kqvm_toml_slice_eq(str_val, str_val_len, "drop-oldest");
            }
        }
    }
}

/* ---- runtime/ descriptors -------------------------------------------------
 *
 * A `.actor` file's identity is its [actor].class, the class qualified as in
 * the code ("Worker", "workers.Listener"), brought to the VM's type name by
 * replacing every '.' by '_'; its file name is only a convention. Each
 * directory is indexed once -- its entries in byte order of their names, an
 * `.actor` file or a sub-directory one level down (a package's) whose `.actor`
 * files come in its place -- and searched in order: KOLOQ_RUNTIME_DIR (the deployment's
 * replacements), then <the program's directory>/runtime. Nothing else: no
 * ./supervision, no KOLOQ_SUPERVISION_DIR. Its checks and messages are part of
 * the tool contract: tests match them character for character. */

static char g_program_dir[4096];
/* The program's name: its file name without the extension (`app.kqx` -> `app`),
 * the directory of runtime/ that holds its runtime.toml. */
static char g_program_name[256];

void kqvm_actor_set_program_path(const char* path) {
    g_program_dir[0] = '\0';
    g_program_name[0] = '\0';
    if (path == NULL || path[0] == '\0') {
        return;
    }
    char full[4096];
    if (path[0] == '/' || (path[0] != '\0' && path[1] == ':')) {
        snprintf(full, sizeof(full), "%s", path);
    } else {
        char cwd[2048];
        if (!pal_cwd(cwd, sizeof(cwd))) {
            return;
        }
        snprintf(full, sizeof(full), "%s%s%s", cwd, pal_path_separator(), path);
    }
    /* os.path.abspath: "." components dropped, ".." resolved */
    char out[4096];
    size_t o = 0;
    const char* sep = pal_path_separator();
    size_t i = 0, n = strlen(full);
    if (n > 0 && (full[0] == '/' || full[0] == '\\')) {
        out[o++] = full[0];
        i = 1;
    }
    while (i < n) {
        size_t j = i;
        while (j < n && full[j] != '/' && full[j] != '\\') {
            j++;
        }
        size_t len = j - i;
        if (len == 0 || (len == 1 && full[i] == '.')) {
            /* skip */
        } else if (len == 2 && full[i] == '.' && full[i + 1] == '.') {
            while (o > 1 && out[o - 1] != '/' && out[o - 1] != '\\') {
                o--;
            }
            if (o > 1) {
                o--;
            }
        } else {
            if (o > 0 && out[o - 1] != '/' && out[o - 1] != '\\') {
                out[o++] = sep[0];
            }
            if (o + len >= sizeof(out)) {
                return;
            }
            memcpy(out + o, full + i, len);
            o += len;
        }
        i = j + 1;
    }
    out[o] = '\0';
    /* the name: the last component, up to its last '.' */
    {
        size_t base = o;
        while (base > 0 && out[base - 1] != '/' && out[base - 1] != '\\') {
            base--;
        }
        size_t end = o;
        for (size_t k = o; k > base; k--) {
            if (out[k - 1] == '.') {
                end = k - 1;
                break;
            }
        }
        if (end - base < sizeof(g_program_name)) {
            memcpy(g_program_name, out + base, end - base);
            g_program_name[end - base] = '\0';
        }
    }
    /* the directory: everything before the last separator */
    while (o > 0 && out[o - 1] != '/' && out[o - 1] != '\\') {
        o--;
    }
    if (o > 1) {
        o--; /* the separator itself, unless it is the root */
    }
    out[o] = '\0';
    snprintf(g_program_dir, sizeof(g_program_dir), "%s", out);
}

typedef struct {
    char* key;   /* the VM type name */
    char* cls;   /* [actor].class as written */
    char* path;
    uint8_t* data;
    size_t size;
} kqvm_runtime_dir_entry_t;

typedef struct {
    char* dir;
    kqvm_runtime_dir_entry_t* entries;
    size_t count;
    char** conflict_keys;
    char** conflict_msgs;
    size_t conflict_count;
    char* error;
} kqvm_runtime_dir_index_t;

static kqvm_runtime_dir_index_t* g_runtime_dir_indexes = NULL;
static size_t g_runtime_dir_index_count = 0;

static char* kqvm_runtime_dir_strdup(const char* s, size_t len) {
    char* out = (char*)pal_alloc(len + 1);
    if (out != NULL) {
        if (len > 0) {
            memcpy(out, s, len);
        }
        out[len] = '\0';
    }
    return out;
}

static char* kqvm_runtime_dir_format(const char* fmt, const char* a, const char* b, const char* c) {
    size_t need = strlen(fmt) + strlen(a) + (b ? strlen(b) : 0) + (c ? strlen(c) : 0) + 32;
    char* out = (char*)pal_alloc(need);
    if (out != NULL) {
        snprintf(out, need, fmt, a, b ? b : "", c ? c : "");
    }
    return out;
}

static int kqvm_runtime_dir_cmp(const void* x, const void* y) {
    return strcmp(*(const char* const*)x, *(const char* const*)y);
}

/* The names of `dir`'s entries, sorted by strcmp (byte order), so the load order is stable. */
static char** kqvm_runtime_dir_list(const char* dir, size_t* out_count) {
    *out_count = 0;
    pal_dir_t* d = pal_dir_open(dir);
    if (d == NULL) {
        return NULL;
    }
    char** names = NULL;
    size_t count = 0, cap = 0;
    const char* name;
    while ((name = pal_dir_next(d)) != NULL) {
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        if (count == cap) {
            size_t ncap = cap == 0 ? 16 : cap * 2;
            char** grown = (char**)pal_alloc(sizeof(char*) * ncap);
            if (grown == NULL) {
                break;
            }
            if (names != NULL) {
                memcpy(grown, names, sizeof(char*) * count);
                pal_free(names);
            }
            names = grown;
            cap = ncap;
        }
        names[count++] = kqvm_runtime_dir_strdup(name, strlen(name));
    }
    pal_dir_close(d);
    if (count > 1) {
        qsort(names, count, sizeof(char*), kqvm_runtime_dir_cmp);
    }
    *out_count = count;
    return names;
}

static void kqvm_runtime_dir_free_names(char** names, size_t count) {
    for (size_t i = 0; i < count; i++) {
        pal_free(names[i]);
    }
    pal_free(names);
}

static int kqvm_runtime_dir_ends_with_actor(const char* name) {
    size_t n = strlen(name);
    return n > 6 && strcmp(name + n - 6, ".actor") == 0;
}

static char* kqvm_runtime_dir_join(const char* a, const char* b) {
    return kqvm_runtime_dir_format("%s%s%s", a, pal_path_separator(), b);
}

static int kqvm_runtime_dir_is_file(const char* path) {
    pal_file_info_t info;
    return pal_file_info(path, 1, &info) && info.type == PAL_FILE_TYPE_FILE;
}

static int kqvm_runtime_dir_is_dir(const char* path) {
    pal_file_info_t info;
    return pal_file_info(path, 1, &info) && info.type == PAL_FILE_TYPE_DIRECTORY;
}

/* The keys of a descriptor the VM reads, and the values each accepts. A value
 * of the wrong type or out of range makes the descriptor unusable, as
 * runtime.toml is read strictly (tools specification, runtime-config 2.2):
 * a deployment's typo must not supervise an actor on a
 * default in silence. Other keys and sections are ignored, so that a
 * descriptor written for a later version still loads. */
typedef enum {
    KQVM_DESC_STRING,
    KQVM_DESC_POOL,
    KQVM_DESC_INT,
    KQVM_DESC_CHOICE,
    KQVM_DESC_SIZE,
    KQVM_DESC_SPAN,   /* a duration in a string, of at least `min` milliseconds */
    KQVM_DESC_RENAMED /* a name a time key no longer has: always refused, `expected` says the new one */
} kqvm_desc_value_kind_t;

typedef struct {
    const char* section;
    const char* key;
    kqvm_desc_value_kind_t kind;
    long min;               /* KQVM_DESC_INT: the smallest value; the largest is 2^31-1. KQVM_DESC_SPAN: in ms */
    const char* choices[3]; /* KQVM_DESC_CHOICE; KQVM_DESC_RENAMED: choices[0] is the key's new name */
    const char* expected;   /* the end of the message: "<section>.<key> must be <expected>" */
} kqvm_desc_key_t;

/* What a time key takes, and what its old name says. */
#define KQVM_DESC_SPAN_TEXT(least) "a duration in a string, from " least " to 24day 20h 31min 23s 647ms (\"30s\", \"1min 30s\")"
#define KQVM_DESC_RENAMED_TEXT(name, example) "renamed: write `" name " = \"" example "\"`, a duration in a string"

static const kqvm_desc_key_t g_desc_keys[] = {
    {"actor", "name", KQVM_DESC_STRING, 0, {NULL}, "a string"},
    {"actor", "pool", KQVM_DESC_POOL, 0, {NULL}, "a pool name (1 to 64 letters, digits, '_' or '-')"},
    {"actor", "call_wait_timeout", KQVM_DESC_SPAN, 1, {NULL}, KQVM_DESC_SPAN_TEXT("1ms")},
    {"actor", "call_wait_timeout_ms", KQVM_DESC_RENAMED, 0, {"call_wait_timeout"}, KQVM_DESC_RENAMED_TEXT("call_wait_timeout", "30s")},
    {"actor", "heap_size", KQVM_DESC_SIZE, 0, {NULL}, "a size in a string, as `kqvm --heap-size` takes it (`heap_size = \"64M\"`, \"3G\"), or a number of bytes"},
    {"actor", "stack_size", KQVM_DESC_SIZE, 0, {NULL}, "a size in a string, as `kqvm --stack-size` takes it (`stack_size = \"256K\"`), or a number of bytes"},
    {"supervision", "strategy", KQVM_DESC_CHOICE, 0, {"one-for-one", "one-for-all", "rest-for-one"},
     "\"one-for-one\", \"one-for-all\" or \"rest-for-one\""},
    {"supervision", "max_restarts", KQVM_DESC_INT, 0, {NULL}, "an integer from 0 to 2147483647"},
    {"supervision", "within", KQVM_DESC_SPAN, 1, {NULL}, KQVM_DESC_SPAN_TEXT("1ms")},
    {"supervision", "within_seconds", KQVM_DESC_RENAMED, 0, {"within"}, KQVM_DESC_RENAMED_TEXT("within", "1min")},
    {"restart", "policy", KQVM_DESC_CHOICE, 0, {"always", "on-failure", "never"},
     "\"always\", \"on-failure\" or \"never\""},
    {"restart", "backoff", KQVM_DESC_CHOICE, 0, {"none", "linear", "exponential"},
     "\"none\", \"linear\" or \"exponential\""},
    {"restart", "initial_delay", KQVM_DESC_SPAN, 0, {NULL}, KQVM_DESC_SPAN_TEXT("0s")},
    {"restart", "initial_delay_ms", KQVM_DESC_RENAMED, 0, {"initial_delay"}, KQVM_DESC_RENAMED_TEXT("initial_delay", "500ms")},
    {"restart", "max_delay", KQVM_DESC_SPAN, 0, {NULL}, KQVM_DESC_SPAN_TEXT("0s")},
    {"restart", "max_delay_ms", KQVM_DESC_RENAMED, 0, {"max_delay"}, KQVM_DESC_RENAMED_TEXT("max_delay", "30s")},
    {"mailbox", "limit", KQVM_DESC_INT, 1, {NULL}, "an integer from 1 to 2147483647"},
    {"mailbox", "when_full", KQVM_DESC_CHOICE, 0, {"reject", "wait", "drop-oldest"},
     "\"reject\", \"wait\" or \"drop-oldest\""},
    {"mailbox", "expired", KQVM_DESC_CHOICE, 0, {"run", "drop"}, "\"run\" or \"drop\""},
    {"stream", "credits", KQVM_DESC_INT, 1, {NULL}, "an integer from 1 to 2147483647"},
    {"stream", "when_full", KQVM_DESC_CHOICE, 0, {"wait", "drop-oldest"}, "\"wait\" or \"drop-oldest\""},
};

/* A decimal integer, digits only, within [min, 2^31-1]. */
static int kqvm_desc_int_ok(const char* v, size_t len, long min) {
    if (len == 0 || len > 10) {
        return 0;
    }
    long n = 0;
    for (size_t i = 0; i < len; i++) {
        if (v[i] < '0' || v[i] > '9') {
            return 0;
        }
        n = n * 10 + (v[i] - '0');
    }
    return n >= min && n <= 0x7FFFFFFFL;
}

/* The rule `section.key` must follow, or NULL when the VM does not read it. */
static const kqvm_desc_key_t* kqvm_desc_key(const char* section, size_t section_len, const char* key, size_t key_len) {
    for (size_t i = 0; i < sizeof(g_desc_keys) / sizeof(g_desc_keys[0]); i++) {
        if (kqvm_toml_slice_eq(section, section_len, g_desc_keys[i].section) &&
            kqvm_toml_slice_eq(key, key_len, g_desc_keys[i].key)) {
            return &g_desc_keys[i];
        }
    }
    return NULL;
}

uint64_t kqvm_parse_size_text(const char* s, size_t len) {
    char buf[64];
    if (len == 0 || len >= sizeof(buf)) {
        return 0;
    }
    memcpy(buf, s, len);
    buf[len] = '\0';
    const char* p = buf;
    while (*p == ' ' || *p == '\t') p++;
    if (!((*p >= '0' && *p <= '9') || *p == '.')) {
        return 0;
    }
    char* end;
    double value = strtod(p, &end);
    if (end == p || value <= 0) {
        return 0;
    }
    while (*end == ' ' || *end == '\t') end++;
    uint64_t multiplier = 1;
    switch (*end) {
        case 'k': case 'K': multiplier = 1024ull; end++; break;
        case 'm': case 'M': multiplier = 1024ull * 1024ull; end++; break;
        case 'g': case 'G': multiplier = 1024ull * 1024ull * 1024ull; end++; break;
        default: break;
    }
    if (*end == 'b' || *end == 'B') end++;
    while (*end == ' ' || *end == '\t') end++;
    if (*end != '\0') {
        return 0;
    }
    return (uint64_t)(value * (double)multiplier);
}

/* 1 when `val` (trimmed, comment removed) is a value `rule` accepts. */
static int kqvm_desc_value_ok(const kqvm_desc_key_t* rule, const char* val, size_t val_len) {
    int is_string = val_len >= 2 && val[0] == '"' && val[val_len - 1] == '"';
    const char* s = val + 1;
    size_t n = is_string ? val_len - 2 : 0;
    switch (rule->kind) {
        case KQVM_DESC_STRING: return is_string;
        case KQVM_DESC_POOL:
            if (!is_string || n == 0 || n > 64) {
                return 0;
            }
            for (size_t i = 0; i < n; i++) {
                char c = s[i];
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                      c == '-')) {
                    return 0;
                }
            }
            return 1;
        case KQVM_DESC_INT: return kqvm_desc_int_ok(val, val_len, rule->min);
        case KQVM_DESC_SPAN: return kqvm_config_span_ms(val, val_len, rule->min, NULL);
        case KQVM_DESC_RENAMED: return 0;
        case KQVM_DESC_SIZE:
            if (is_string) {
                return kqvm_parse_size_text(s, n) != 0;
            }
            /* outside a string, a decimal integer only (a number of bytes): `64M` bare is no value (runtime-config.md, section 1) */
            for (size_t i = 0; i < val_len; i++) {
                if (val[i] < '0' || val[i] > '9') {
                    return 0;
                }
            }
            return kqvm_parse_size_text(val, val_len) != 0;
        case KQVM_DESC_CHOICE:
            /* a rule of two choices leaves the third NULL */
            for (size_t i = 0; is_string && i < 3 && rule->choices[i] != NULL; i++) {
                if (kqvm_toml_slice_eq(s, n, rule->choices[i])) {
                    return 1;
                }
            }
            return 0;
    }
    return 0;
}

/* Reads and checks `path`: fills the entry (key, cls, data) or returns the error. */
static char* kqvm_runtime_dir_read(const char* path, kqvm_runtime_dir_entry_t* e) {
    uint8_t* data = NULL;
    size_t size = 0;
    if (!pal_read_file(path, &data, &size)) {
        return kqvm_runtime_dir_format("%s: cannot be read", path, NULL, NULL);
    }
    /* Every line: blank, a comment, a [section] or a key = value (any other
     * line is an error); [actor].class a non-empty string. */
    int in_actor = 0;
    const char* section = "";
    size_t section_len = 0;
    char* value_error = NULL; /* reported after the line checks: a malformed line wins */
    const char* cls = NULL;
    size_t cls_len = 0;
    size_t i = 0, number = 0;
    while (i < size) {
        size_t start = i;
        while (i < size && data[i] != '\n') {
            i++;
        }
        const char* line = (const char*)data + start;
        size_t len = i - start;
        if (i < size) {
            i++;
        }
        number++;
        kqvm_toml_trim_slice(&line, &len);
        kqvm_toml_strip_comment(line, &len);
        if (len == 0 || line[0] == '#') {
            continue;
        }
        if (line[0] == '[' && line[len - 1] == ']' && len > 2) {
            in_actor = kqvm_toml_slice_eq(line + 1, len - 2, "actor");
            section = line + 1;
            section_len = len - 2;
            continue;
        }
        const char* eq = (const char*)memchr(line, '=', len);
        const char* key = line;
        size_t key_len = eq ? (size_t)(eq - line) : 0;
        const char* val = eq ? eq + 1 : NULL;
        size_t val_len = eq ? len - key_len - 1 : 0;
        if (eq) {
            kqvm_toml_trim_slice(&key, &key_len);
            kqvm_toml_trim_slice(&val, &val_len);
        }
        if (eq == NULL || key_len == 0 || val_len == 0) {
            char num[24];
            snprintf(num, sizeof(num), "%zu", number);
            char* text = kqvm_runtime_dir_strdup(line, len);
            char* msg = kqvm_runtime_dir_format("%s: line %s is not 'key = value' nor a [section]: %s", path, num, text);
            pal_free(text);
            pal_free(data);
            pal_free(value_error);
            return msg;
        }
        const kqvm_desc_key_t* rule = kqvm_desc_key(section, section_len, key, key_len);
        if (rule != NULL && value_error == NULL && !kqvm_desc_value_ok(rule, val, val_len)) {
            char num[24];
            snprintf(num, sizeof(num), "%zu", number);
            char* text = kqvm_runtime_dir_strdup(line, len);
            char* where = kqvm_runtime_dir_format("[%s].%s must be %s", rule->section, rule->key, rule->expected);
            value_error = kqvm_runtime_dir_format("%s: line %s: %s", path, num, where);
            char* full = kqvm_runtime_dir_format("%s: %s", value_error, text, NULL);
            pal_free(value_error);
            value_error = full;
            pal_free(where);
            pal_free(text);
        }
        if (in_actor && kqvm_toml_slice_eq(key, key_len, "class") && val[0] == '"' && val_len >= 2 &&
            val[val_len - 1] == '"') {
            cls = val + 1;
            cls_len = val_len - 2;
        }
    }
    /* The class name, trimmed of spaces and tabs at both ends */
    while (cls != NULL && cls_len > 0 && (cls[0] == ' ' || cls[0] == '\t')) {
        cls++;
        cls_len--;
    }
    while (cls != NULL && cls_len > 0 && (cls[cls_len - 1] == ' ' || cls[cls_len - 1] == '\t')) {
        cls_len--;
    }
    if (value_error != NULL) {
        pal_free(data);
        return value_error;
    }
    if (cls == NULL || cls_len == 0) {
        pal_free(data);
        return kqvm_runtime_dir_format("%s: [actor].class is missing", path, NULL, NULL);
    }
    e->cls = kqvm_runtime_dir_strdup(cls, cls_len);
    e->key = kqvm_runtime_dir_strdup(cls, cls_len);
    for (size_t k = 0; e->key != NULL && k < cls_len; k++) {
        if (e->key[k] == '.') {
            e->key[k] = '_';
        }
    }
    e->path = kqvm_runtime_dir_strdup(path, strlen(path));
    e->data = data;
    e->size = size;
    return NULL;
}

/* The index of `dir`, built on first use (under the registry's mutex). */
static kqvm_runtime_dir_index_t* kqvm_runtime_dir_index(const char* dir) {
    for (size_t i = 0; i < g_runtime_dir_index_count; i++) {
        if (strcmp(g_runtime_dir_indexes[i].dir, dir) == 0) {
            return &g_runtime_dir_indexes[i];
        }
    }
    kqvm_runtime_dir_index_t* grown =
        (kqvm_runtime_dir_index_t*)pal_alloc(sizeof(kqvm_runtime_dir_index_t) * (g_runtime_dir_index_count + 1));
    if (grown == NULL) {
        return NULL;
    }
    if (g_runtime_dir_indexes != NULL) {
        memcpy(grown, g_runtime_dir_indexes, sizeof(kqvm_runtime_dir_index_t) * g_runtime_dir_index_count);
        pal_free(g_runtime_dir_indexes);
    }
    g_runtime_dir_indexes = grown;
    kqvm_runtime_dir_index_t* idx = &g_runtime_dir_indexes[g_runtime_dir_index_count++];
    memset(idx, 0, sizeof(*idx));
    idx->dir = kqvm_runtime_dir_strdup(dir, strlen(dir));

    /* The files: the entries in sorted order, dir/<name>.actor or the sorted dir/<sub>/<name>.actor in <sub>'s place */
    char** paths = NULL;
    size_t path_count = 0, path_cap = 0;
    size_t top_count = 0;
    char** top = kqvm_runtime_dir_list(dir, &top_count);
    for (size_t t = 0; t < top_count; t++) {
        char* full = kqvm_runtime_dir_join(dir, top[t]);
        char* single = NULL;
        char** add = NULL;
        size_t add_count = 0;
        if (kqvm_runtime_dir_ends_with_actor(top[t]) && kqvm_runtime_dir_is_file(full)) {
            single = full; /* the list takes it */
            full = NULL;
            add = &single;
            add_count = 1;
        } else if (top[t][0] != '.' && kqvm_runtime_dir_is_dir(full)) {
            size_t sub_count = 0;
            char** subs = kqvm_runtime_dir_list(full, &sub_count);
            for (size_t u = 0; u < sub_count; u++) {
                char* sub_path = kqvm_runtime_dir_join(full, subs[u]);
                if (kqvm_runtime_dir_ends_with_actor(subs[u]) && kqvm_runtime_dir_is_file(sub_path)) {
                    if (path_count == path_cap) {
                        size_t ncap = path_cap == 0 ? 16 : path_cap * 2;
                        char** g = (char**)pal_alloc(sizeof(char*) * ncap);
                        if (g != NULL && paths != NULL) {
                            memcpy(g, paths, sizeof(char*) * path_count);
                            pal_free(paths);
                        }
                        paths = g;
                        path_cap = ncap;
                    }
                    paths[path_count++] = sub_path;
                } else {
                    pal_free(sub_path);
                }
            }
            kqvm_runtime_dir_free_names(subs, sub_count);
        }
        for (size_t k = 0; k < add_count; k++) {
            if (path_count == path_cap) {
                size_t ncap = path_cap == 0 ? 16 : path_cap * 2;
                char** g = (char**)pal_alloc(sizeof(char*) * ncap);
                if (g != NULL && paths != NULL) {
                    memcpy(g, paths, sizeof(char*) * path_count);
                    pal_free(paths);
                }
                paths = g;
                path_cap = ncap;
            }
            paths[path_count++] = add[k];
        }
        pal_free(full);
    }
    kqvm_runtime_dir_free_names(top, top_count);

    idx->entries = (kqvm_runtime_dir_entry_t*)pal_alloc(sizeof(kqvm_runtime_dir_entry_t) * (path_count > 0 ? path_count : 1));
    idx->conflict_keys = (char**)pal_alloc(sizeof(char*) * (path_count > 0 ? path_count : 1));
    idx->conflict_msgs = (char**)pal_alloc(sizeof(char*) * (path_count > 0 ? path_count : 1));
    for (size_t p = 0; p < path_count; p++) {
        if (idx->error == NULL) {
            kqvm_runtime_dir_entry_t e;
            memset(&e, 0, sizeof(e));
            char* err = kqvm_runtime_dir_read(paths[p], &e);
            if (err != NULL) {
                idx->error = err;
            } else {
                size_t found = (size_t)-1;
                for (size_t q = 0; q < idx->count; q++) {
                    if (strcmp(idx->entries[q].key, e.key) == 0) {
                        found = q;
                        break;
                    }
                }
                if (found != (size_t)-1) {
                    int known = 0;
                    for (size_t c = 0; c < idx->conflict_count; c++) {
                        if (strcmp(idx->conflict_keys[c], e.key) == 0) {
                            pal_free(idx->conflict_msgs[c]);
                            idx->conflict_msgs[c] = NULL;
                            known = 1;
                            idx->conflict_msgs[c] = kqvm_runtime_dir_format("class '%s' is declared twice: %s and %s",
                                                                          e.cls, idx->entries[found].path, e.path);
                        }
                    }
                    if (!known) {
                        idx->conflict_keys[idx->conflict_count] = kqvm_runtime_dir_strdup(e.key, strlen(e.key));
                        idx->conflict_msgs[idx->conflict_count++] = kqvm_runtime_dir_format(
                            "class '%s' is declared twice: %s and %s", e.cls, idx->entries[found].path, e.path);
                    }
                    pal_free(e.key);
                    pal_free(e.cls);
                    pal_free(e.path);
                    pal_free(e.data);
                } else {
                    idx->entries[idx->count++] = e;
                }
            }
        }
        pal_free(paths[p]);
    }
    pal_free(paths);
    return idx;
}

void kqvm_actor_runtime_dir_reset(void) {
    for (size_t i = 0; i < g_runtime_dir_index_count; i++) {
        kqvm_runtime_dir_index_t* idx = &g_runtime_dir_indexes[i];
        for (size_t e = 0; e < idx->count; e++) {
            pal_free(idx->entries[e].key);
            pal_free(idx->entries[e].cls);
            pal_free(idx->entries[e].path);
            pal_free(idx->entries[e].data);
        }
        for (size_t c = 0; c < idx->conflict_count; c++) {
            pal_free(idx->conflict_keys[c]);
            pal_free(idx->conflict_msgs[c]);
        }
        pal_free(idx->entries);
        pal_free(idx->conflict_keys);
        pal_free(idx->conflict_msgs);
        pal_free(idx->error);
        pal_free(idx->dir);
    }
    pal_free(g_runtime_dir_indexes);
    g_runtime_dir_indexes = NULL;
    g_runtime_dir_index_count = 0;
}

/* The descriptor of `key` (the VM type name), or NULL; *out_error is set (a
 * caller-owned message) when a searched descriptor cannot be used. */
static kqvm_runtime_dir_entry_t* kqvm_runtime_dir_find(const char* key, char** out_error) {
    *out_error = NULL;
    char replacements[4096];
    replacements[0] = '\0';
    char* env_value = kqvm_names_env_get("RUNTIME_DIR");
    if (env_value != NULL && env_value[0] != '\0' && strlen(env_value) < sizeof(replacements)) {
        memcpy(replacements, env_value, strlen(env_value) + 1);
    }
    pal_free(env_value);
    char shipped[4096];
    shipped[0] = '\0';
    if (g_program_dir[0] != '\0') {
        int n = snprintf(shipped, sizeof(shipped), "%s%sruntime", g_program_dir, pal_path_separator());
        if (n < 0 || (size_t)n >= sizeof(shipped)) {
            shipped[0] = '\0'; /* a truncated path would name another directory */
        }
    }
    const char* dirs[2] = { replacements, shipped };
    for (int d = 0; d < 2; d++) {
        if (dirs[d][0] == '\0' || !kqvm_runtime_dir_is_dir(dirs[d])) {
            continue;
        }
        kqvm_runtime_dir_index_t* idx = kqvm_runtime_dir_index(dirs[d]);
        if (idx == NULL) {
            continue;
        }
        if (idx->error != NULL) {
            *out_error = kqvm_runtime_dir_strdup(idx->error, strlen(idx->error));
            return NULL;
        }
        for (size_t c = 0; c < idx->conflict_count; c++) {
            if (strcmp(idx->conflict_keys[c], key) == 0) {
                *out_error = kqvm_runtime_dir_strdup(idx->conflict_msgs[c], strlen(idx->conflict_msgs[c]));
                return NULL;
            }
        }
        for (size_t e = 0; e < idx->count; e++) {
            if (strcmp(idx->entries[e].key, key) == 0) {
                return &idx->entries[e];
            }
        }
    }
    return NULL;
}

/* ---- runtime.toml ----------------------------------------------------------
 *
 * Read once, at start (main.c), from KOLOQ_RUNTIME_CONFIG, else <the
 * program's directory>/runtime/<the program's name>/runtime.toml (where
 * koloq build puts the application's own, beside its .actor files: several
 * programs of a workspace share one directory); neither = every default. Strict, unlike
 * a .actor's other keys: a deployment file with a typo must not start a VM
 * on the defaults in silence. Its checks and messages are part of the
 * tool contract: tests match them character for character. */

#define KQVM_RUNTIME_MAX_POOLS 32
#define KQVM_RUNTIME_MAX_POOL_NAME 64

typedef struct {
    char name[KQVM_RUNTIME_MAX_POOL_NAME + 1];
    size_t threads;
} kqvm_runtime_pool_t;

static struct {
    uint32_t call_wait_timeout_ms;
    uint32_t remote_timeout_ms;          /* [runtime].remote_timeout; 0: not given */
    uint32_t heartbeat_ms;               /* [membership].heartbeat; 0: not given */
    uint32_t retired_after_ms;           /* [membership].retired_after; 0: not given */
    int call_timeouts_disabled;
    kqvm_runtime_pool_t pools[KQVM_RUNTIME_MAX_POOLS];
    size_t pool_count;
} g_runtime_config;

static char* kqvm_runtime_line_error(const char* path, size_t number, const char* fmt, const char* a,
                                    const char* b) {
    char num[24];
    snprintf(num, sizeof(num), "%zu", number);
    char* detail = kqvm_runtime_dir_format(fmt, a, b, NULL);
    char* msg = kqvm_runtime_dir_format("%s: line %s: %s", path, num, detail != NULL ? detail : "");
    pal_free(detail);
    return msg;
}

/* A TOML bare key: letters, digits, '_' and '-'. */
static int kqvm_runtime_is_bare_key(const char* s, size_t len) {
    if (len == 0 || len > KQVM_RUNTIME_MAX_POOL_NAME) {
        return 0;
    }
    for (size_t k = 0; k < len; k++) {
        char c = s[k];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return 0;
        }
    }
    return 1;
}

/* Digits only, 1 .. 2^31 - 1. */
static int kqvm_runtime_positive_int(const char* s, size_t len, uint32_t* out) {
    if (len == 0 || len > 10) {
        return 0;
    }
    uint64_t v = 0;
    for (size_t k = 0; k < len; k++) {
        if (s[k] < '0' || s[k] > '9') {
            return 0;
        }
        v = v * 10 + (uint64_t)(s[k] - '0');
    }
    if (v == 0 || v > 0x7FFFFFFFULL) {
        return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

static char* kqvm_runtime_config_parse(const char* path, const uint8_t* data, size_t size) {
    /* The section being read: none yet, [runtime], or one pool (its index). */
    enum { SECTION_NONE, SECTION_RUNTIME, SECTION_POOL, SECTION_MEMBERSHIP } section = SECTION_NONE;
    size_t pool = 0;
    char section_name[KQVM_RUNTIME_MAX_POOL_NAME + 32] = "";
    size_t i = 0, number = 0;
    while (i < size) {
        size_t start = i;
        while (i < size && data[i] != '\n') {
            i++;
        }
        const char* line = (const char*)data + start;
        size_t len = i - start;
        if (i < size) {
            i++;
        }
        number++;
        kqvm_toml_trim_slice(&line, &len);
        kqvm_toml_strip_comment(line, &len);
        if (len == 0 || line[0] == '#') {
            continue;
        }
        char* text = kqvm_runtime_dir_strdup(line, len);
        if (text == NULL) {
            return kqvm_runtime_dir_format("%s: cannot be read", path, NULL, NULL);
        }
        if (line[0] == '[' && line[len - 1] == ']' && len > 2) {
            const char* name = line + 1;
            size_t name_len = len - 2;
            kqvm_toml_trim_slice(&name, &name_len);
            static const char pools_prefix[] = "runtime.pools.";
            size_t prefix_len = sizeof(pools_prefix) - 1;
            if (kqvm_toml_slice_eq(name, name_len, "runtime")) {
                section = SECTION_RUNTIME;
            } else if (kqvm_toml_slice_eq(name, name_len, "membership")) {
                section = SECTION_MEMBERSHIP;
            } else if (name_len > prefix_len && memcmp(name, pools_prefix, prefix_len) == 0 &&
                       kqvm_runtime_is_bare_key(name + prefix_len, name_len - prefix_len)) {
                const char* pool_name = name + prefix_len;
                size_t pool_name_len = name_len - prefix_len;
                size_t p = 0;
                while (p < g_runtime_config.pool_count &&
                       !kqvm_toml_slice_eq(pool_name, pool_name_len, g_runtime_config.pools[p].name)) {
                    p++;
                }
                if (p == g_runtime_config.pool_count) {
                    if (p == KQVM_RUNTIME_MAX_POOLS) {
                        char* msg = kqvm_runtime_line_error(path, number, "more than 32 pools: %s", text, NULL);
                        pal_free(text);
                        return msg;
                    }
                    memcpy(g_runtime_config.pools[p].name, pool_name, pool_name_len);
                    g_runtime_config.pools[p].name[pool_name_len] = '\0';
                    g_runtime_config.pools[p].threads = 0;
                    g_runtime_config.pool_count++;
                }
                section = SECTION_POOL;
                pool = p;
            } else {
                char* msg = kqvm_runtime_line_error(path, number, "unknown section %s", text, NULL);
                pal_free(text);
                return msg;
            }
            snprintf(section_name, sizeof(section_name), "%.*s", (int)name_len, name);
            pal_free(text);
            continue;
        }
        const char* eq = (const char*)memchr(line, '=', len);
        const char* key = line;
        size_t key_len = eq ? (size_t)(eq - line) : 0;
        const char* val = eq ? eq + 1 : NULL;
        size_t val_len = eq ? len - key_len - 1 : 0;
        if (eq) {
            kqvm_toml_trim_slice(&key, &key_len);
            kqvm_toml_trim_slice(&val, &val_len);
        }
        if (eq == NULL || key_len == 0 || val_len == 0) {
            char num[24];
            snprintf(num, sizeof(num), "%zu", number);
            char* msg = kqvm_runtime_dir_format("%s: line %s is not 'key = value' nor a [section]: %s", path, num, text);
            pal_free(text);
            return msg;
        }
        char* key_text = kqvm_runtime_dir_strdup(key, key_len);
        char* msg = NULL;
        uint32_t value = 0;
        if (section == SECTION_NONE) {
            msg = kqvm_runtime_line_error(path, number, "'%s' is outside any section", key_text, NULL);
        } else if (section == SECTION_RUNTIME && kqvm_toml_slice_eq(key, key_len, "call_wait_timeout")) {
            if (kqvm_config_span_ms(val, val_len, 1, &value)) {
                g_runtime_config.call_wait_timeout_ms = value;
            } else {
                msg = kqvm_runtime_line_error(path, number, "%s must be " KQVM_DESC_SPAN_TEXT("1ms") ": %s", key_text, text);
            }
        } else if (section == SECTION_RUNTIME && kqvm_toml_slice_eq(key, key_len, "remote_timeout")) {
            if (kqvm_config_span_ms(val, val_len, 1, &value)) {
                g_runtime_config.remote_timeout_ms = value;
            } else {
                msg = kqvm_runtime_line_error(path, number, "%s must be " KQVM_DESC_SPAN_TEXT("1ms") ": %s", key_text, text);
            }
        } else if (section == SECTION_MEMBERSHIP && (kqvm_toml_slice_eq(key, key_len, "heartbeat") ||
                                                  kqvm_toml_slice_eq(key, key_len, "retired_after"))) {
            if (kqvm_config_span_ms(val, val_len, 1, &value)) {
                if (key_len == 9) {
                    g_runtime_config.heartbeat_ms = value;
                } else {
                    g_runtime_config.retired_after_ms = value;
                }
            } else {
                msg = kqvm_runtime_line_error(path, number, "%s must be " KQVM_DESC_SPAN_TEXT("1ms") ": %s", key_text, text);
            }
        } else if (section == SECTION_RUNTIME && kqvm_toml_slice_eq(key, key_len, "call_wait_timeout_ms")) {
            msg = kqvm_runtime_line_error(path, number, "%s " KQVM_DESC_RENAMED_TEXT("call_wait_timeout", "30s") ": %s",
                                         key_text, text);
        } else if (section == SECTION_POOL && kqvm_toml_slice_eq(key, key_len, "threads")) {
            if (kqvm_runtime_positive_int(val, val_len, &value)) {
                g_runtime_config.pools[pool].threads = value;
            } else {
                msg = kqvm_runtime_line_error(path, number, "%s must be a positive integer: %s", key_text, text);
            }
        } else if (section == SECTION_POOL && kqvm_toml_slice_eq(key, key_len, "type")) {
            /* Descriptive only: checked to be a string, not read further. */
            if (!(val_len >= 2 && val[0] == '"' && val[val_len - 1] == '"')) {
                msg = kqvm_runtime_line_error(path, number, "%s must be a string: %s", key_text, text);
            }
        } else {
            msg = kqvm_runtime_line_error(path, number, "unknown key '%s' in [%s]", key_text, section_name);
        }
        pal_free(key_text);
        pal_free(text);
        if (msg != NULL) {
            return msg;
        }
    }
    if (g_runtime_config.heartbeat_ms != 0 && g_runtime_config.retired_after_ms != 0 &&
        g_runtime_config.retired_after_ms <= g_runtime_config.heartbeat_ms) {
        /* a link would be lost between two heartbeats; one key alone moves the other's default */
        return kqvm_runtime_dir_format("%s: [membership] retired_after must be longer than heartbeat", path, NULL, NULL);
    }
    return NULL;
}

void kqvm_runtime_config_reset(void) {
    memset(&g_runtime_config, 0, sizeof(g_runtime_config));
}

int kqvm_runtime_config_load(char** out_error) {
    *out_error = NULL;
    int disabled = g_runtime_config.call_timeouts_disabled;
    kqvm_runtime_config_reset();
    g_runtime_config.call_timeouts_disabled = disabled;
    char path[4096];
    path[0] = '\0';
    int required = 0;
    char* env_value = kqvm_names_env_get("RUNTIME_CONFIG");
    if (env_value != NULL && env_value[0] != '\0' && strlen(env_value) < sizeof(path)) {
        memcpy(path, env_value, strlen(env_value) + 1);
        required = 1;
    }
    pal_free(env_value);
    if (!required && g_program_dir[0] != '\0' && g_program_name[0] != '\0') {
        const char* sep = pal_path_separator();
        int n = snprintf(path, sizeof(path), "%s%sruntime%s%s%sruntime.toml", g_program_dir, sep, sep, g_program_name, sep);
        if (n < 0 || (size_t)n >= sizeof(path)) {
            path[0] = '\0'; /* a truncated path would name another file */
        }
    }
    if (path[0] == '\0' || (!required && !kqvm_runtime_dir_is_file(path))) {
        return 1;
    }
    uint8_t* data = NULL;
    size_t size = 0;
    if (!kqvm_runtime_dir_is_file(path) || !pal_read_file(path, &data, &size)) {
        *out_error = kqvm_runtime_dir_format("%s: cannot be read", path, NULL, NULL);
        return 0;
    }
    char* error = kqvm_runtime_config_parse(path, data, size);
    pal_free(data);
    if (error != NULL) {
        kqvm_runtime_config_reset();
        g_runtime_config.call_timeouts_disabled = disabled;
        *out_error = error;
        return 0;
    }
    return 1;
}

size_t kqvm_runtime_config_pool_threads(const char* name, size_t name_len) {
    for (size_t p = 0; p < g_runtime_config.pool_count; p++) {
        if (kqvm_toml_slice_eq(name, name_len, g_runtime_config.pools[p].name)) {
            return g_runtime_config.pools[p].threads;
        }
    }
    return 0;
}

uint32_t kqvm_runtime_config_call_wait_timeout_ms(uint32_t callee_ms) {
    if (g_runtime_config.call_timeouts_disabled) {
        return 0;
    }
    return callee_ms != 0 ? callee_ms : g_runtime_config.call_wait_timeout_ms;
}

/* `kqvm --remote-timeout`, kept apart from g_runtime_config, which a load resets; 0: not given */
static uint32_t g_remote_timeout_option_ms;

void kqvm_runtime_config_set_remote_timeout_ms(uint32_t ms) {
    g_remote_timeout_option_ms = ms;
}

uint32_t kqvm_runtime_config_remote_timeout_ms(void) {
    if (g_runtime_config.call_timeouts_disabled) {
        return 0;
    }
    if (g_remote_timeout_option_ms != 0) {
        return g_remote_timeout_option_ms;
    }
    return g_runtime_config.remote_timeout_ms != 0 ? g_runtime_config.remote_timeout_ms : KQVM_REMOTE_TIMEOUT_DEFAULT_MS;
}

uint32_t kqvm_runtime_config_heartbeat_ms(void) {
    uint32_t given = g_runtime_config.heartbeat_ms, retired = g_runtime_config.retired_after_ms;
    if (given != 0) {
        return given;
    }
    if (retired != 0 && retired / 2u < KQVM_MEMBERSHIP_HEARTBEAT_DEFAULT_MS) {
        return retired / 2u != 0 ? retired / 2u : 1u;   /* two heartbeats at least before a peer is silent */
    }
    return KQVM_MEMBERSHIP_HEARTBEAT_DEFAULT_MS;
}

uint32_t kqvm_runtime_config_retired_after_ms(void) {
    uint32_t given = g_runtime_config.retired_after_ms, beat = g_runtime_config.heartbeat_ms;
    if (given != 0) {
        return given;
    }
    if (beat > KQVM_MEMBERSHIP_RETIRED_AFTER_DEFAULT_MS / 2u) {
        return beat <= 0x3FFFFFFFu ? beat * 2u : 0x7FFFFFFFu;
    }
    return KQVM_MEMBERSHIP_RETIRED_AFTER_DEFAULT_MS;
}

void kqvm_runtime_config_disable_call_timeouts(void) {
    g_runtime_config.call_timeouts_disabled = 1;
}

kqvm_supervision_config_t* kqvm_actor_registry_resolve_supervision_config(kqvm_actor_registry_t* reg,
                                                                          kqvm_type_id_t class_type_id,
                                                                          const char* class_name,
                                                                          size_t class_name_len,
                                                                          char** out_actor_name,
                                                                          size_t* out_actor_name_len,
                                                                          char** out_error) {
    if (out_error != NULL) {
        *out_error = NULL;
    }
    if (out_actor_name != NULL) {
        *out_actor_name = NULL;
    }
    if (out_actor_name_len != NULL) {
        *out_actor_name_len = 0;
    }

    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->supervision_config_cache_count; i++) {
        kqvm_supervision_config_cache_entry_t* entry = &reg->supervision_config_cache[i];
        /* the id and the name: an entry an unloaded library left, freed and taken by another load
         * (dynlib_load.c), names another class, whose `.actor` is its own */
        if (entry->class_type_id != class_type_id ||
            (class_name != NULL && (entry->class_name_len != class_name_len ||
                                    memcmp(entry->class_name, class_name, class_name_len) != 0))) {
            continue;
        }
        if (entry->actor_name != NULL && out_actor_name != NULL) {
            char* copy = (char*)pal_alloc(entry->actor_name_len > 0 ? entry->actor_name_len : 1);
            if (copy != NULL) {
                memcpy(copy, entry->actor_name, entry->actor_name_len);
                *out_actor_name = copy;
                *out_actor_name_len = entry->actor_name_len;
            }
        }
        kqvm_supervision_config_t* cached = entry->config;
        pal_mutex_unlock(reg->mutex);
        return cached;
    }

    /* Not cached yet: resolve + parse now, still under `mutex` -- a
     * one-time, small-file operation per class, simpler and safer than a
     * separate "parse outside the lock, race to insert" scheme for
     * something this infrequent (every actor of the SAME class, spawned
     * after the first, hits the cache hit above instead).
     */
    char* key = kqvm_runtime_dir_strdup(class_name, class_name_len);
    char* lookup_error = NULL;
    kqvm_runtime_dir_entry_t* hit = (key != NULL) ? kqvm_runtime_dir_find(key, &lookup_error) : NULL;
    pal_free(key);
    if (lookup_error != NULL) {
        /* Not cached: the spawn fails, and a later spawn of the class asks again */
        pal_mutex_unlock(reg->mutex);
        if (out_error != NULL) {
            *out_error = lookup_error;
        } else {
            pal_free(lookup_error);
        }
        return NULL;
    }
    uint8_t* data = NULL;
    size_t size = 0;
    int found = 0;
    if (hit != NULL) {
        data = (uint8_t*)pal_alloc(hit->size > 0 ? hit->size : 1);
        if (data != NULL) {
            memcpy(data, hit->data, hit->size);
            size = hit->size;
            found = 1;
        }
    }

    kqvm_supervision_config_t* cfg = NULL;
    char* actor_name = NULL;
    size_t actor_name_len = 0;
    if (found) {
        cfg = (kqvm_supervision_config_t*)pal_alloc(sizeof(kqvm_supervision_config_t));
        if (cfg != NULL) {
            cfg->strategy = KQVM_SUPERVISION_ONE_FOR_ONE;
            cfg->max_restarts = 3;
            cfg->within_ns = 60000000000ULL;
            cfg->group_restart_times = NULL;
            cfg->group_restart_time_count = 0;
            cfg->group_restart_time_capacity = 0;
            cfg->backoff = KQVM_SUPERVISION_BACKOFF_NONE;
            cfg->initial_delay_ms = 0;
            cfg->max_delay_ms = 0;
            cfg->call_wait_timeout_ms = 0;
            cfg->restart_policy = KQVM_RESTART_ON_FAILURE;
            cfg->pool[0] = '\0';
            cfg->mailbox_limit = 0;
            cfg->heap_size = 0;
            cfg->stack_size = 0;
            cfg->when_full = KQVM_MAILBOX_REJECT;
            cfg->expired_drop = 0;
            cfg->stream_credits = 0;
            cfg->stream_drop_oldest = 0;
            kqvm_supervision_toml_parse(data, size, cfg, &actor_name, &actor_name_len);
            for (size_t i = 0; i < reg->mailbox_limit_override_count; i++) {
                const kqvm_mailbox_limit_override_t* o = &reg->mailbox_limit_overrides[i];
                if (o->class_name_len == class_name_len && memcmp(o->class_name, class_name, class_name_len) == 0) {
                    cfg->mailbox_limit = o->limit;
                    break;
                }
            }
        }
        pal_free(data);
    }

    if (reg->supervision_config_cache_count == reg->supervision_config_cache_capacity) {
        size_t new_cap =
            (reg->supervision_config_cache_capacity == 0) ? 4 : reg->supervision_config_cache_capacity * 2;
        kqvm_supervision_config_cache_entry_t* grown =
            (kqvm_supervision_config_cache_entry_t*)pal_alloc(sizeof(kqvm_supervision_config_cache_entry_t) * new_cap);
        if (grown != NULL) {
            if (reg->supervision_config_cache != NULL) {
                memcpy(grown, reg->supervision_config_cache,
                       sizeof(kqvm_supervision_config_cache_entry_t) * reg->supervision_config_cache_count);
                pal_free(reg->supervision_config_cache);
            }
            reg->supervision_config_cache = grown;
            reg->supervision_config_cache_capacity = new_cap;
        }
    }
    if (reg->supervision_config_cache_count < reg->supervision_config_cache_capacity) {
        kqvm_supervision_config_cache_entry_t* entry =
            &reg->supervision_config_cache[reg->supervision_config_cache_count++];
        entry->class_type_id = class_type_id;
        entry->config = cfg;
        entry->actor_name = actor_name;
        entry->actor_name_len = actor_name_len;
        entry->class_name = (char*)pal_alloc(class_name_len > 0 ? class_name_len : 1);
        entry->class_name_len = 0;
        if (entry->class_name != NULL) {
            memcpy(entry->class_name, class_name, class_name_len);
            entry->class_name_len = class_name_len;
        }
    }

    if (actor_name != NULL && out_actor_name != NULL) {
        char* copy = (char*)pal_alloc(actor_name_len > 0 ? actor_name_len : 1);
        if (copy != NULL) {
            memcpy(copy, actor_name, actor_name_len);
            *out_actor_name = copy;
            *out_actor_name_len = actor_name_len;
        }
    }

    pal_mutex_unlock(reg->mutex);
    return cfg;
}

int kqvm_actor_registry_override_mailbox_limit(kqvm_actor_registry_t* reg, const char* class_name,
                                              size_t class_name_len, uint32_t limit) {
    if (limit == 0 || class_name == NULL || class_name_len == 0) {
        return 0;
    }
    int ok = 0;
    pal_mutex_lock(reg->mutex);
    int resolved = 0;
    for (size_t i = 0; i < reg->supervision_config_cache_count; i++) {
        const kqvm_supervision_config_cache_entry_t* e = &reg->supervision_config_cache[i];
        if (e->class_name_len == class_name_len && memcmp(e->class_name, class_name, class_name_len) == 0) {
            resolved = 1;
            break;
        }
    }
    if (!resolved) {
        /* a class without a descriptor (runtime/<class>.actor) has no mailbox setting the bound
         * would go to: refused, as spec 11 says, rather than kept and never read */
        char* key = kqvm_runtime_dir_strdup(class_name, class_name_len);
        char* lookup_error = NULL;
        kqvm_runtime_dir_entry_t* hit = (key != NULL) ? kqvm_runtime_dir_find(key, &lookup_error) : NULL;
        pal_free(key);
        if (lookup_error != NULL) {
            pal_free(lookup_error);
        }
        if (hit == NULL) {
            pal_mutex_unlock(reg->mutex);
            return 0;
        }
    }
    if (!resolved) {
        kqvm_mailbox_limit_override_t* found = NULL;
        for (size_t i = 0; i < reg->mailbox_limit_override_count; i++) {
            kqvm_mailbox_limit_override_t* o = &reg->mailbox_limit_overrides[i];
            if (o->class_name_len == class_name_len && memcmp(o->class_name, class_name, class_name_len) == 0) {
                found = o;
                break;
            }
        }
        if (found == NULL) {
            if (reg->mailbox_limit_override_count == reg->mailbox_limit_override_capacity) {
                size_t cap = reg->mailbox_limit_override_capacity == 0 ? 4 : reg->mailbox_limit_override_capacity * 2;
                kqvm_mailbox_limit_override_t* grown =
                    (kqvm_mailbox_limit_override_t*)pal_alloc(sizeof(kqvm_mailbox_limit_override_t) * cap);
                if (grown != NULL) {
                    if (reg->mailbox_limit_override_count > 0) {
                        memcpy(grown, reg->mailbox_limit_overrides,
                               sizeof(kqvm_mailbox_limit_override_t) * reg->mailbox_limit_override_count);
                    }
                    pal_free(reg->mailbox_limit_overrides);
                    reg->mailbox_limit_overrides = grown;
                    reg->mailbox_limit_override_capacity = cap;
                }
            }
            char* name = (char*)pal_alloc(class_name_len);
            if (name != NULL && reg->mailbox_limit_override_count < reg->mailbox_limit_override_capacity) {
                memcpy(name, class_name, class_name_len);
                found = &reg->mailbox_limit_overrides[reg->mailbox_limit_override_count++];
                found->class_name = name;
                found->class_name_len = class_name_len;
            } else {
                pal_free(name);
            }
        }
        if (found != NULL) {
            found->limit = limit;
            ok = 1;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return ok;
}

/* `kqvm --descriptor-keys`: the keys the VM reads in a descriptor and in runtime.toml, and
 * what each accepts, one line a key in the order of the tables -- what a test compares with
 * the base configuration schema, runtime.schema.toml. */
void kqvm_runtime_print_keys(FILE* out) {
    for (size_t i = 0; i < sizeof(g_desc_keys) / sizeof(g_desc_keys[0]); i++) {
        const kqvm_desc_key_t* k = &g_desc_keys[i];
        fprintf(out, "descriptor %s.%s ", k->section, k->key);
        switch (k->kind) {
        case KQVM_DESC_STRING:
            fprintf(out, "string\n");
            break;
        case KQVM_DESC_POOL:
            fprintf(out, "pool name=[A-Za-z0-9_-]{1,%d}\n", KQVM_RUNTIME_MAX_POOL_NAME);
            break;
        case KQVM_DESC_INT:
            fprintf(out, "int min=%ld max=2147483647\n", k->min);
            break;
        case KQVM_DESC_CHOICE:
            fprintf(out, "choice");
            for (size_t c = 0; c < 3 && k->choices[c] != NULL; c++) {
                fprintf(out, "%s%s", c == 0 ? " " : "|", k->choices[c]);
            }
            fprintf(out, "\n");
            break;
        case KQVM_DESC_SIZE:
            fprintf(out, "size\n");
            break;
        case KQVM_DESC_SPAN:
            fprintf(out, "span min=%ldms max=2147483647ms\n", k->min);
            break;
        case KQVM_DESC_RENAMED:
            fprintf(out, "renamed %s\n", k->choices[0]);
            break;
        }
    }
    /* runtime.toml, as kqvm_runtime_config_parse reads it */
    fprintf(out, "runtime-config runtime.call_wait_timeout span min=1ms max=2147483647ms\n");
    fprintf(out, "runtime-config runtime.call_wait_timeout_ms renamed call_wait_timeout\n");
    fprintf(out, "runtime-config runtime.remote_timeout span min=1ms max=2147483647ms\n");
    fprintf(out, "runtime-config membership.heartbeat span min=1ms max=2147483647ms\n");
    fprintf(out, "runtime-config membership.retired_after span min=1ms max=2147483647ms above=heartbeat\n");
    fprintf(out, "runtime-config runtime.pools.* pools max=%d name=[A-Za-z0-9_-]{1,%d}\n", KQVM_RUNTIME_MAX_POOLS,
            KQVM_RUNTIME_MAX_POOL_NAME);
    fprintf(out, "runtime-config runtime.pools.*.threads int min=1 max=2147483647\n");
    fprintf(out, "runtime-config runtime.pools.*.type string\n");
}

/* `kqvm --check-descriptor <file>`: the descriptor read as a spawn reads it; NULL when the VM
 * accepts it, else its message (caller-owned). */
char* kqvm_runtime_check_descriptor(const char* path) {
    kqvm_runtime_dir_entry_t e = {0};
    char* msg = kqvm_runtime_dir_read(path, &e);
    pal_free(e.key);
    pal_free(e.cls);
    pal_free(e.path);
    pal_free(e.data);
    return msg;
}

/* `kqvm --check-runtime-config <file>`: the file read as KOLOQ_RUNTIME_CONFIG is at start; NULL
 * when the VM accepts it, else its message (caller-owned). The configuration read is forgotten. */
char* kqvm_runtime_check_config(const char* path) {
    uint8_t* data = NULL;
    size_t size = 0;
    if (!pal_read_file(path, &data, &size)) {
        return kqvm_runtime_dir_format("%s: cannot be read", path, NULL, NULL);
    }
    kqvm_runtime_config_reset();
    char* msg = kqvm_runtime_config_parse(path, data, size);
    pal_free(data);
    kqvm_runtime_config_reset();
    return msg;
}
