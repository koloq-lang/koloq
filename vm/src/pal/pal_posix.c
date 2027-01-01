/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Feature-test macro must precede every system header include so that
 * posix_memalign, clock_gettime, nanosleep and the pthread API are
 * actually declared under strict -std=c99 (which otherwise restricts
 * glibc/BSD headers to ISO C99 only).
 */
#define _POSIX_C_SOURCE 200809L
/* _SC_NPROCESSORS_ONLN (pal_hardware_concurrency) is a BSD/Darwin
 * extension, not POSIX -- _POSIX_C_SOURCE alone hides it on macOS
 * (defining it actually RESTRICTS <unistd.h> to strict POSIX, further
 * than plain -std=c99 already does). Harmless to define unconditionally
 * on non-Darwin targets, which simply ignore it.
 */
#define _DARWIN_C_SOURCE
/* cfmakeraw (pal_term_raw_enter) is BSD, not POSIX: glibc hides it under
 * _POSIX_C_SOURCE alone. _DEFAULT_SOURCE brings it back there; the other
 * targets ignore it. */
#define _DEFAULT_SOURCE

#include "kqvm/pal.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/un.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <termios.h>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <dlfcn.h>

#include <errno.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>
#include <sys/mman.h>
#include <unistd.h>
#include <pthread.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h> /* _NSGetExecutablePath (pal_exe_path) */
#endif
#if defined(__EMSCRIPTEN__)
#include <emscripten.h> /* emscripten_force_exit (pal_process_exit_now) */
#endif
#if defined(__linux__)
#include <glob.h> /* the include lines of ld.so.conf (pal_dynlib_open_installed) */
#include <sys/prctl.h> /* PR_SET_THP_DISABLE (pal_runtime_init) */
#endif
#if defined(__linux__)
#define PAL_POLLER_EPOLL 1
#include <sys/epoll.h>   /* the poller */
#include <sys/eventfd.h> /* its wake */
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || \
    defined(__DragonFly__)
#define PAL_POLLER_KQUEUE 1
#include <sys/event.h> /* the poller, and its wake (EVFILT_USER) */
#endif

void* pal_alloc(size_t size) {
    return malloc(size);
}

void* pal_alloc_zeroed(size_t size) {
    return calloc(1, size);
}

/* The arena (pal.h): calloc -- the system over-commits, so there is
 * nothing to commit.
 *
 * Linux: MAP_NORESERVE keeps the reservation out of the commit charge.
 * Without it, every fork() charges each private writable mapping again, and
 * the kernel merges adjacent reservations (the heap, then each actor's
 * arena) into one: past the RAM plus swap of a small machine without swap,
 * the heuristic overcommit refuses the fork (ENOMEM) and no child process
 * starts, however little memory is in use. The memory really used does not
 * change; under strict overcommit (mode 2) the kernel ignores the flag. */
void* pal_mem_reserve(size_t size) {
#if defined(__linux__)
    int flags = MAP_PRIVATE | MAP_ANON | MAP_NORESERVE;
#else
    int flags = MAP_PRIVATE | MAP_ANON;
#endif
    void* base = mmap(NULL, size > 0 ? size : 1, PROT_READ | PROT_WRITE, flags, -1, 0);
    return base == MAP_FAILED ? NULL : base;
}

int pal_mem_commit(void* base, size_t offset, size_t size) {
    (void)base;
    (void)offset;
    (void)size;
    return 1;
}

int pal_mem_protect(void* base, size_t offset, size_t size, int writable) {
    if (size == 0) {
        return 1;
    }
    return mprotect((char*)base + offset, size, writable ? (PROT_READ | PROT_WRITE) : PROT_READ) == 0;
}

size_t pal_mem_page_size(void) {
    long page = sysconf(_SC_PAGESIZE);
    return page > 0 ? (size_t)page : 4096u;
}

void pal_mem_release(void* base, size_t size) {
    if (base != NULL) {
        munmap(base, size > 0 ? size : 1);
    }
}

size_t pal_mem_discard(void* base, size_t offset, size_t size) {
    static size_t page = 0;
    if (page == 0) {
        long p = sysconf(_SC_PAGESIZE);
        page = p > 0 ? (size_t)p : 4096u;
    }
    uintptr_t start = ((uintptr_t)base + offset + page - 1) & ~(uintptr_t)(page - 1);
    uintptr_t end = ((uintptr_t)base + offset + size) & ~(uintptr_t)(page - 1);
    if (end <= start) {
        return 0;
    }
#if defined(__linux__)
    /* A private anonymous page given back reads as zero (madvise(2)), and
     * the mapping is not split. */
    if (madvise((void*)start, (size_t)(end - start), MADV_DONTNEED) != 0) {
        return 0;
    }
#else
    /* macOS's MADV_FREE keeps the old bytes until the system reclaims the
     * page: a fresh anonymous mapping in place is zero at once. */
    if (mmap((void*)start, (size_t)(end - start), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1,
             0) == MAP_FAILED) {
        return 0;
    }
#endif
    return (size_t)(end - start);
}

void* pal_alloc_aligned(size_t size, size_t alignment) {
    void* ptr = NULL;
    if (alignment < sizeof(void*)) {
        alignment = sizeof(void*);
    }
    if (posix_memalign(&ptr, alignment, size) != 0) {
        return NULL;
    }
    return ptr;
}

void pal_free(void* ptr) {
    free(ptr);
}

void pal_free_aligned(void* ptr) {
    free(ptr); /* posix_memalign memory is ordinary free() memory */
}

uint64_t pal_time_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

uint64_t pal_time_wall_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

void pal_sleep_ms(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000);
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

uint64_t pal_time_wall_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

const char* pal_platform_name(void) {
#if defined(__APPLE__)
    return "darwin";
#elif defined(__linux__)
    return "linux";
#elif defined(_WIN32)
    return "windows";
#else
    return "posix";
#endif
}

int64_t pal_time_utc_offset_ns(void) {
    time_t now = time(NULL);
    struct tm local;
    localtime_r(&now, &local);
    /* tm_gmtoff: seconds EAST of UTC, DST already folded in -- a glibc/BSD
     * extension (not strict ISO C), already visible here via this file's
     * own top-of-file _DARWIN_C_SOURCE/_POSIX_C_SOURCE feature-test macros.
     */
    return (int64_t)local.tm_gmtoff * 1000000000LL;
}

/* ---- sys module: metrics / identity ---------------------------------
 * Total/available physical memory has no single portable POSIX sysconf
 * name (Linux exposes _SC_PHYS_PAGES/_SC_AVPHYS_PAGES; macOS exposes
 * neither, needing sysctl/Mach APIs instead) -- genuinely two different
 * code paths, not a shared one with a platform-specific constant.
 */
int32_t pal_sys_cpu_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (n > 0) ? (int32_t)n : -1;
}

int64_t pal_sys_page_size(void) {
    long n = sysconf(_SC_PAGESIZE);
    return (n > 0) ? (int64_t)n : -1;
}

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <sys/sysctl.h>

int64_t pal_sys_total_memory(void) {
    uint64_t bytes = 0;
    size_t len = sizeof(bytes);
    if (sysctlbyname("hw.memsize", &bytes, &len, NULL, 0) != 0) {
        return -1;
    }
    return (int64_t)bytes;
}

int64_t pal_sys_available_memory(void) {
    mach_port_t host = mach_host_self();
    vm_size_t page_size = 0;
    if (host_page_size(host, &page_size) != KERN_SUCCESS) {
        return -1;
    }
    vm_statistics64_data_t stats;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&stats, &count) != KERN_SUCCESS) {
        return -1;
    }
    /* free + inactive pages -- macOS's own rough equivalent of Linux's
     * MemAvailable (inactive pages are readily reclaimable, unlike
     * active/wired), the same approximation Activity Monitor's own
     * "Memory Free" figure is built from.
     */
    uint64_t available_pages = (uint64_t)stats.free_count + (uint64_t)stats.inactive_count;
    return (int64_t)(available_pages * (uint64_t)page_size);
}
#else
int64_t pal_sys_total_memory(void) {
#if defined(_SC_PHYS_PAGES)
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page_size > 0) {
        return (int64_t)pages * (int64_t)page_size;
    }
#endif
    return -1;
}

int64_t pal_sys_available_memory(void) {
    /* What can be given to a program without swapping: /proc/meminfo's
     * "MemAvailable:" (kB), which counts the reclaimable page cache, as
     * macOS's free + inactive pages do above, so both mean the same.
     * _SC_AVPHYS_PAGES is MemFree only, and is the fallback for a kernel
     * without MemAvailable (before Linux 3.14) or without /proc. */
    FILE* f = fopen("/proc/meminfo", "r");
    if (f != NULL) {
        char line[256];
        int64_t result = -1;
        while (fgets(line, sizeof(line), f) != NULL) {
            long long kb;
            if (sscanf(line, "MemAvailable: %lld kB", &kb) == 1) {
                result = (int64_t)kb * 1024;
                break;
            }
        }
        fclose(f);
        if (result >= 0) {
            return result;
        }
    }
#if defined(_SC_AVPHYS_PAGES)
    long pages = sysconf(_SC_AVPHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page_size > 0) {
        return (int64_t)pages * (int64_t)page_size;
    }
#endif
    return -1;
}
#endif

int pal_sys_disk_usage(const char* path, int64_t* out_total, int64_t* out_free, int64_t* out_used) {
    struct statvfs st;
    if (statvfs(path, &st) != 0) {
        return 0;
    }
    /* The usual disk-usage formula: free uses f_bavail
     * (available to an unprivileged user), used uses f_bfree (raw free,
     * NOT f_bavail) -- so `used` is not always exactly `total - free`,
     * because reserved blocks are neither free to the user nor used; kept
     * as is rather than "corrected".
     */
    uint64_t frsize = (uint64_t)st.f_frsize;
    *out_total = (int64_t)((uint64_t)st.f_blocks * frsize);
    *out_free = (int64_t)((uint64_t)st.f_bavail * frsize);
    *out_used = (int64_t)(((uint64_t)st.f_blocks - (uint64_t)st.f_bfree) * frsize);
    return 1;
}

/* ---- sys module: load and network counters ----------------------------------
 * Each says why it failed in `err` (pal.h); `errnum` 0 gives `what` alone. */
static int pal_sys_fail(char* err, size_t err_cap, const char* what, int errnum) {
    if (errnum != 0) {
        snprintf(err, err_cap, "%s: %s", what, strerror(errnum));
    } else {
        snprintf(err, err_cap, "%s", what);
    }
    return 0;
}

#if defined(__APPLE__) || defined(__linux__)
/* Clock ticks to milliseconds (the tick rate of /proc/stat and of Mach's CPU load). */
static int64_t pal_sys_ticks_ms(unsigned long long ticks) {
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) {
        hz = 100;
    }
    return (int64_t)(ticks / (unsigned long long)hz * 1000ULL +
                     ticks % (unsigned long long)hz * 1000ULL / (unsigned long long)hz);
}

/* Appends a zeroed row to *rows, growing it; NULL when out of memory. */
static pal_net_counters_t* pal_sys_net_row(pal_net_counters_t** rows, uint32_t* count, uint32_t* cap) {
    if (*count == *cap) {
        uint32_t want = (*cap == 0) ? 8 : *cap * 2;
        pal_net_counters_t* grown = (pal_net_counters_t*)pal_alloc((size_t)want * sizeof(pal_net_counters_t));
        if (grown == NULL) {
            return NULL;
        }
        if (*count > 0) {
            memcpy(grown, *rows, (size_t)*count * sizeof(pal_net_counters_t));
        }
        pal_free(*rows);
        *rows = grown;
        *cap = want;
    }
    pal_net_counters_t* row = &(*rows)[(*count)++];
    memset(row, 0, sizeof(*row));
    return row;
}
#endif

#if defined(__APPLE__)
#include <mach/mach_error.h>
#include <net/if.h>
#include <net/route.h>

int pal_sys_load_average(double out[3], char* err, size_t err_cap) {
    if (getloadavg(out, 3) != 3) {
        return pal_sys_fail(err, err_cap, "getloadavg failed", 0);
    }
    return 1;
}

int pal_sys_cpu_times(int64_t out[3], char* err, size_t err_cap) {
    /* Mach's ticks, summed over every CPU; they are 32-bit and wrap after
     * 2^32 ticks of one state (some 40 days of idle time on 12 CPUs at 100 Hz). */
    host_cpu_load_info_data_t info;
    mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
    mach_port_t host = mach_host_self();
    kern_return_t kr = host_statistics(host, HOST_CPU_LOAD_INFO, (host_info_t)&info, &count);
    mach_port_deallocate(mach_task_self(), host);
    if (kr != KERN_SUCCESS) {
        snprintf(err, err_cap, "host_statistics: %s", mach_error_string(kr));
        return 0;
    }
    out[0] = pal_sys_ticks_ms((unsigned long long)info.cpu_ticks[CPU_STATE_USER] +
                              (unsigned long long)info.cpu_ticks[CPU_STATE_NICE]);
    out[1] = pal_sys_ticks_ms((unsigned long long)info.cpu_ticks[CPU_STATE_SYSTEM]);
    out[2] = pal_sys_ticks_ms((unsigned long long)info.cpu_ticks[CPU_STATE_IDLE]);
    return 1;
}

int pal_sys_net_counters(pal_net_counters_t** out, uint32_t* out_count, char* err, size_t err_cap) {
    /* NET_RT_IFLIST2 gives each interface an if_msghdr2 with 64-bit counters;
     * getifaddrs's if_data has 32-bit ones, which wrap at 4 GiB. The table can
     * grow between the size query and the read (ENOMEM): read it again. */
    int mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, 0};
    char* buf = NULL;
    size_t len = 0;
    for (int attempt = 0;; attempt++) {
        if (sysctl(mib, 6, NULL, &len, NULL, 0) != 0) {
            return pal_sys_fail(err, err_cap, "sysctl NET_RT_IFLIST2", errno);
        }
        len += len / 8 + 512;
        buf = (char*)pal_alloc(len);
        if (buf == NULL) {
            return pal_sys_fail(err, err_cap, "out of memory", 0);
        }
        if (sysctl(mib, 6, buf, &len, NULL, 0) == 0) {
            break;
        }
        int e = errno;
        pal_free(buf);
        if (e != ENOMEM || attempt == 3) {
            return pal_sys_fail(err, err_cap, "sysctl NET_RT_IFLIST2", e);
        }
    }
    pal_net_counters_t* rows = NULL;
    uint32_t count = 0, cap = 0;
    for (char* p = buf; p + sizeof(struct if_msghdr) <= buf + len;) {
        const struct if_msghdr* ifm = (const struct if_msghdr*)p;
        if (ifm->ifm_msglen == 0) {
            break;
        }
        if (ifm->ifm_type == RTM_IFINFO2) {
            const struct if_msghdr2* m2 = (const struct if_msghdr2*)p;
            char name[IF_NAMESIZE];
            if (if_indextoname(m2->ifm_index, name) != NULL) {
                pal_net_counters_t* row = pal_sys_net_row(&rows, &count, &cap);
                if (row == NULL) {
                    pal_free(rows);
                    pal_free(buf);
                    return pal_sys_fail(err, err_cap, "out of memory", 0);
                }
                snprintf(row->name, sizeof(row->name), "%s", name);
                row->loopback = (m2->ifm_flags & IFF_LOOPBACK) != 0;
                row->bytes_received = (int64_t)m2->ifm_data.ifi_ibytes;
                row->bytes_sent = (int64_t)m2->ifm_data.ifi_obytes;
                row->packets_received = (int64_t)m2->ifm_data.ifi_ipackets;
                row->packets_sent = (int64_t)m2->ifm_data.ifi_opackets;
            }
        }
        p += ifm->ifm_msglen;
    }
    pal_free(buf);
    *out = rows;
    *out_count = count;
    return 1;
}
#elif defined(__linux__)
#include <net/if.h>

int pal_sys_load_average(double out[3], char* err, size_t err_cap) {
    FILE* f = fopen("/proc/loadavg", "r");
    if (f == NULL) {
        return pal_sys_fail(err, err_cap, "/proc/loadavg", errno);
    }
    int n = fscanf(f, "%lf %lf %lf", &out[0], &out[1], &out[2]);
    fclose(f);
    if (n != 3) {
        return pal_sys_fail(err, err_cap, "/proc/loadavg: unexpected content", 0);
    }
    return 1;
}

int pal_sys_cpu_times(int64_t out[3], char* err, size_t err_cap) {
    /* The first line of /proc/stat: cpu user nice system idle iowait irq
     * softirq steal (guest time is already in user). Older kernels stop
     * after idle. */
    FILE* f = fopen("/proc/stat", "r");
    if (f == NULL) {
        return pal_sys_fail(err, err_cap, "/proc/stat", errno);
    }
    char line[512];
    unsigned long long v[8] = {0};
    int n = 0;
    if (fgets(line, sizeof(line), f) != NULL) {
        n = sscanf(line, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
                   &v[6], &v[7]);
    }
    fclose(f);
    if (n < 4) {
        return pal_sys_fail(err, err_cap, "/proc/stat: unexpected content", 0);
    }
    out[0] = pal_sys_ticks_ms(v[0] + v[1]);
    out[1] = pal_sys_ticks_ms(v[2] + v[5] + v[6] + v[7]);
    out[2] = pal_sys_ticks_ms(v[3] + v[4]);
    return 1;
}

/* Whether `name` is a loopback: IFF_LOOPBACK in /sys/class/net/<name>/flags,
 * else the name `lo` when /sys is not mounted. */
static int pal_sys_net_is_loopback(const char* name) {
    char path[320];
    snprintf(path, sizeof(path), "/sys/class/net/%s/flags", name);
    FILE* f = fopen(path, "r");
    if (f != NULL) {
        unsigned long flags = 0;
        int n = fscanf(f, "%lx", &flags);
        fclose(f);
        if (n == 1) {
            return (flags & IFF_LOOPBACK) != 0;
        }
    }
    return strcmp(name, "lo") == 0;
}

int pal_sys_net_counters(pal_net_counters_t** out, uint32_t* out_count, char* err, size_t err_cap) {
    /* /proc/net/dev: two header lines, then one line per interface of this
     * network namespace, `name: rx_bytes rx_packets errs drop fifo frame
     * compressed multicast tx_bytes tx_packets ...`, 64-bit counters. */
    FILE* f = fopen("/proc/net/dev", "r");
    if (f == NULL) {
        return pal_sys_fail(err, err_cap, "/proc/net/dev", errno);
    }
    pal_net_counters_t* rows = NULL;
    uint32_t count = 0, cap = 0;
    char line[512];
    int line_no = 0;
    while (fgets(line, sizeof(line), f) != NULL) {
        if (++line_no <= 2) {
            continue;
        }
        char* colon = strchr(line, ':');
        if (colon == NULL) {
            continue;
        }
        *colon = '\0';
        char* name = line;
        while (*name == ' ' || *name == '\t') {
            name++;
        }
        unsigned long long rx_bytes, rx_packets, skip, tx_bytes, tx_packets;
        if (sscanf(colon + 1, "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu", &rx_bytes, &rx_packets, &skip,
                   &skip, &skip, &skip, &skip, &skip, &tx_bytes, &tx_packets) != 10) {
            continue;
        }
        pal_net_counters_t* row = pal_sys_net_row(&rows, &count, &cap);
        if (row == NULL) {
            fclose(f);
            pal_free(rows);
            return pal_sys_fail(err, err_cap, "out of memory", 0);
        }
        snprintf(row->name, sizeof(row->name), "%s", name);
        row->loopback = pal_sys_net_is_loopback(row->name);
        row->bytes_received = (int64_t)rx_bytes;
        row->bytes_sent = (int64_t)tx_bytes;
        row->packets_received = (int64_t)rx_packets;
        row->packets_sent = (int64_t)tx_packets;
    }
    fclose(f);
    *out = rows;
    *out_count = count;
    return 1;
}
#else
int pal_sys_load_average(double out[3], char* err, size_t err_cap) {
    (void)out;
    return pal_sys_fail(err, err_cap, "the load average is not available on this platform", 0);
}

int pal_sys_cpu_times(int64_t out[3], char* err, size_t err_cap) {
    (void)out;
    return pal_sys_fail(err, err_cap, "the CPU times are not available on this platform", 0);
}

int pal_sys_net_counters(pal_net_counters_t** out, uint32_t* out_count, char* err, size_t err_cap) {
    (void)out;
    (void)out_count;
    return pal_sys_fail(err, err_cap, "the network counters are not available on this platform", 0);
}
#endif

size_t pal_tz_windows_key(char* buf, size_t buf_cap) {
    /* a POSIX system names its zone by IANA's names already (TZ, /etc/localtime) */
    (void)buf;
    (void)buf_cap;
    return 0;
}

size_t pal_sys_user_name(char* buf, size_t buf_cap) {
    /* The name of the account the process runs as: its effective uid's entry
     * in the user database. Not getlogin(), which gives the session's login
     * name (the audit login uid, or the controlling terminal's utmp entry):
     * after a `su`, or in a session opened from a root context, that is
     * another account than the process's. Nor USER or LOGNAME, which anyone
     * may set. A uid with no entry gives 0, and sys.user_name() throws.
     */
    long size_max = sysconf(_SC_GETPW_R_SIZE_MAX);
    size_t cap = (size_max > 0) ? (size_t)size_max : 1024;
    for (;;) {
        char* scratch = malloc(cap);
        if (scratch == NULL) {
            return 0;
        }
        struct passwd entry;
        struct passwd* found = NULL;
        int err = getpwuid_r(geteuid(), &entry, scratch, cap, &found);
        if (err == ERANGE && cap < ((size_t)1 << 20)) {
            free(scratch);
            cap *= 2;
            continue;
        }
        size_t len = 0;
        if (err == 0 && found != NULL && found->pw_name != NULL) {
            len = strlen(found->pw_name);
            if (len > buf_cap) {
                len = buf_cap;
            }
            memcpy(buf, found->pw_name, len);
        }
        free(scratch);
        return len;
    }
}

size_t pal_sys_home_dir(char* buf, size_t buf_cap) {
    const char* home = getenv("HOME");
    if (home == NULL || home[0] == '\0') {
        struct passwd* pw = getpwuid(getuid());
        home = (pw != NULL) ? pw->pw_dir : NULL;
    }
    if (home == NULL || home[0] == '\0') {
        home = getenv("USERPROFILE");
    }
    if (home == NULL) {
        return 0;
    }
    size_t len = strlen(home);
    if (len > buf_cap) {
        len = buf_cap;
    }
    memcpy(buf, home, len);
    return len;
}

size_t pal_sys_hostname(char* buf, size_t buf_cap) {
    char host[256];
    if (gethostname(host, sizeof(host)) != 0) {
        return 0;
    }
    host[sizeof(host) - 1] = '\0';
    size_t len = strlen(host);
    if (len > buf_cap) {
        len = buf_cap;
    }
    memcpy(buf, host, len);
    return len;
}

int64_t pal_sys_user_id(void) {
    return (int64_t)getuid();
}

int64_t pal_sys_process_id(void) {
    return (int64_t)getpid();
}

/* ---- OS signals (`os.signal` module) -----------------------------------
 * Process-global self-pipe: exactly one `os.signal` module instance exists
 * per process, so a single pair of fds (rather than a handle the engine
 * would carry around) matches the real scope needed.
 */
static int g_pal_signal_pipe_read_fd = -1;
static int g_pal_signal_pipe_write_fd = -1;

/* The ONLY function this module's real OS signal handler context ever
 * runs -- does EXACTLY one async-signal-safe thing (POSIX guarantees
 * `write()` is safe to call from a signal handler) and nothing else: no
 * lock, no heap, no calling back into the interpreter. `write`'s return
 * value is deliberately ignored -- there is no safe way to report or
 * react to a failure from here; a lost byte just means this one signal
 * delivery is missed, not a crash.
 */
static void kqvm_pal_signal_dispatch(int os_signum) {
    uint8_t b = (uint8_t)os_signum;
    ssize_t written = write(g_pal_signal_pipe_write_fd, &b, 1);
    (void)written;
}

int pal_signal_pipe_open(void) {
    int fds[2];
    if (pipe(fds) != 0) {
        return 0;
    }
    /* Not inherited by the processes the program starts: a child that
     * survives the program would keep the write end open, the delivery
     * thread would never read EOF, and the VM would block at its exit, joining it. */
    (void)fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    g_pal_signal_pipe_read_fd = fds[0];
    g_pal_signal_pipe_write_fd = fds[1];
    return 1;
}

int pal_signal_pipe_read(uint8_t* out_os_signum) {
    for (;;) {
        uint8_t b;
        ssize_t n = read(g_pal_signal_pipe_read_fd, &b, 1);
        if (n == 1) {
            *out_os_signum = b;
            return 1;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        return 0; /* n == 0 (pipe closed) or a genuine read error */
    }
}

void pal_signal_pipe_shutdown_write(void) {
    if (g_pal_signal_pipe_write_fd >= 0) {
        close(g_pal_signal_pipe_write_fd);
        g_pal_signal_pipe_write_fd = -1;
    }
}

void pal_signal_pipe_close(void) {
    if (g_pal_signal_pipe_read_fd >= 0) {
        close(g_pal_signal_pipe_read_fd);
        g_pal_signal_pipe_read_fd = -1;
    }
}

int pal_signal_os_number(int32_t koloq_signal_value) {
    /* Named <signal.h> constants, not raw numbers: these constants
     * happen to number the
     * same as Koloq's own Signal enum on Linux/macOS, but the mapping
     * must not assume that.
     */
    switch (koloq_signal_value) {
        case 1: return SIGHUP;
        case 2: return SIGINT;
        case 3: return SIGQUIT;
        case 4: return SIGILL;
        case 6: return SIGABRT;
        case 8: return SIGFPE;
        case 9: return SIGKILL;
        case 10: return SIGUSR1;
        case 11: return SIGSEGV;
        case 12: return SIGUSR2;
        case 13: return SIGPIPE;
        case 15: return SIGTERM;
        case 17: return SIGCHLD;
        case 18: return SIGCONT;
        case 19: return SIGSTOP;
        default: return -1;
    }
}

int pal_signal_install(int os_signum) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = kqvm_pal_signal_dispatch;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    return sigaction(os_signum, &sa, NULL) == 0;
}

int pal_signal_install_unless_ignored(int os_signum) {
    struct sigaction old;
    if (sigaction(os_signum, NULL, &old) != 0 || old.sa_handler == SIG_IGN) {
        return 0;
    }
    return pal_signal_install(os_signum);
}

int pal_signal_restore_default(int os_signum) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    return sigaction(os_signum, &sa, NULL) == 0;
}

int pal_signal_set_ignore(int os_signum) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    return sigaction(os_signum, &sa, NULL) == 0;
}

int pal_signal_raise_self(int os_signum) {
    return kill(getpid(), os_signum) == 0;
}

void pal_console_init(void) {
    /* stdio is already byte-transparent on POSIX. */
}

char** pal_main_args(int* argc, char** argv) {
    (void)argc; /* already UTF-8 */
    return argv;
}

void pal_runtime_init(void) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGXFSZ, SIG_IGN);   /* a write past the file size limit fails with EFBIG, an exception */
#if defined(__linux__)
    (void)prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0); /* advice: the VM runs without it */
#endif
}

/* What pal_runtime_init changed, put back for a program the VM starts: both
 * survive exec, and the program did not ask for them. */
static void pal_runtime_undo_in_child(void) {
    signal(SIGPIPE, SIG_DFL);
    signal(SIGXFSZ, SIG_DFL);
#if defined(__linux__)
    (void)prctl(PR_SET_THP_DISABLE, 0, 0, 0, 0);
#endif
}

/* SIGPIPE is ignored for the whole VM (pal_runtime_init), so that a send to
 * a peer that closed fails with EPIPE and raises an exception. The
 * console must not inherit that: a program whose output goes to a pipe the
 * reader closed (`kqvm prog | head -1`) would see every write fail in silence
 * and never end. When a write to stdout or stderr fails with EPIPE, the VM
 * ends as the signal would have ended it, status 141, with no message. A write refused for
 * want of room (a full disk, a quota, a size limit) is kept for the end of the run
 * (pal_console_close). */
static int g_console_refused = 0;   /* the errno of the first such write, 0 for none */

/* `len` bytes on `f`, or `f`'s buffer emptied when `data` is NULL. `errno` is read only when
 * this call failed: the error flag is cleared first, under the stream's lock, so that it says
 * the same -- glibc's fwrite answers a full count when only the flush of its buffer failed. */
static void pal_console_write(FILE* f, const void* data, size_t len) {
    flockfile(f);
    clearerr(f);
    errno = 0;
    int short_of = data != NULL ? fwrite(data, 1, len, f) != len : fflush(f) != 0;
    int err = short_of || ferror(f) ? errno : 0;
    funlockfile(f);
    if (err == EPIPE) {
        signal(SIGPIPE, SIG_DFL);
        raise(SIGPIPE);
    } else if (err != 0) {
        pal_output_lost(err);
    }
}

void pal_output_lost(int err) {
    if (g_console_refused == 0 && (err == ENOSPC || err == EDQUOT || err == EFBIG)) {
        g_console_refused = err;
    }
}

int pal_console_close(int code) {
    pal_flush_stdout();
    if (g_console_refused == 0) {
        return code;
    }
    fprintf(stderr, "kqvm: cannot write the program's output: %s\n", strerror(g_console_refused));
    fflush(stderr);
    return code != 0 ? code : 1;
}

void pal_print(const char* str) {
    pal_console_write(stdout, str, strlen(str));
}

void pal_print_err(const char* str) {
    pal_console_write(stderr, str, strlen(str));
}

void pal_write_stdout(const uint8_t* data, size_t len) {
    if (len > 0) {
        pal_console_write(stdout, data, len);
    }
}

void pal_write_stderr(const uint8_t* data, size_t len) {
    if (len > 0) {
        pal_console_write(stderr, data, len);
    }
}

void pal_flush_stdout(void) {
    pal_console_write(stdout, NULL, 0);
}

int pal_path_exists(const char* path) {
    struct stat st;
    return path != NULL && stat(path, &st) == 0;
}

int pal_path_is_absolute(const char* path) {
    return path != NULL && path[0] == '/';
}

int pal_path_join(const char* dir, const char* rel, char* out, size_t cap) {
    int n = pal_path_is_absolute(rel) ? snprintf(out, cap, "%s", rel) : snprintf(out, cap, "%s/%s", dir, rel);
    return n >= 0 && (size_t)n < cap;
}

const char* pal_path_basename(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash != NULL ? slash + 1 : path;
}

int pal_cwd(char* buf, size_t cap) {
    return getcwd(buf, cap) != NULL;
}

/* ---- Process ------------------------------------------------------ */
void pal_process_exit_now(int code) {
#if defined(__EMSCRIPTEN__)
    /* Under Emscripten, _exit from a thread other than the runtime's own ends
     * nothing while other threads keep the runtime alive: the process would
     * hang. Forcing the runtime's exit ends it with `code`. */
    emscripten_force_exit(code);
#endif
    _exit(code);
}

void pal_stdio_line_buffered(FILE* f) {
    setvbuf(f, NULL, _IOLBF, 0);
}

int pal_stdio_is_stream(FILE* f) {
    struct stat st;
    return fstat(fileno(f), &st) == 0 && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode));
}

/* ---- Sockets ------------------------- */
int pal_socket_set_timeout_ms(pal_socket_t sock, int64_t timeout_ms) {
    struct timeval tv;
    memset(&tv, 0, sizeof(tv));
    if (timeout_ms > 0) {
        tv.tv_sec = (time_t)(timeout_ms / 1000);
        tv.tv_usec = (suseconds_t)((timeout_ms % 1000) * 1000);
    }
    if (setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) {
        return 0;
    }
    return setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0;
}

void pal_socket_close(pal_socket_t sock) {
    if (sock >= 0) {
        close(sock);
    }
}

/* ---- The rest of the sockets --------- */
int pal_net_init(void) {
    return 1;
}

static int pal_posix_family(int family) {
    switch (family) {
        case PAL_NET_INET: return AF_INET;
        case PAL_NET_INET6: return AF_INET6;
        case PAL_NET_UNIX: return AF_UNIX;
        default: return -1;
    }
}

/* The sockaddr `family` expects from the text/port pair. A Unix socket takes
 * the text as a PATH and ignores the port. */
static int pal_posix_sockaddr(int family, const char* addr, uint16_t port, struct sockaddr_storage* out,
                              socklen_t* out_len) {
    memset(out, 0, sizeof(*out));
    if (family == PAL_NET_INET) {
        struct sockaddr_in* a = (struct sockaddr_in*)out;
        a->sin_family = AF_INET;
        a->sin_port = htons(port);
        if (inet_pton(AF_INET, addr, &a->sin_addr) != 1) {
            return 0;
        }
        *out_len = sizeof(*a);
        return 1;
    }
    if (family == PAL_NET_INET6) {
        struct sockaddr_in6* a = (struct sockaddr_in6*)out;
        a->sin6_family = AF_INET6;
        a->sin6_port = htons(port);
        if (inet_pton(AF_INET6, addr, &a->sin6_addr) != 1) {
            return 0;
        }
        *out_len = sizeof(*a);
        return 1;
    }
    if (family == PAL_NET_UNIX) {
        struct sockaddr_un* a = (struct sockaddr_un*)out;
        a->sun_family = AF_UNIX;
        size_t n = strlen(addr);
        if (n >= sizeof(a->sun_path)) {
            errno = ENAMETOOLONG;   /* the cause os_error gives: sun_path holds 104 or 108 bytes */
            return 0;
        }
        memcpy(a->sun_path, addr, n + 1);
        *out_len = (socklen_t)sizeof(*a);
        return 1;
    }
    return 0;
}

static void pal_posix_sockaddr_text(const struct sockaddr* sa, char* out, size_t out_cap, uint16_t* out_port) {
    out[0] = '\0';
    *out_port = 0;
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in* a = (const struct sockaddr_in*)sa;
        inet_ntop(AF_INET, &a->sin_addr, out, (socklen_t)out_cap);
        *out_port = ntohs(a->sin_port);
    } else if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6* a = (const struct sockaddr_in6*)sa;
        inet_ntop(AF_INET6, &a->sin6_addr, out, (socklen_t)out_cap);
        *out_port = ntohs(a->sin6_port);
    } else if (sa->sa_family == AF_UNIX) {
        const struct sockaddr_un* a = (const struct sockaddr_un*)sa;
        snprintf(out, out_cap, "%s", a->sun_path);
    }
}

pal_socket_t pal_socket_open(int family, int type) {
    int af = pal_posix_family(family);
    int st = (type == PAL_NET_STREAM) ? SOCK_STREAM : (type == PAL_NET_DGRAM) ? SOCK_DGRAM : -1;
    if (af < 0 || st < 0) {
        return PAL_SOCKET_INVALID;
    }
    /* Private to this process: a child the program starts must not hold its
     * sockets -- a listening one would keep the port taken after the program ended. Windows makes
     * them non-inheritable the same way (HANDLE_FLAG_INHERIT). SOCK_CLOEXEC where it exists
     * (Linux), closing the window another thread could fork in; fcntl after, everywhere. */
#ifdef SOCK_CLOEXEC
    int fd = socket(af, st | SOCK_CLOEXEC, 0);
#else
    int fd = socket(af, st, 0);
#endif
    if (fd < 0) {
        return PAL_SOCKET_INVALID;
    }
    pal_fd_set_private(fd);
    return fd;
}

int pal_socket_bind(pal_socket_t sock, int family, const char* addr, uint16_t port) {
    int one = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_storage sa;
    socklen_t sa_len = 0;
    return pal_posix_sockaddr(family, addr, port, &sa, &sa_len) && bind(sock, (struct sockaddr*)&sa, sa_len) == 0;
}

int pal_socket_listen(pal_socket_t sock, int backlog) {
    return listen(sock, backlog) == 0;
}

pal_socket_t pal_socket_accept(pal_socket_t sock) {
    int conn = accept(sock, NULL, NULL);
    if (conn < 0) {
        return PAL_SOCKET_INVALID;
    }
    pal_fd_set_private(conn);   /* as pal_socket_open */
    return conn;
}

int pal_socket_connect(pal_socket_t sock, int family, const char* addr, uint16_t port) {
    struct sockaddr_storage sa;
    socklen_t sa_len = 0;
    return pal_posix_sockaddr(family, addr, port, &sa, &sa_len) &&
           connect(sock, (struct sockaddr*)&sa, sa_len) == 0;
}

int pal_socket_connect_finish(pal_socket_t sock) {
    int err = 0;
    socklen_t len = sizeof(err);
    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &err, &len) != 0) {
        return 0;
    }
    if (err != 0) {
        errno = err;
        return 0;
    }
    return 1;
}

long pal_socket_send(pal_socket_t sock, const void* data, size_t len) {
    ssize_t n = send(sock, data, len, 0);
    return (n < 0) ? -1 : (long)n;
}

long pal_socket_recv(pal_socket_t sock, void* buf, size_t cap) {
    ssize_t n = recv(sock, buf, cap, 0);
    return (n < 0) ? -1 : (long)n;
}

long pal_socket_peek(pal_socket_t sock, void* buf, size_t cap) {
    ssize_t n = recv(sock, buf, cap, MSG_PEEK);
    return (n < 0) ? -1 : (long)n;
}

long pal_socket_sendto(pal_socket_t sock, int family, const char* addr, uint16_t port, const void* data,
                       size_t len) {
    struct sockaddr_storage sa;
    socklen_t sa_len = 0;
    if (!pal_posix_sockaddr(family, addr, port, &sa, &sa_len)) {
        return -1;
    }
    ssize_t n = sendto(sock, data, len, 0, (struct sockaddr*)&sa, sa_len);
    return (n < 0) ? -1 : (long)n;
}

long pal_socket_recvfrom(pal_socket_t sock, void* buf, size_t cap, char* from, size_t from_cap,
                         uint16_t* from_port) {
    struct sockaddr_storage sa;
    socklen_t sa_len = sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    ssize_t n = recvfrom(sock, buf, cap, 0, (struct sockaddr*)&sa, &sa_len);
    if (n >= 0) {
        pal_posix_sockaddr_text((const struct sockaddr*)&sa, from, from_cap, from_port);
    }
    return (n < 0) ? -1 : (long)n;
}

int pal_socket_set_option(pal_socket_t sock, int level, int option, int value) {
    return setsockopt(sock, level, option, &value, sizeof(value)) == 0;
}

int pal_socket_local_port(pal_socket_t sock, uint16_t* out_port) {
    struct sockaddr_storage sa;
    socklen_t len = sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    if (getsockname(sock, (struct sockaddr*)&sa, &len) != 0) {
        return 0;
    }
    char unused[128];
    pal_posix_sockaddr_text((const struct sockaddr*)&sa, unused, sizeof(unused), out_port);
    return 1;
}

int pal_socket_peer_addr(pal_socket_t sock, char* out, size_t cap, uint16_t* out_port) {
    struct sockaddr_storage sa;
    socklen_t len = sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    out[0] = '\0';
    *out_port = 0;
    if (getpeername(sock, (struct sockaddr*)&sa, &len) != 0) {
        return 0;
    }
    pal_posix_sockaddr_text((const struct sockaddr*)&sa, out, cap, out_port);
    return out[0] != '\0';
}

int pal_socket_set_blocking(pal_socket_t sock, int blocking) {
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags < 0) {
        return 0;
    }
    flags = blocking ? (flags & ~O_NONBLOCK) : (flags | O_NONBLOCK);
    return fcntl(sock, F_SETFL, flags) == 0;
}

int pal_socket_wait(pal_socket_t sock, int for_write, int64_t timeout_ms) {
    struct pollfd p;
    p.fd = sock;
    p.events = (short)(for_write ? POLLOUT : POLLIN);
    p.revents = 0;
    int limit = timeout_ms < 0 ? -1 : (timeout_ms > 0x7FFFFFFF ? 0x7FFFFFFF : (int)timeout_ms);
    for (;;) {
        int rc = poll(&p, 1, limit);
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        return rc < 0 ? -1 : (rc > 0 ? 1 : 0);
    }
}

void pal_socket_shutdown(pal_socket_t sock) {
    (void)shutdown(sock, SHUT_RDWR);
}

#if defined(PAL_POLLER_EPOLL)

/* epoll: one registration per descriptor, armed with EPOLLONESHOT; the wake is an eventfd
 * registered level-triggered under a token no socket uses (the poller itself). */
struct pal_poller {
    int ep;
    int wake_fd;
};

pal_poller_t* pal_poller_open(void) {
    pal_poller_t* p = (pal_poller_t*)calloc(1, sizeof(*p));
    if (p == NULL) {
        return NULL;
    }
    p->ep = epoll_create1(EPOLL_CLOEXEC);
    p->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.ptr = p;
    if (p->ep < 0 || p->wake_fd < 0 || epoll_ctl(p->ep, EPOLL_CTL_ADD, p->wake_fd, &ev) != 0) {
        int saved = errno;
        if (p->ep >= 0) {
            close(p->ep);
        }
        if (p->wake_fd >= 0) {
            close(p->wake_fd);
        }
        free(p);
        errno = saved;
        return NULL;
    }
    return p;
}

int pal_poller_add(pal_poller_t* p, pal_socket_t sock, uint32_t interest, void* token) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLONESHOT | EPOLLRDHUP;
    if (interest & PAL_POLL_READ) {
        ev.events |= EPOLLIN;
    }
    if (interest & PAL_POLL_WRITE) {
        ev.events |= EPOLLOUT;
    }
    ev.data.ptr = token;
    /* A descriptor already known (armed, or disarmed by its last event) is modified; a new
     * one is added. */
    if (epoll_ctl(p->ep, EPOLL_CTL_MOD, sock, &ev) == 0) {
        return 1;
    }
    return errno == ENOENT && epoll_ctl(p->ep, EPOLL_CTL_ADD, sock, &ev) == 0;
}

int pal_poller_remove(pal_poller_t* p, pal_socket_t sock) {
    struct epoll_event ev;                          /* ignored, but older kernels want one */
    memset(&ev, 0, sizeof(ev));
    return epoll_ctl(p->ep, EPOLL_CTL_DEL, sock, &ev) == 0 || errno == ENOENT;
}

int pal_poller_wait(pal_poller_t* p, pal_poll_event_t* out, int cap, int64_t timeout_ms) {
    struct epoll_event evs[64];
    int room = cap < 64 ? cap : 64;
    if (room <= 0) {
        return 0;
    }
    int limit = timeout_ms < 0 ? -1 : (timeout_ms > 0x7FFFFFFF ? 0x7FFFFFFF : (int)timeout_ms);
    int n;
    do {
        n = epoll_wait(p->ep, evs, room, limit);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        return -1;
    }
    int count = 0;
    for (int i = 0; i < n; ++i) {
        if (evs[i].data.ptr == p) {
            uint64_t drained;
            while (read(p->wake_fd, &drained, sizeof(drained)) > 0) {
            }
            continue;
        }
        uint32_t e = 0;
        if (evs[i].events & EPOLLIN) {
            e |= PAL_POLL_READ;
        }
        if (evs[i].events & EPOLLOUT) {
            e |= PAL_POLL_WRITE;
        }
        if (evs[i].events & (EPOLLHUP | EPOLLRDHUP)) {
            e |= PAL_POLL_HUP;
        }
        if (evs[i].events & EPOLLERR) {
            e |= PAL_POLL_ERROR;
        }
        out[count].token = evs[i].data.ptr;
        out[count].events = e;
        ++count;
    }
    return count;
}

void pal_poller_wake(pal_poller_t* p) {
    uint64_t one = 1;
    (void)!write(p->wake_fd, &one, sizeof(one));    /* full counter: a wake is pending anyway */
}

void pal_poller_close(pal_poller_t* p) {
    if (p == NULL) {
        return;
    }
    close(p->wake_fd);
    close(p->ep);
    free(p);
}

#elif defined(PAL_POLLER_KQUEUE)

/* kqueue: one filter per direction, each armed with EV_ONESHOT; the wake is an EVFILT_USER
 * event with EV_CLEAR, so that one wait consumes every trigger before it. */
struct pal_poller {
    int kq;
};

#define PAL_POLLER_WAKE_IDENT 1

pal_poller_t* pal_poller_open(void) {
    pal_poller_t* p = (pal_poller_t*)calloc(1, sizeof(*p));
    if (p == NULL) {
        return NULL;
    }
    p->kq = kqueue();
    struct kevent ch;
    EV_SET(&ch, PAL_POLLER_WAKE_IDENT, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
    if (p->kq < 0 || kevent(p->kq, &ch, 1, NULL, 0, NULL) != 0) {
        int saved = errno;
        if (p->kq >= 0) {
            close(p->kq);
        }
        free(p);
        errno = saved;
        return NULL;
    }
    (void)fcntl(p->kq, F_SETFD, FD_CLOEXEC);
    return p;
}

int pal_poller_add(pal_poller_t* p, pal_socket_t sock, uint32_t interest, void* token) {
    struct kevent ch[2];
    int n = 0;
    if (interest & PAL_POLL_READ) {
        EV_SET(&ch[n++], (uintptr_t)sock, EVFILT_READ, EV_ADD | EV_ONESHOT, 0, 0, token);
    }
    if (interest & PAL_POLL_WRITE) {
        EV_SET(&ch[n++], (uintptr_t)sock, EVFILT_WRITE, EV_ADD | EV_ONESHOT, 0, 0, token);
    }
    if (n == 0) {
        return pal_poller_remove(p, sock);
    }
    /* A direction left out stays as it was: armed, it may report once more -- a spurious
     * event the contract allows. */
    return kevent(p->kq, ch, n, NULL, 0, NULL) == 0;
}

int pal_poller_remove(pal_poller_t* p, pal_socket_t sock) {
    /* One filter at a time: a batch stops at the first absent one (ENOENT). */
    struct kevent ch;
    EV_SET(&ch, (uintptr_t)sock, EVFILT_READ, EV_DELETE, 0, 0, NULL);
    int ok = kevent(p->kq, &ch, 1, NULL, 0, NULL) == 0 || errno == ENOENT;
    EV_SET(&ch, (uintptr_t)sock, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
    ok = (kevent(p->kq, &ch, 1, NULL, 0, NULL) == 0 || errno == ENOENT) && ok;
    return ok;
}

int pal_poller_wait(pal_poller_t* p, pal_poll_event_t* out, int cap, int64_t timeout_ms) {
    struct kevent evs[64];
    int room = cap < 64 ? cap : 64;
    if (room <= 0) {
        return 0;
    }
    struct timespec ts;
    struct timespec* limit = NULL;
    if (timeout_ms >= 0) {
        ts.tv_sec = (time_t)(timeout_ms / 1000);
        ts.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
        limit = &ts;
    }
    int n;
    do {
        n = kevent(p->kq, NULL, 0, evs, room, limit);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        return -1;
    }
    int count = 0;
    for (int i = 0; i < n; ++i) {
        if (evs[i].filter == EVFILT_USER) {
            continue;
        }
        uint32_t e = evs[i].filter == EVFILT_WRITE ? PAL_POLL_WRITE : PAL_POLL_READ;
        if (evs[i].flags & EV_EOF) {
            e |= PAL_POLL_HUP;
            if (evs[i].fflags != 0) {
                e |= PAL_POLL_ERROR;                /* fflags holds the socket's error */
            }
        }
        if (evs[i].flags & EV_ERROR) {
            e = PAL_POLL_ERROR;                     /* the registration itself failed */
        }
        out[count].token = evs[i].udata;
        out[count].events = e;
        ++count;
    }
    return count;
}

void pal_poller_wake(pal_poller_t* p) {
    struct kevent ch;
    EV_SET(&ch, PAL_POLLER_WAKE_IDENT, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
    (void)kevent(p->kq, &ch, 1, NULL, 0, NULL);
}

void pal_poller_close(pal_poller_t* p) {
    if (p == NULL) {
        return;
    }
    close(p->kq);
    free(p);
}

#else

/* No poller on this system: the caller keeps a thread per blocking call. */
struct pal_poller {
    int unused;
};

pal_poller_t* pal_poller_open(void) {
    errno = ENOSYS;
    return NULL;
}

int pal_poller_add(pal_poller_t* p, pal_socket_t sock, uint32_t interest, void* token) {
    (void)p, (void)sock, (void)interest, (void)token;
    errno = ENOSYS;
    return 0;
}

int pal_poller_remove(pal_poller_t* p, pal_socket_t sock) {
    (void)p, (void)sock;
    return 0;
}

int pal_poller_wait(pal_poller_t* p, pal_poll_event_t* out, int cap, int64_t timeout_ms) {
    (void)p, (void)out, (void)cap, (void)timeout_ms;
    errno = ENOSYS;
    return -1;
}

void pal_poller_wake(pal_poller_t* p) {
    (void)p;
}

void pal_poller_close(pal_poller_t* p) {
    (void)p;
}

#endif

/* /dev/urandom, on every POSIX system this VM runs on: no call that one of them lacks. */
int pal_random_bytes(void* out, size_t n) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return 0;
    }
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (uint8_t*)out + got, n - got);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            break;
        }
        got += (size_t)r;
    }
    close(fd);
    return got == n;
}

int pal_net_resolve(const char* host, void (*fn)(const char* addr, void* ctx), void* ctx) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    struct addrinfo* res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0) {
        return 0;
    }
    for (struct addrinfo* it = res; it != NULL; it = it->ai_next) {
        char text[128];
        uint16_t unused_port;
        pal_posix_sockaddr_text(it->ai_addr, text, sizeof(text), &unused_port);
        if (text[0] != '\0') {
            fn(text, ctx);
        }
    }
    freeaddrinfo(res);
    return 1;
}

/* ---- Network address formatting -------- */
int pal_format_ipv6(const unsigned char addr[16], char* out, size_t out_cap) {
    if (out == NULL || out_cap < INET6_ADDRSTRLEN) {
        return 0;
    }
    return inet_ntop(AF_INET6, addr, out, (socklen_t)out_cap) != NULL;
}

/* ---- Environment variables ------------
 * `environ` is declared by no header under strict C99 (glibc needs
 * _GNU_SOURCE, macOS never declares it), hence the explicit extern. */
extern char** environ;

char* pal_env_get(const char* name) {
    const char* value = getenv(name);
    if (value == NULL) {
        return NULL;
    }
    size_t len = strlen(value);
    char* copy = (char*)malloc(len + 1);
    if (copy != NULL) {
        memcpy(copy, value, len + 1);
    }
    return copy;
}

int pal_env_set(const char* name, const char* value) {
    return setenv(name, value, 1) == 0;
}

int pal_env_unset(const char* name) {
    return unsetenv(name) == 0;
}

char* pal_exe_path(void) {
    char raw[4096];
#if defined(__APPLE__)
    uint32_t size = (uint32_t)sizeof(raw);
    if (_NSGetExecutablePath(raw, &size) != 0) {
        return NULL;                                /* longer than the buffer */
    }
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", raw, sizeof(raw) - 1);
    if (n <= 0 || (size_t)n >= sizeof(raw) - 1) {
        return NULL;
    }
    raw[n] = '\0';
#else
    return NULL;
#endif
    return realpath(raw, NULL);                     /* malloc'd, the links resolved */
}

void pal_env_for_each_name(void (*fn)(const char* name, size_t len, void* ctx), void* ctx) {
    for (char** e = environ; *e != NULL; e++) {
        const char* eq = strchr(*e, '=');
        fn(*e, eq ? (size_t)(eq - *e) : strlen(*e), ctx);
    }
}

/* ---- File metadata and directory listing ------------------------------------ */
#if defined(__APPLE__)
#define PAL_POSIX_MTIME_NS(st) ((int64_t)(st).st_mtimespec.tv_sec * 1000000000LL + (int64_t)(st).st_mtimespec.tv_nsec)
#else
#define PAL_POSIX_MTIME_NS(st) ((int64_t)(st).st_mtim.tv_sec * 1000000000LL + (int64_t)(st).st_mtim.tv_nsec)
#endif

int pal_file_info(const char* path, int follow_symlinks, pal_file_info_t* out) {
    struct stat st;
    if ((follow_symlinks ? stat(path, &st) : lstat(path, &st)) != 0) {
        return 0;
    }
    if (S_ISLNK(st.st_mode)) {
        out->type = PAL_FILE_TYPE_SYMLINK;
    } else if (S_ISDIR(st.st_mode)) {
        out->type = PAL_FILE_TYPE_DIRECTORY;
    } else if (S_ISREG(st.st_mode)) {
        out->type = PAL_FILE_TYPE_FILE;
    } else {
        out->type = PAL_FILE_TYPE_OTHER;
    }
    out->size = (int64_t)st.st_size;
    out->mtime_ns = PAL_POSIX_MTIME_NS(st);
    return 1;
}

struct pal_dir {
    DIR* d;
};

pal_dir_t* pal_dir_open(const char* path) {
    DIR* d = opendir(path);
    if (d == NULL) {
        return NULL;
    }
    pal_dir_t* dir = (pal_dir_t*)malloc(sizeof(pal_dir_t));
    if (dir == NULL) {
        closedir(d);
        return NULL;
    }
    dir->d = d;
    return dir;
}

const char* pal_dir_next(pal_dir_t* dir) {
    struct dirent* ent;
    while ((ent = readdir(dir->d)) != NULL) {
        if (strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) {
            return ent->d_name;
        }
    }
    return NULL;
}

void pal_dir_close(pal_dir_t* dir) {
    if (dir != NULL) {
        closedir(dir->d);
        free(dir);
    }
}

const char* pal_path_separator(void) {
    return "/";
}

char pal_path_list_separator(void) {
    return ':';
}

/* ---- Filesystem operations --------------- */
FILE* pal_fopen(const char* path, const char* mode) {
    FILE* f = fopen(path, mode);
    if (f != NULL) {
        pal_fd_set_private(fileno(f));   /* a child does not get the program's files */
    }
    return f;
}

FILE* pal_fopen_read_write(const char* path) {
    int fd = open(path, O_RDWR | O_CREAT, 0666);
    if (fd < 0) {
        return NULL;
    }
    pal_fd_set_private(fd);
    FILE* f = fdopen(fd, "r+b");
    if (f == NULL) {
        int saved = errno;
        close(fd);
        errno = saved;
    }
    return f;
}

/* mkdir(path), an existing directory accepted -- a link to one too -- but not
 * a file or anything else that is not a directory there. Its cause is the one
 * of mkdir -p: EEXIST for the last element, ENOTDIR for a parent. */
static int pal_posix_mkdir_existing_ok(const char* path, mode_t mode, int parent) {
    if (mkdir(path, mode) == 0) {
        return 1;
    }
    if (errno != EEXIST) {
        return 0;
    }
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        return 1;
    }
    errno = parent ? ENOTDIR : EEXIST;
    return 0;
}

/* mkdir -p, as os.makedirs(path, exist_ok=True): each prefix in turn, an
 * existing directory tolerated, any other failure fatal at once -- a file
 * where a directory goes among them. Each directory created gets `mode`
 * (masked by the umask). */
static int pal_posix_mkdir_all(const char* path, mode_t mode) {
    char buf[4096];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) {
        return 0;
    }
    memcpy(buf, path, len + 1);
    for (size_t i = 1; i < len; i++) {
        if (buf[i] != '/') {
            continue;
        }
        buf[i] = '\0';
        if (buf[0] != '\0' && !pal_posix_mkdir_existing_ok(buf, mode, 1)) {
            return 0;
        }
        buf[i] = '/';
    }
    return pal_posix_mkdir_existing_ok(buf, mode, 0);
}

int pal_fs_mkdir(const char* path, int parents) {
    return parents ? pal_posix_mkdir_all(path, 0777) : (mkdir(path, 0777) == 0);
}

int pal_fs_mkdir_mode(const char* path, int parents, int mode) {
    int ok = parents ? pal_posix_mkdir_all(path, (mode_t)mode) : (mkdir(path, (mode_t)mode) == 0);
    struct stat st;
    return ok && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int pal_fs_replace(const char* src, const char* dst) {
    return rename(src, dst) == 0;
}

int pal_fs_is_executable(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

int pal_fs_mode(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) {
        return -1;
    }
    return (int)(st.st_mode & 07777);
}

int pal_fs_is_private(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) {
        return -1;
    }
    return st.st_uid == geteuid() && (st.st_mode & 077) == 0;
}

int pal_fs_set_mode(const char* path, int mode) {
    return chmod(path, (mode_t)(mode & 07777)) == 0;
}

int pal_fs_copy_mode(const char* src, const char* dst) {
    struct stat st;
    return stat(src, &st) == 0 && chmod(dst, st.st_mode & 07777) == 0;
}

/* shutil.rmtree: lstat-based, so a symlink in the tree is unlinked, never
 * followed. */
static int pal_posix_remove_all(const char* path) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        return 0;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path) == 0;
    }
    DIR* dir = opendir(path);
    if (dir == NULL) {
        return 0;
    }
    int ok = 1;
    struct dirent* entry;
    while (ok && (entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char child[4096];
        int n = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(child)) {
            ok = 0;
            break;
        }
        ok = pal_posix_remove_all(child);
    }
    closedir(dir);
    return ok && rmdir(path) == 0;
}

int pal_fs_rmdir(const char* path, int recursive) {
    return recursive ? pal_posix_remove_all(path) : (rmdir(path) == 0);
}

int pal_fs_remove(const char* path) {
    return unlink(path) == 0;
}

int pal_fs_rename(const char* src, const char* dst) {
    return rename(src, dst) == 0;
}

int pal_fs_chdir(const char* path) {
    return chdir(path) == 0;
}

int pal_fs_symlink(const char* target, const char* link) {
    return symlink(target, link) == 0;
}

int pal_fs_readlink(const char* link, char* buf, size_t cap) {
    if (cap == 0) {
        return 0;
    }
    ssize_t n = readlink(link, buf, cap - 1);
    if (n < 0) {
        return 0;
    }
    buf[n] = '\0';
    return 1;
}

int pal_fs_default_temp_dir(char* buf, size_t cap) {
    return snprintf(buf, cap, "/tmp") < (int)cap;
}

/* A small xorshift32, seeded from the clock and the pid, for mkdtemp's
 * suffix case only (libc has no mkdtemps) -- deliberately not the `random`
 * module's generator, which a program can seed and observe. */
static uint32_t g_pal_posix_tmp_rand = 0;

static uint32_t pal_posix_tmp_rand_next(void) {
    if (g_pal_posix_tmp_rand == 0) {
        g_pal_posix_tmp_rand = (uint32_t)pal_time_monotonic_ns() ^ (uint32_t)getpid() ^ 0x9E3779B9u;
        if (g_pal_posix_tmp_rand == 0) {
            g_pal_posix_tmp_rand = 1;
        }
    }
    uint32_t x = g_pal_posix_tmp_rand;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_pal_posix_tmp_rand = x;
    return x;
}

FILE* pal_fs_mkstemp(const char* dir, const char* prefix, const char* suffix, char* out_path, size_t cap) {
    int n = snprintf(out_path, cap, "%s/%sXXXXXX%s", dir, prefix, suffix);
    if (n < 0 || (size_t)n >= cap) {
        return NULL;
    }
    int fd = mkstemps(out_path, (int)strlen(suffix));
    if (fd < 0) {
        return NULL;
    }
    FILE* fh = fdopen(fd, "w+b"); /* binary, like every io.file stream */
    if (fh == NULL) {
        close(fd);
        unlink(out_path);
    }
    return fh;
}

int pal_fs_mkdtemp(const char* dir, const char* prefix, const char* suffix, char* out_path, size_t cap) {
    if (suffix[0] == '\0') {
        int n = snprintf(out_path, cap, "%s/%sXXXXXX", dir, prefix);
        return n >= 0 && (size_t)n < cap && mkdtemp(out_path) != NULL;
    }
    /* No mkdtemps in libc: random candidates, mode 0700, retried only on a
     * genuine collision (EEXIST) -- tempfile.mkdtemp's own approach. */
    static const char kAlnum[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    for (int attempt = 0; attempt < 100; attempt++) {
        char rand6[7];
        for (int i = 0; i < 6; i++) {
            rand6[i] = kAlnum[pal_posix_tmp_rand_next() % (sizeof(kAlnum) - 1)];
        }
        rand6[6] = '\0';
        int n = snprintf(out_path, cap, "%s/%s%s%s", dir, prefix, rand6, suffix);
        if (n < 0 || (size_t)n >= cap) {
            return 0;
        }
        if (mkdir(out_path, 0700) == 0) {
            return 1;
        }
        if (errno != EEXIST) {
            return 0;
        }
    }
    return 0;
}

struct pal_file_lock {
    int fd;
};

int pal_fs_lock(const char* path, int exclusive, int blocking, pal_file_lock_t** out) {
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0644);   /* a child does not hold the lock */
    if (fd < 0) {
        return 0;
    }
    int op = (exclusive ? LOCK_EX : LOCK_SH) | (blocking ? 0 : LOCK_NB);
    if (flock(fd, op) != 0) {
        int would_block = (errno == EWOULDBLOCK);
        close(fd);
        return would_block ? -1 : 0;
    }
    pal_file_lock_t* lock = (pal_file_lock_t*)malloc(sizeof(pal_file_lock_t));
    if (lock == NULL) {
        flock(fd, LOCK_UN);
        close(fd);
        return 0;
    }
    lock->fd = fd;
    *out = lock;
    return 1;
}

void pal_fs_unlock(pal_file_lock_t* lock) {
    if (lock != NULL) {
        flock(lock->fd, LOCK_UN);
        close(lock->fd);
        free(lock);
    }
}

/* ---- File descriptors, pipes and redirection -------------------------------- */
long pal_fd_read(int fd, void* buf, size_t len) {
    for (;;) {
        ssize_t n = read(fd, buf, len);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        return (n < 0) ? -1 : (long)n;
    }
}

int pal_fd_write_all(int fd, const void* data, size_t len) {
    const char* p = (const char*)data;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return 0;
        }
        p += n;
        len -= (size_t)n;
    }
    return 1;
}

void pal_fd_close(int fd) {
    if (fd >= 0) {
        close(fd);
    }
}

int pal_fd_set_private(int fd) {
    int flags = fcntl(fd, F_GETFD);
    return flags >= 0 && fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

int pal_fd_dup_private(int fd) {
    int copy = dup(fd);
    if (copy >= 0) {
        pal_fd_set_private(copy);
    }
    return copy;
}

int pal_fd_pipe(int fds[2]) {
    return pipe(fds) == 0;
}

int pal_fd_redirect(int from, int to) {
    return dup2(from, to) >= 0;
}

int pal_fd_open_null(int writable) {
    return open("/dev/null", writable ? O_WRONLY : O_RDONLY);
}

int pal_fd_create(const char* path) {
    return open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
}

int pal_fd_wait_readable(const int* fds, int n, int* readable) {
    struct pollfd pfd[8];
    if (n <= 0 || n > 8) {
        return -1;
    }
    for (int k = 0; k < n; k++) {
        pfd[k].fd = fds[k];
        pfd[k].events = POLLIN;
        pfd[k].revents = 0;
    }
    for (;;) {
        if (poll(pfd, (nfds_t)n, -1) >= 0) {
            break;
        }
        if (errno != EINTR) {
            return -1;
        }
    }
    int count = 0;
    for (int k = 0; k < n; k++) {
        readable[k] = (pfd[k].revents & (POLLIN | POLLHUP | POLLERR)) != 0;
        count += readable[k];
    }
    return count;
}

int pal_fd_ready(int fd, int64_t timeout_ms) {
    struct pollfd p;
    p.fd = fd;
    p.events = POLLIN;
    p.revents = 0;
    int ms = timeout_ms < 0 ? 0 : timeout_ms > 0x7FFFFFFF ? 0x7FFFFFFF : (int)timeout_ms;
    int r;
    do {
        r = poll(&p, 1, ms);
    } while (r < 0 && errno == EINTR);
    /* POLLHUP: the writer is gone -- a read returns at once (end). */
    return r > 0 && (p.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0;
}

/* ---- Child processes ---------------- */
struct pal_process {
    pid_t pid;
    /* the child leads its own process group, which pal_process_kill ends whole: a shell's
     * line runs its commands as children (dash always, bash for a compound line), and killing
     * the shell alone would leave them running with the output pipe held open -- an
     * output_timeout would wait for them. Not when the child's standard input is a terminal:
     * in a group of its own, a read of it would stop the child (SIGTTIN) and a wait without
     * delay would never end; such a child keeps this process's group, and the terminal's
     * Ctrl-C, as before -- unless the spawn asked for a group of its own (spec->new_group). */
    int own_group;
    int reaped;      /* waitpid gave its status: its pid may already name another process */
};

/* The child's end of one standard stream per `mode` (returned; -1 when the
 * stream is inherited or on failure) and this process's end of a pipe in
 * *parent_fd (-1 if none). `for_write`: the child's stdin, which the parent
 * writes. */
static int pal_posix_setup_stream(int mode, int for_write, int* parent_fd) {
    *parent_fd = -1;
    if (mode == PAL_STDIO_INHERIT) {
        return -1;
    }
    /* Every descriptor made here is private from the start (FD_CLOEXEC): another thread of
     * the VM that forks before this spawn's own fork must not hand a copy to its child -- a
     * copied write end of this child's stdin would keep it from ever seeing the end of its
     * input (as with parallel workers that each start processes). The child's dup2 onto 0, 1 and 2 clears the
     * flag on the copies it keeps. */
    if (mode == PAL_STDIO_NULL) {
        return open("/dev/null", (for_write ? O_RDONLY : O_WRONLY) | O_CLOEXEC);
    }
    int fds[2];
    if (pipe(fds) != 0) {
        return -1;
    }
    pal_fd_set_private(fds[0]);
    pal_fd_set_private(fds[1]);
    if (for_write) {
        *parent_fd = fds[1];
        return fds[0];
    }
    *parent_fd = fds[0];
    return fds[1];
}

static int32_t pal_posix_exit_code(int status) {
    return WIFSIGNALED(status) ? -(int32_t)WTERMSIG(status) : (int32_t)WEXITSTATUS(status);
}

/* The file execvp would run for `name`, found in the parent: after fork the child of a
 * process with threads may only call async-signal-safe functions, and execvp's search of
 * PATH may allocate (under malloc stack logging it then waits for good on a lock another
 * thread held at the fork). The rules are execvp's: a name with a '/' is taken as it is;
 * otherwise each directory of PATH -- the new environment's when there is one -- in order, a
 * relative one from the child's working directory; a file found but not executable is
 * EACCES unless a later one runs. 0 with the path in `out`, else the errno of the failure. */
static int pal_posix_find_program(const char* name, char** envp, const char* cwd, char* out, size_t cap) {
    if (strchr(name, '/') != NULL) {
        if (strlen(name) >= cap) return ENAMETOOLONG;
        strcpy(out, name);
        return 0;
    }
    const char* path = NULL;
    if (envp != NULL) {
        for (char** e = envp; *e != NULL; e++) {
            if (strncmp(*e, "PATH=", 5) == 0) {
                path = *e + 5;
                break;
            }
        }
    } else {
        path = getenv("PATH");
    }
    if (path == NULL) {
        path = "/usr/bin:/bin";
    }
    int found_denied = 0;
    const char* p = path;
    for (;;) {
        const char* end = strchr(p, ':');
        size_t dlen = end != NULL ? (size_t)(end - p) : strlen(p);
        char dir[4096];
        if (dlen == 0) {
            strcpy(dir, ".");                       /* an empty entry is the working directory */
        } else if (dlen < sizeof(dir)) {
            memcpy(dir, p, dlen);
            dir[dlen] = '\0';
        } else {
            dir[0] = '\0';
        }
        if (dir[0] != '\0') {
            int n;
            if (dir[0] != '/' && cwd != NULL && cwd[0] != '\0') {
                n = snprintf(out, cap, "%s/%s/%s", cwd, dir, name);
            } else {
                n = snprintf(out, cap, "%s/%s", dir, name);
            }
            struct stat st;
            if (n > 0 && (size_t)n < cap && stat(out, &st) == 0 && S_ISREG(st.st_mode)) {
                if (access(out, X_OK) == 0) {
                    return 0;
                }
                found_denied = 1;
            }
        }
        if (end == NULL) break;
        p = end + 1;
    }
    return found_denied ? EACCES : ENOENT;
}

/* pal_process_spawn, and pal_pty_spawn's with `pty_slave` >= 0: the child's side of a
 * pseudo-terminal, which becomes its three standard streams and the controlling terminal
 * of a session of its own (spec->stdio and spec->new_group are then not read). */
static pal_process_t* pal_posix_spawn(const pal_spawn_spec_t* spec, int parent_fds[3], int pty_slave) {
    int child_fds[3];
    int failed = 0;
    for (int i = 0; i < 3; i++) {
        if (pty_slave >= 0) {
            child_fds[i] = -1;
            parent_fds[i] = -1;
            continue;
        }
        child_fds[i] = pal_posix_setup_stream(spec->stdio[i], i == 0, &parent_fds[i]);
        if (spec->stdio[i] != PAL_STDIO_INHERIT && child_fds[i] < 0) {
            failed = 1;
        }
    }
    pal_process_t* proc = failed ? NULL : (pal_process_t*)malloc(sizeof(pal_process_t));
    if (proc == NULL) {
        for (int i = 0; i < 3; i++) {
            pal_fd_close(child_fds[i]);
            pal_fd_close(parent_fds[i]);
            parent_fds[i] = -1;
        }
        return NULL;
    }

    /* argv: shell mode -> {"/bin/sh", "-c", program}; else {program, args...} */
    char** argv = (char**)malloc((size_t)(spec->arg_count + 4) * sizeof(char*));
    if (spec->shell) {
        argv[0] = (char*)"/bin/sh";
        argv[1] = (char*)"-c";
        argv[2] = (char*)spec->program;
        argv[3] = NULL;
    } else {
        argv[0] = (char*)spec->program;
        for (int i = 0; i < spec->arg_count; i++) {
            argv[1 + i] = (char*)spec->args[i];
        }
        argv[1 + spec->arg_count] = NULL;
    }
    char** envp = NULL;
    if (spec->env_count > 0) {
        envp = (char**)malloc((size_t)(spec->env_count + 1) * sizeof(char*));
        for (int i = 0; i < spec->env_count; i++) {
            envp[i] = (char*)spec->env[i];
        }
        envp[spec->env_count] = NULL;
    }

    /* Exec-failure pipe: its write end is
     * CLOEXEC, so a successful exec closes it and the parent reads EOF; a
     * failing child writes its errno first. That makes a missing program or
     * cwd a SYNCHRONOUS failure of the spawn, reported at once. */
    int errpipe[2];
    if (pipe(errpipe) != 0) {
        errpipe[0] = errpipe[1] = -1;
    } else {
        fcntl(errpipe[0], F_SETFD, FD_CLOEXEC);
        fcntl(errpipe[1], F_SETFD, FD_CLOEXEC);
    }

    /* On a pseudo-terminal the child leads a session, hence a group, of its own. */
    int own_group = pty_slave >= 0 || spec->new_group || !isatty(child_fds[0] >= 0 ? child_fds[0] : STDIN_FILENO);

    char exec_path[4096];
    int not_found = pal_posix_find_program(argv[0], envp, spec->cwd, exec_path, sizeof(exec_path));
    pid_t pid = -1;
    if (not_found != 0) {
        errno = not_found; /* no child: the spawn fails here, with execvp's cause */
    } else {
        pid = fork();
    }
    if (pid == 0) {
        /* Child. Every failure ends in _exit(127), never exit(): that would
         * flush the parent's inherited stdio buffers a second time. */
        if (pty_slave >= 0) {
            /* A session of its own, whose controlling terminal is the pseudo-terminal: the
             * terminal's Ctrl-C and hang-up reach it, and it reads the terminal without
             * being stopped. (setpgid first would make setsid fail: a group's leader
             * cannot start a session.) */
            int err = 0;
            if (setsid() < 0 || ioctl(pty_slave, TIOCSCTTY, 0) != 0) {
                err = errno;
            }
            for (int i = 0; err == 0 && i < 3; i++) {
                if (dup2(pty_slave, i) < 0) {
                    err = errno;
                }
            }
            if (err != 0) {
                if (errpipe[1] >= 0) {
                    ssize_t unused = write(errpipe[1], &err, sizeof(err));
                    (void)unused;
                }
                _exit(127);
            }
            if (pty_slave <= 2) {
                /* already a standard number: dup2 onto itself did not clear its FD_CLOEXEC */
                fcntl(pty_slave, F_SETFD, fcntl(pty_slave, F_GETFD) & ~FD_CLOEXEC);
            }
        } else if (own_group) {
            setpgid(0, 0);
        }
        if (errpipe[0] >= 0) {
            close(errpipe[0]);
        }
        static const int std_fds[3] = {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO};
        for (int i = 0; i < 3; i++) {
            if (child_fds[i] == std_fds[i]) {
                /* already the standard number: dup2 would not clear its FD_CLOEXEC */
                fcntl(std_fds[i], F_SETFD, fcntl(std_fds[i], F_GETFD) & ~FD_CLOEXEC);
            } else if (child_fds[i] >= 0) {
                dup2(child_fds[i], std_fds[i]);
                close(child_fds[i]);
            }
            if (parent_fds[i] >= 0) {
                close(parent_fds[i]);
            }
        }
        if (spec->cwd != NULL && spec->cwd[0] != '\0' && chdir(spec->cwd) != 0) {
            int err = errno;
            if (errpipe[1] >= 0) {
                ssize_t unused = write(errpipe[1], &err, sizeof(err));
                (void)unused;
            }
            _exit(127);
        }
        if (envp != NULL) {
            environ = envp;
        }
        pal_runtime_undo_in_child();
        execv(exec_path, argv);
        {
            int err = errno;
            if (errpipe[1] >= 0) {
                ssize_t unused = write(errpipe[1], &err, sizeof(err));
                (void)unused;
            }
        }
        _exit(127);
    }

    free(argv);
    free(envp);
    if (errpipe[1] >= 0) {
        close(errpipe[1]);
    }
    for (int i = 0; i < 3; i++) {
        pal_fd_close(child_fds[i]);
    }
    int spawn_failed = (pid < 0);
    int cause = spawn_failed ? errno : 0;
    if (pid > 0 && errpipe[0] >= 0) {
        int spawn_errno = 0;
        ssize_t got = read(errpipe[0], &spawn_errno, sizeof(spawn_errno));
        spawn_failed = (got == (ssize_t)sizeof(spawn_errno));
        if (spawn_failed) {
            cause = spawn_errno; /* why the child's chdir or exec failed */
            int status;
            waitpid(pid, &status, 0); /* reap: the child already _exit(127)'d */
        }
    }
    if (errpipe[0] >= 0) {
        close(errpipe[0]);
    }
    if (spawn_failed) {
        for (int i = 0; i < 3; i++) {
            pal_fd_close(parent_fds[i]);
            parent_fds[i] = -1;
        }
        free(proc);
        errno = cause; /* the caller's pal_os_error_take reads it */
        return NULL;
    }
    /* This process's pipe ends are private since their creation (pal_posix_setup_stream):
     * a later child, or one another thread forks meanwhile, does not inherit them. */
    proc->pid = pid;
    proc->own_group = own_group;
    proc->reaped = 0;
    if (own_group && pty_slave < 0) {
        setpgid(pid, pid);   /* also here: a kill before the child ran its own setpgid finds the group */
    }
    /* On a pseudo-terminal the child's setsid made its group, before the exec this spawn
     * waited for (the exec-failure pipe): the group exists by now. */
    return proc;
}

pal_process_t* pal_process_spawn(const pal_spawn_spec_t* spec, int parent_fds[3]) {
    return pal_posix_spawn(spec, parent_fds, -1);
}

int pal_process_wait(pal_process_t* p, int32_t* out_code) {
    int status = 0;
    if (waitpid(p->pid, &status, 0) != p->pid) {
        return 0;
    }
    p->reaped = 1;
    *out_code = pal_posix_exit_code(status);
    return 1;
}

int pal_process_poll(pal_process_t* p, int32_t* out_code) {
    int status = 0;
    pid_t r = waitpid(p->pid, &status, WNOHANG);
    if (r == p->pid) {
        p->reaped = 1;
        *out_code = pal_posix_exit_code(status);
        return 1;
    }
    return (r == 0) ? 0 : -1;
}

int pal_process_kill(pal_process_t* p) {
    if (p->own_group && kill(-p->pid, SIGKILL) == 0) {
        return 1;
    }
    return kill(p->pid, SIGKILL) == 0;
}

int pal_process_signal(pal_process_t* p, int os_signum) {
    return os_signum >= 0 && kill(p->pid, os_signum) == 0;
}

int pal_process_terminate(pal_process_t* p) {
    if (p->own_group) {
        /* the group outlives its leader: what the child started is still in it once
         * the child is reaped, and a pgid is not reused while a member remains */
        if (kill(-p->pid, SIGTERM) == 0 || errno == ESRCH) {
            return 1;
        }
        return 0;
    }
    if (p->reaped) {
        return 1;   /* its pid may name another process now: nothing left to ask */
    }
    return kill(p->pid, SIGTERM) == 0 || errno == ESRCH;
}

int pal_process_group_alive(pal_process_t* p) {
    if (p->own_group) {
        /* EPERM: a member that changed its user still runs */
        return kill(-p->pid, 0) == 0 || errno == EPERM;
    }
    return !p->reaped;
}

int pal_process_end_signal(const pal_process_t* p) {
    (void)p;   /* the wait status carries the signal */
    return 0;
}

int64_t pal_process_id(const pal_process_t* p) {
    return (int64_t)p->pid;
}

void pal_process_free(pal_process_t* p) {
    free(p);
}

/* ---- Pseudo-terminals ---------------- */
/* How long a call waits before it looks again at a hang-up and at the child's end. */
#define PAL_POSIX_PTY_SLICE_MS 50

struct pal_pty {
    int master;       /* this process's side, non-blocking; -1 once closed */
    int keeper;       /* the child's side, held open here while the child runs: without it
                       * macOS drops what the child wrote and nobody read yet when the child,
                       * the last to hold that side, ends. -1 once closed */
    pal_process_t* proc;
    pthread_mutex_t lock;   /* the four fields below, and the closing of the descriptors */
    int hung_up;      /* pal_pty_hangup was called */
    int busy;         /* calls under way on `master` */
    int ended;        /* the end of the output was read */
    uint64_t keeper_closed_ns;   /* when `keeper` was closed, the child having ended */
    pthread_mutex_t take_lock;   /* every read of `master`, and the four fields below: what
                                  * a wait kept (pal_pty_keep) goes out before what follows */
    unsigned char* kept;  /* what pal_pty_keep read and no pal_pty_read has given yet */
    size_t kept_off;      /* the first byte not given */
    size_t kept_len;      /* the end of what was kept */
    size_t kept_cap;
};

int pal_pty_available(void) {
#if defined(__EMSCRIPTEN__)
    return 0;
#else
    return 1;
#endif
}

/* Caller holds t->lock. */
static void pal_posix_pty_close_locked(pal_pty_t* t) {
    if (t->master >= 0) {
        close(t->master);
        t->master = -1;
    }
    if (t->keeper >= 0) {
        close(t->keeper);
        t->keeper = -1;
    }
}

/* A call on the terminal begins: 0 once hung up. Ended by pal_posix_pty_leave, which closes
 * the descriptors when a hang-up came meanwhile and this call was the last. */
static int pal_posix_pty_enter(pal_pty_t* t) {
    pthread_mutex_lock(&t->lock);
    int ok = !t->hung_up;
    if (ok) {
        t->busy++;
    }
    pthread_mutex_unlock(&t->lock);
    return ok;
}

static void pal_posix_pty_leave(pal_pty_t* t) {
    pthread_mutex_lock(&t->lock);
    t->busy--;
    if (t->hung_up && t->busy == 0) {
        pal_posix_pty_close_locked(t);
    }
    pthread_mutex_unlock(&t->lock);
}

static int pal_posix_pty_hung_up(pal_pty_t* t) {
    pthread_mutex_lock(&t->lock);
    int r = t->hung_up;
    pthread_mutex_unlock(&t->lock);
    return r;
}

/* Whether the child has ended, without taking its status from pal_process_wait: waitid
 * with WNOWAIT leaves it to be reaped. A child already reaped has ended. */
static int pal_posix_pty_child_ended(pal_pty_t* t) {
    if (t->proc->reaped) {
        return 1;
    }
    siginfo_t info;
    memset(&info, 0, sizeof(info));
    int r;
    do {
        r = waitid(P_PID, (id_t)t->proc->pid, &info, WEXITED | WNOHANG | WNOWAIT);
    } while (r < 0 && errno == EINTR);
    if (r < 0) {
        return errno == ECHILD;
    }
    return info.si_pid == t->proc->pid;
}

/* Waits one slice at most for `events` on the master. The events seen, 0 for none. */
static short pal_posix_pty_poll(pal_pty_t* t, short events, int ms) {
    struct pollfd p;
    p.fd = t->master;
    p.events = events;
    p.revents = 0;
    int r;
    do {
        r = poll(&p, 1, ms);
    } while (r < 0 && errno == EINTR);
    return r > 0 ? p.revents : 0;
}

/* Caller holds t->take_lock. What a wait kept, given first: the count, 0 when none is kept. */
static long pal_posix_pty_take_locked(pal_pty_t* t, void* buf, size_t len) {
    size_t have = t->kept_len - t->kept_off;
    if (have == 0) {
        return 0;
    }
    size_t n = have < len ? have : len;
    memcpy(buf, t->kept + t->kept_off, n);
    t->kept_off += n;
    if (t->kept_off == t->kept_len) {
        t->kept_off = 0;
        t->kept_len = 0;
    }
    return (long)n;
}

/* Caller holds t->take_lock. One read of `master` that does not wait: the bytes (> 0), 0 at
 * the end of the terminal (every process has closed the child's side: end of file on macOS,
 * EIO on Linux), -1 when nothing waits. */
static long pal_posix_pty_read_master_locked(pal_pty_t* t, void* buf, size_t len) {
    for (;;) {
        ssize_t n = read(t->master, buf, len);
        if (n > 0) {
            return (long)n;
        }
        if (n == 0) {
            return 0;
        }
        if (errno == EINTR) {
            continue;
        }
        return (errno == EAGAIN || errno == EWOULDBLOCK) ? -1 : 0;
    }
}

/* One read that does not wait: what a wait kept, else what the terminal has -- the bytes
 * (> 0), 0 at its end, -1 when nothing waits. */
static long pal_posix_pty_read_now(pal_pty_t* t, void* buf, size_t len) {
    pthread_mutex_lock(&t->take_lock);
    long n = pal_posix_pty_take_locked(t, buf, len);
    if (n == 0) {
        n = pal_posix_pty_read_master_locked(t, buf, len);
    }
    pthread_mutex_unlock(&t->take_lock);
    return n;
}

/* Whether a wait kept bytes no read has given yet. */
static int pal_posix_pty_has_kept(pal_pty_t* t) {
    pthread_mutex_lock(&t->take_lock);
    int r = t->kept_len > t->kept_off;
    pthread_mutex_unlock(&t->take_lock);
    return r;
}

/* The child has ended and nothing waits: `keeper` goes -- where the end of the terminal is
 * the last close of the child's side (Linux), what is still on its way arrives, then the
 * end. When nothing waits two slices later the output has ended all the same: a process
 * the child left holds the terminal, and is cut off. 1 once ended. */
static int pal_posix_pty_after_child(pal_pty_t* t) {
    uint64_t now = pal_time_monotonic_ns();
    int over = 0;
    pthread_mutex_lock(&t->lock);
    if (t->keeper >= 0) {
        close(t->keeper);
        t->keeper = -1;
        t->keeper_closed_ns = now;
    } else if (now - t->keeper_closed_ns >= 2ULL * PAL_POSIX_PTY_SLICE_MS * 1000000ULL) {
        over = 1;
        t->ended = 1;
    }
    pthread_mutex_unlock(&t->lock);
    return over;
}

/* One step of a read: > 0 the bytes, 0 the end, -1 nothing yet after `ms` at most. */
static long pal_posix_pty_step(pal_pty_t* t, void* buf, size_t len, int ms) {
    if (pal_posix_pty_has_kept(t)) {
        return pal_posix_pty_read_now(t, buf, len);
    }
    if (t->ended) {
        return 0;
    }
    short seen = pal_posix_pty_poll(t, POLLIN, ms);
    if ((seen & POLLNVAL) != 0) {
        t->ended = 1;
        return 0;
    }
    long n = -1;
    if (seen != 0) {
        n = pal_posix_pty_read_now(t, buf, len);
        if (n > 0) {
            return n;
        }
        if (n == 0) {
            t->ended = 1;
            return 0;
        }
    }
    if (!pal_posix_pty_child_ended(t)) {
        if (seen != 0) {
            pal_sleep_ms(5);   /* an event without a byte: not a busy loop */
        }
        return -1;
    }
    /* The child ended: everything it wrote is there, or on its way (Linux). */
    n = pal_posix_pty_read_now(t, buf, len);
    if (n > 0) {
        return n;
    }
    if (n == 0) {
        t->ended = 1;
        return 0;
    }
    if (pal_posix_pty_after_child(t)) {
        return 0;
    }
    if (seen != 0) {
        pal_sleep_ms(5);
    }
    return -1;
}

long pal_pty_read(pal_pty_t* t, void* buf, size_t len) {
    if (len == 0 || !pal_posix_pty_enter(t)) {
        return 0;
    }
    long n;
    for (;;) {
        if (pal_posix_pty_hung_up(t)) {
            n = 0;
            break;
        }
        n = pal_posix_pty_step(t, buf, len, PAL_POSIX_PTY_SLICE_MS);
        if (n >= 0) {
            break;
        }
    }
    pal_posix_pty_leave(t);
    return n;
}

int pal_pty_ready(pal_pty_t* t, int64_t timeout_ms) {
    if (!pal_posix_pty_enter(t)) {
        return 1;   /* hung up: a read returns 0 at once */
    }
    uint64_t deadline = pal_time_monotonic_ns() + (uint64_t)(timeout_ms < 0 ? 0 : timeout_ms) * 1000000ULL;
    int ready;
    for (;;) {
        if (t->ended || pal_posix_pty_hung_up(t) || pal_posix_pty_has_kept(t)) {
            ready = 1;
            break;
        }
        uint64_t now = pal_time_monotonic_ns();
        int64_t left = now >= deadline ? 0 : (int64_t)((deadline - now) / 1000000ULL);
        short seen = pal_posix_pty_poll(t, POLLIN, left < PAL_POSIX_PTY_SLICE_MS ? (int)left : PAL_POSIX_PTY_SLICE_MS);
        if ((seen & POLLIN) != 0 || (seen & POLLNVAL) != 0) {
            ready = 1;
            break;
        }
        if (pal_posix_pty_child_ended(t)) {
            /* No byte waits and the child has ended: the end, unless a byte is still on
             * its way -- then one more slice tells, as a read's would. */
            if (pal_posix_pty_after_child(t)) {
                ready = 1;
                break;
            }
        }
        if (pal_time_monotonic_ns() >= deadline) {
            ready = 0;
            break;
        }
        if (seen != 0) {
            pal_sleep_ms(5);
        }
    }
    pal_posix_pty_leave(t);
    return ready;
}

int pal_pty_write_all(pal_pty_t* t, const void* data, size_t len) {
    if (!pal_posix_pty_enter(t)) {
        errno = EPIPE;
        return 0;
    }
    const char* p = (const char*)data;
    int ok = 1;
    int cause = 0;
    while (len > 0) {
        ssize_t n = write(t->master, p, len);
        if (n > 0) {
            p += n;
            len -= (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            ok = 0;
            cause = errno;
            break;
        }
        /* No room: the child has not read its input yet. Wait for it, unless nobody is
         * left to read. */
        if (pal_posix_pty_hung_up(t)) {
            ok = 0;
            cause = EPIPE;
            break;
        }
        if (pal_posix_pty_poll(t, POLLOUT, PAL_POSIX_PTY_SLICE_MS) == 0 && pal_posix_pty_child_ended(t)) {
            ok = 0;
            cause = EIO;
            break;
        }
    }
    pal_posix_pty_leave(t);
    if (!ok) {
        errno = cause;
    }
    return ok;
}

/* The most one pal_pty_keep reads: past it, it returns, and the wait looks at the child. */
#define PAL_POSIX_PTY_KEEP_MAX (1024 * 1024)

void pal_pty_keep(pal_pty_t* t, int64_t timeout_ms) {
    if (!pal_posix_pty_enter(t)) {
        pal_sleep_ms(timeout_ms > 0 ? (uint32_t)timeout_ms : 0);
        return;
    }
    int ms = timeout_ms < 0 ? 0 : (timeout_ms > PAL_POSIX_PTY_SLICE_MS ? PAL_POSIX_PTY_SLICE_MS : (int)timeout_ms);
    short seen = t->ended ? 0 : pal_posix_pty_poll(t, POLLIN, ms);
    size_t got = 0;
    if ((seen & POLLNVAL) == 0 && seen != 0) {
        pthread_mutex_lock(&t->take_lock);
        while (got < PAL_POSIX_PTY_KEEP_MAX) {
            if (t->kept_cap - t->kept_len < 4096) {
                size_t cap = t->kept_cap == 0 ? 65536 : t->kept_cap * 2;
                unsigned char* grown = (unsigned char*)realloc(t->kept, cap);
                if (grown == NULL) {
                    break;   /* no memory to keep more: the child waits, as it would unread */
                }
                t->kept = grown;
                t->kept_cap = cap;
            }
            long n = pal_posix_pty_read_master_locked(t, t->kept + t->kept_len, t->kept_cap - t->kept_len);
            if (n <= 0) {
                break;   /* nothing more now, or the end: a read tells it, after what was kept */
            }
            t->kept_len += (size_t)n;
            got += (size_t)n;
        }
        pthread_mutex_unlock(&t->take_lock);
    }
    pal_posix_pty_leave(t);
    if (got == 0 && seen != 0) {
        pal_sleep_ms(5);   /* an event without a byte (the end, a hang-up): not a busy loop */
    }
}

static int pal_posix_pty_set_size(int fd, int cols, int rows) {
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = (unsigned short)cols;
    ws.ws_row = (unsigned short)rows;
    return ioctl(fd, TIOCSWINSZ, &ws) == 0;
}

int pal_pty_resize(pal_pty_t* t, int cols, int rows) {
    if (cols < 1 || rows < 1 || cols > 32767 || rows > 32767) {
        errno = EINVAL;
        return 0;
    }
    if (!pal_posix_pty_enter(t)) {
        errno = EPIPE;
        return 0;
    }
    int ok = pal_posix_pty_set_size(t->master, cols, rows);
    int cause = errno;
    pal_posix_pty_leave(t);
    errno = cause;
    return ok;
}

void pal_pty_hangup(pal_pty_t* t) {
    pthread_mutex_lock(&t->lock);
    t->hung_up = 1;
    if (t->busy == 0) {
        pal_posix_pty_close_locked(t);
    }
    pthread_mutex_unlock(&t->lock);
}

void pal_pty_free(pal_pty_t* t) {
    if (t != NULL) {
        pthread_mutex_lock(&t->lock);
        pal_posix_pty_close_locked(t);
        pthread_mutex_unlock(&t->lock);
        pthread_mutex_destroy(&t->lock);
        pthread_mutex_destroy(&t->take_lock);
        free(t->kept);
        free(t);
    }
}

pal_process_t* pal_pty_spawn(const pal_spawn_spec_t* spec, int cols, int rows, pal_pty_t** out_pty) {
    *out_pty = NULL;
    if (!pal_pty_available()) {
        errno = ENOSYS;
        return NULL;
    }
    if (cols < 1 || rows < 1 || cols > 32767 || rows > 32767) {
        errno = EINVAL;
        return NULL;
    }
    pal_pty_t* t = (pal_pty_t*)calloc(1, sizeof(pal_pty_t));
    if (t == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    t->master = -1;
    t->keeper = -1;
    /* Private from the start, as the pipes are (pal_posix_setup_stream): a child another
     * thread forks meanwhile must not hold this terminal open. Never this process's
     * controlling terminal (O_NOCTTY). */
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    int cause = errno;
    int keeper = -1;
    if (master >= 0) {
        /* ptsname's buffer is the C library's own, one for the process: under a lock. */
        static pthread_mutex_t name_lock = PTHREAD_MUTEX_INITIALIZER;
        char name[256];
        name[0] = '\0';
        pal_fd_set_private(master);
        int ok = grantpt(master) == 0 && unlockpt(master) == 0;
        if (ok) {
            pthread_mutex_lock(&name_lock);
            const char* shared = ptsname(master);
            ok = shared != NULL && strlen(shared) < sizeof(name);
            if (ok) {
                strcpy(name, shared);
            }
            pthread_mutex_unlock(&name_lock);
        }
        if (ok) {
            keeper = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
            ok = keeper >= 0;
        }
        /* The size is the terminal's from before the child starts: its first question
         * gets it. */
        ok = ok && pal_posix_pty_set_size(keeper, cols, rows);
        if (ok) {
            int flags = fcntl(master, F_GETFL);
            ok = flags >= 0 && fcntl(master, F_SETFL, flags | O_NONBLOCK) == 0;
        }
        if (!ok) {
            cause = errno;
            if (keeper >= 0) {
                close(keeper);
                keeper = -1;
            }
            close(master);
            master = -1;
        }
    }
    if (master < 0) {
        free(t);
        errno = cause;
        return NULL;
    }
    int parent_fds[3];
    pal_process_t* proc = pal_posix_spawn(spec, parent_fds, keeper);
    if (proc == NULL) {
        cause = errno;
        close(keeper);
        close(master);
        free(t);
        errno = cause;
        return NULL;
    }
    t->master = master;
    t->keeper = keeper;
    t->proc = proc;
    pthread_mutex_init(&t->lock, NULL);
    pthread_mutex_init(&t->take_lock, NULL);
    *out_pty = t;
    return proc;
}

/* ---- Terminal ----------------------- */
int pal_term_is_atty(int fd) {
    return isatty(fd) != 0;
}

int pal_term_size(int32_t* out_cols, int32_t* out_rows) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0 || ws.ws_row == 0) {
        return 0;
    }
    *out_cols = (int32_t)ws.ws_col;
    *out_rows = (int32_t)ws.ws_row;
    return 1;
}

static int pal_posix_contains_ci(const char* hay, const char* needle) {
    if (hay == NULL) {
        return 0;
    }
    size_t hn = strlen(hay), nn = strlen(needle);
    if (nn == 0 || nn > hn) {
        return 0;
    }
    for (size_t i = 0; i + nn <= hn; i++) {
        size_t j = 0;
        for (; j < nn; j++) {
            char a = hay[i + j], b = needle[j];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) {
                break;
            }
        }
        if (j == nn) {
            return 1;
        }
    }
    return 0;
}

/* No "stdout encoding" to ask in C:
 * LANG / LC_ALL are what drive that encoding in practice. */
int pal_term_is_utf8(void) {
    const char* lang = getenv("LANG");
    const char* lc_all = getenv("LC_ALL");
    return pal_posix_contains_ci(lang, "utf-8") || pal_posix_contains_ci(lang, "utf8") ||
           pal_posix_contains_ci(lc_all, "utf-8") || pal_posix_contains_ci(lc_all, "utf8");
}

struct pal_term_mode {
    struct termios attr;
};

pal_term_mode_t* pal_term_raw_enter(void) {
    if (!isatty(STDIN_FILENO)) {
        return NULL;
    }
    pal_term_mode_t* saved = (pal_term_mode_t*)malloc(sizeof(pal_term_mode_t));
    if (saved == NULL) {
        return NULL;
    }
    if (tcgetattr(STDIN_FILENO, &saved->attr) != 0) {
        free(saved);
        return NULL;
    }
    struct termios raw = saved->attr;
    cfmakeraw(&raw);
    /* CR still reads as NL when the terminal did so. A tty translates a byte when it arrives:
     * what follows Enter and is not read in raw mode stays for the next reader of stdin, and
     * with a bare CR Linux never ends that line (macOS processes it again, Linux does not). */
    raw.c_iflag |= saved->attr.c_iflag & ICRNL;
    if (tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) != 0) {
        free(saved);
        return NULL;
    }
    return saved;
}

int pal_term_raw_exit(pal_term_mode_t* saved, int discard) {
    if (saved == NULL) {
        return 0;
    }
    if (discard) {
        tcflush(STDIN_FILENO, TCIFLUSH);
    }
    int ok = tcsetattr(STDIN_FILENO, TCSADRAIN, &saved->attr) == 0;
    free(saved);
    return ok;
}

size_t pal_term_read_min(void) {
    return 1;
}

long pal_term_read(char* buf, size_t cap, int64_t timeout_ms) {
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(STDIN_FILENO, &rfds);
    struct timeval tv;
    struct timeval* tvp = NULL;
    if (timeout_ms >= 0) {
        tv.tv_sec = (time_t)(timeout_ms / 1000);
        tv.tv_usec = (suseconds_t)((timeout_ms % 1000) * 1000);
        tvp = &tv;
    }
    int sel = select(STDIN_FILENO + 1, &rfds, NULL, NULL, tvp);
    if (sel == 0) {
        return 0;
    }
    if (sel < 0 || !FD_ISSET(STDIN_FILENO, &rfds)) {
        return -1;
    }
    ssize_t got = read(STDIN_FILENO, buf, cap);
    return (got > 0) ? (long)got : -1;
}

/* ---- Dynamic library loading ---------
 * `dlopen` with RTLD_LAZY|RTLD_LOCAL: symbols bound on first use, and a
 * library's symbols kept from leaking into the global scope.
 */
pal_dynlib_t pal_dynlib_open(const char* path) {
    if (path == NULL || path[0] == '\0') {
        return NULL;
    }
    return dlopen(path, RTLD_LAZY | RTLD_LOCAL);
}

void* pal_dynlib_symbol(pal_dynlib_t lib, const char* name) {
    if (lib == NULL || name == NULL) {
        return NULL;
    }
    /* POSIX requires clearing the error before the lookup: dlsym legitimately
     * returns NULL for a symbol whose value IS NULL, so dlerror() is the only
     * way to tell absent from null -- and a stale error from an earlier call
     * would be read as this one's. */
    dlerror();
    return dlsym(lib, name);
}

void pal_dynlib_close(pal_dynlib_t lib) {
    if (lib != NULL) {
        dlclose(lib);
    }
}

size_t pal_dynlib_name_patterns(const char* const** out) {
    /* macOS carries BOTH spellings: a Homebrew library is `.dylib`, but a
     * hand-built one or a vendored dependency is routinely `.so`. Ordered
     * most-specific first, and `%s` last so an exact name still works. */
    static const char* const patterns[] = {
#if defined(__APPLE__)
        "lib%s.dylib", "%s.dylib", "lib%s.so", "%s.so", "%s",
#else
        "lib%s.so", "%s.so", "%s",
#endif
    };
    *out = patterns;
    return sizeof(patterns) / sizeof(patterns[0]);
}

#if defined(__linux__)
/* The version of `file` when it is lib<name>.so.<digits and dots>, else NULL. */
static const char* pal_dynlib_installed_version(const char* file, const char* name, size_t name_len) {
    if (strncmp(file, "lib", 3) != 0 || strncmp(file + 3, name, name_len) != 0 ||
        strncmp(file + 3 + name_len, ".so.", 4) != 0) {
        return NULL;
    }
    const char* v = file + 3 + name_len + 4;
    if (*v < '0' || *v > '9') {
        return NULL;
    }
    for (const char* p = v; *p != '\0'; p++) {
        if ((*p < '0' || *p > '9') && *p != '.') {
            return NULL;
        }
    }
    return v;
}

/* 1 if version `a` is the better pick: the soname itself first (the fewest
 * parts, libm.so.6 before libm.so.6.0.1 -- the name the linker resolves), then
 * the higher major. */
static int pal_dynlib_installed_better(const char* a, const char* b) {
    size_t dots_a = 0, dots_b = 0;
    for (const char* p = a; *p != '\0'; p++) {
        dots_a += (*p == '.');
    }
    for (const char* p = b; *p != '\0'; p++) {
        dots_b += (*p == '.');
    }
    if (dots_a != dots_b) {
        return dots_a < dots_b;
    }
    return strtoul(a, NULL, 10) > strtoul(b, NULL, 10);
}

/* lib<name>.so.<N> in the directory `dir` (`len` bytes, not terminated), the
 * best one by pal_dynlib_installed_better, opened. */
static pal_dynlib_t pal_dynlib_open_installed_in(const char* dir, size_t len, const char* name) {
    char path[4096];
    char best[256];
    size_t name_len = strlen(name);
    size_t prefix = 3 + name_len + 4; /* "lib" name ".so." */
    if (len == 0 || len >= sizeof(path) || prefix >= sizeof(best)) {
        return NULL;
    }
    memcpy(path, dir, len);
    path[len] = '\0';
    DIR* d = opendir(path);
    if (d == NULL) {
        return NULL;
    }
    best[0] = '\0';
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        const char* v = pal_dynlib_installed_version(e->d_name, name, name_len);
        if (v == NULL || strlen(e->d_name) >= sizeof(best)) {
            continue;
        }
        if (best[0] == '\0' || pal_dynlib_installed_better(v, best + prefix)) {
            memcpy(best, e->d_name, strlen(e->d_name) + 1);
        }
    }
    closedir(d);
    if (best[0] == '\0') {
        return NULL;
    }
    int n = snprintf(path, sizeof(path), "%.*s/%s", (int)len, dir, best);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        return NULL;
    }
    return pal_dynlib_open(path);
}

/* The directories of an ld.so.conf file, in order, `include` lines followed
 * (glob patterns, relative to /etc, as glibc's ldconfig reads them). */
static pal_dynlib_t pal_dynlib_open_installed_conf(const char* conf, const char* name, int depth) {
    if (depth > 8) {
        return NULL;
    }
    FILE* f = fopen(conf, "r");
    if (f == NULL) {
        return NULL;
    }
    pal_dynlib_t lib = NULL;
    char line[4096];
    while (lib == NULL && fgets(line, sizeof(line), f) != NULL) {
        char* hash = strchr(line, '#');
        if (hash != NULL) {
            *hash = '\0';
        }
        char* s = line;
        while (*s == ' ' || *s == '\t') {
            s++;
        }
        size_t len = strlen(s);
        while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\n' || s[len - 1] == '\r')) {
            s[--len] = '\0';
        }
        if (len == 0) {
            continue;
        }
        if (strncmp(s, "include", 7) == 0 && (s[7] == ' ' || s[7] == '\t')) {
            char* pattern = s + 8;
            while (*pattern == ' ' || *pattern == '\t') {
                pattern++;
            }
            char full[4096];
            int n = (pattern[0] == '/') ? snprintf(full, sizeof(full), "%s", pattern)
                                        : snprintf(full, sizeof(full), "/etc/%s", pattern);
            if (n < 0 || (size_t)n >= sizeof(full)) {
                continue;
            }
            glob_t g;
            if (glob(full, 0, NULL, &g) == 0) {
                for (size_t i = 0; lib == NULL && i < g.gl_pathc; i++) {
                    lib = pal_dynlib_open_installed_conf(g.gl_pathv[i], name, depth + 1);
                }
            }
            globfree(&g);
            continue;
        }
        if (s[0] == '/') {
            lib = pal_dynlib_open_installed_in(s, len, name);
        }
    }
    fclose(f);
    return lib;
}
#endif

pal_dynlib_t pal_dynlib_open_installed(const char* name) {
#if defined(__linux__)
    if (name == NULL || name[0] == '\0') {
        return NULL;
    }
#if !defined(__GLIBC__)
    /* musl keeps these libraries inside the libc: no file bears their name, and its dynamic
     * linker answers lib<name>.so with the libc itself (its list of reserved names). */
    static const char* const in_libc[] = {"c", "pthread", "rt", "m", "dl", "util", "xnet"};
    for (size_t i = 0; i < sizeof(in_libc) / sizeof(in_libc[0]); i++) {
        if (strcmp(name, in_libc[i]) == 0) {
            char soname[16];
            snprintf(soname, sizeof(soname), "lib%s.so", name);
            return pal_dynlib_open(soname);
        }
    }
#endif
    /* The dynamic linker's own order: LD_LIBRARY_PATH, the ld.so.conf
     * directories (the multiarch ones among them), then the system ones. */
    const char* env = getenv("LD_LIBRARY_PATH");
    if (env != NULL) {
        const char* p = env;
        while (*p != '\0') {
            const char* end = strchr(p, ':');
            size_t len = (end != NULL) ? (size_t)(end - p) : strlen(p);
            pal_dynlib_t lib = pal_dynlib_open_installed_in(p, len, name);
            if (lib != NULL) {
                return lib;
            }
            if (end == NULL) {
                break;
            }
            p = end + 1;
        }
    }
    pal_dynlib_t lib = pal_dynlib_open_installed_conf("/etc/ld.so.conf", name, 0);
    if (lib != NULL) {
        return lib;
    }
    static const char* const system_dirs[] = {"/lib", "/usr/lib", "/lib64", "/usr/lib64"};
    for (size_t i = 0; i < sizeof(system_dirs) / sizeof(system_dirs[0]); i++) {
        lib = pal_dynlib_open_installed_in(system_dirs[i], strlen(system_dirs[i]), name);
        if (lib != NULL) {
            return lib;
        }
    }
    return NULL;
#else
    (void)name; /* Darwin: a .dylib's version is not in the name the patterns try */
    return NULL;
#endif
}

int pal_path_has_separator(const char* path) {
    return path != NULL && strchr(path, '/') != NULL;
}

int pal_read_file(const char* path, uint8_t** out_data, size_t* out_size) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return 0;
    }
    long size = ftell(f);
    if (size < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return 0;
    }

    uint8_t* buf = (uint8_t*)malloc((size_t)size > 0 ? (size_t)size : 1);
    if (buf == NULL) {
        fclose(f);
        return 0;
    }

    size_t read = (size > 0) ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (read != (size_t)size) {
        free(buf);
        return 0;
    }

    *out_data = buf;
    *out_size = (size_t)size;
    return 1;
}

struct pal_thread {
    pthread_t handle;
};

typedef struct {
    void (*entry)(void* arg);
    void* arg;
} pal_thread_trampoline_args_t;

static void* pal_thread_trampoline(void* raw) {
    pal_thread_trampoline_args_t* args = (pal_thread_trampoline_args_t*)raw;
    void (*entry)(void*) = args->entry;
    void* arg = args->arg;
    free(args);
    entry(arg);
    return NULL;
}

/* The smallest stack a thread of the VM gets: what Windows gives one. A libc whose default is
 * smaller (musl's is 128 KiB, macOS's 512 KiB) is raised to it; a larger default (glibc takes
 * `ulimit -s`, usually 8 MiB) is kept. The collector's marking recurses up to a fixed depth
 * before it queues, and an actor's worker runs it: a 128 KiB stack does not hold that depth
 * under a sanitizer's larger frames. */
#define PAL_THREAD_MIN_STACK ((size_t)1 << 20)

/* Gives `attr` at least PAL_THREAD_MIN_STACK of stack. A refusal leaves the libc's default. */
static void pal_thread_attr_min_stack(pthread_attr_t* attr) {
    size_t size = 0;
    if (pthread_attr_getstacksize(attr, &size) == 0 && size < PAL_THREAD_MIN_STACK) {
        (void)pthread_attr_setstacksize(attr, PAL_THREAD_MIN_STACK);
    }
}

size_t pal_hardware_concurrency(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (n > 0) ? (size_t)n : 1;
}

uintptr_t pal_thread_self_id(void) {
    /* pthread_t is opaque and not required to be an integer, but it IS
     * required to be comparable with pthread_equal and unique among live
     * threads; every POSIX platform this PAL targets represents it as a
     * pointer or an integer, so widening it to uintptr_t preserves exactly
     * the equality this is used for. */
    pthread_t self = pthread_self();
    uintptr_t id = 0;
    memcpy(&id, &self, (sizeof(self) < sizeof(id)) ? sizeof(self) : sizeof(id));
    return id;
}

pal_thread_t* pal_thread_create(void (*entry)(void* arg), void* arg) {
    pal_thread_t* thread = (pal_thread_t*)malloc(sizeof(pal_thread_t));
    if (thread == NULL) {
        return NULL;
    }

    pal_thread_trampoline_args_t* trampoline_args =
        (pal_thread_trampoline_args_t*)malloc(sizeof(pal_thread_trampoline_args_t));
    if (trampoline_args == NULL) {
        free(thread);
        return NULL;
    }
    trampoline_args->entry = entry;
    trampoline_args->arg = arg;

    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) {
        free(trampoline_args);
        free(thread);
        return NULL;
    }
    pal_thread_attr_min_stack(&attr);
    int rc = pthread_create(&thread->handle, &attr, pal_thread_trampoline, trampoline_args);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(trampoline_args);
        free(thread);
        errno = rc;   /* the system's reason (EAGAIN, ENOMEM), for the caller's message */
        return NULL;
    }
    return thread;
}

int pal_thread_create_detached(void (*entry)(void* arg), void* arg) {
    pal_thread_trampoline_args_t* trampoline_args =
        (pal_thread_trampoline_args_t*)malloc(sizeof(pal_thread_trampoline_args_t));
    if (trampoline_args == NULL) {
        return 0;
    }
    trampoline_args->entry = entry;
    trampoline_args->arg = arg;

    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) {
        free(trampoline_args);
        return 0;
    }
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pal_thread_attr_min_stack(&attr);

    pthread_t handle;
    int rc = pthread_create(&handle, &attr, pal_thread_trampoline, trampoline_args);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(trampoline_args);
        return 0;
    }
    return 1;
}

void pal_thread_join(pal_thread_t* thread) {
    if (thread == NULL) {
        return;
    }
    pthread_join(thread->handle, NULL);
    free(thread);
}

struct pal_mutex {
    pthread_mutex_t handle;
};

pal_mutex_t* pal_mutex_create(void) {
    pal_mutex_t* mutex = (pal_mutex_t*)malloc(sizeof(pal_mutex_t));
    if (mutex == NULL) {
        return NULL;
    }
    if (pthread_mutex_init(&mutex->handle, NULL) != 0) {
        free(mutex);
        return NULL;
    }
    return mutex;
}

void pal_mutex_destroy(pal_mutex_t* mutex) {
    if (mutex == NULL) {
        return;
    }
    pthread_mutex_destroy(&mutex->handle);
    free(mutex);
}

void pal_mutex_lock(pal_mutex_t* mutex) {
    pthread_mutex_lock(&mutex->handle);
}

void pal_mutex_unlock(pal_mutex_t* mutex) {
    pthread_mutex_unlock(&mutex->handle);
}

struct pal_cond {
    pthread_cond_t handle;
};

pal_cond_t* pal_cond_create(void) {
    pal_cond_t* cond = (pal_cond_t*)malloc(sizeof(pal_cond_t));
    if (cond == NULL) {
        return NULL;
    }
    if (pthread_cond_init(&cond->handle, NULL) != 0) {
        free(cond);
        return NULL;
    }
    return cond;
}

void pal_cond_destroy(pal_cond_t* cond) {
    if (cond == NULL) {
        return;
    }
    pthread_cond_destroy(&cond->handle);
    free(cond);
}

void pal_cond_wait(pal_cond_t* cond, pal_mutex_t* mutex) {
    pthread_cond_wait(&cond->handle, &mutex->handle);
}

void pal_cond_signal(pal_cond_t* cond) {
    pthread_cond_signal(&cond->handle);
}

void pal_cond_broadcast(pal_cond_t* cond) {
    pthread_cond_broadcast(&cond->handle);
}

int pal_cond_timedwait(pal_cond_t* cond, pal_mutex_t* mutex, uint64_t deadline_ns) {
    /* pthread_cond_timedwait's default condvar attribute times out against
     * CLOCK_REALTIME (the wall clock), not CLOCK_MONOTONIC -- and unlike
     * glibc/Linux, macOS's pthread has no pthread_condattr_setclock at all
     * to ask for the monotonic clock instead (confirmed: build fails with
     * an undeclared-function error on this platform). `deadline_ns` is
     * always monotonic-clock (pal_time_monotonic_ns, matching every other
     * deadline in this codebase) -- converted here via a DELTA against
     * "now" on both clocks, computed together right before the call, so a
     * wall-clock STEP that happens to land in the few instructions between
     * these two reads is the only exposure (not the whole wait duration).
     * A wall-clock adjustment that happens to occur DURING the wait itself
     * can still perturb it early or late -- an accepted, honest limitation
     * shared by any pthread program on a platform without a monotonic
     * condvar clock, not something this PAL works around further.
     */
    uint64_t now_mono_ns = pal_time_monotonic_ns();
    struct timespec now_wall;
    clock_gettime(CLOCK_REALTIME, &now_wall);
    uint64_t now_wall_ns = (uint64_t)now_wall.tv_sec * 1000000000ULL + (uint64_t)now_wall.tv_nsec;

    uint64_t wall_deadline_ns =
        (deadline_ns > now_mono_ns) ? now_wall_ns + (deadline_ns - now_mono_ns) : now_wall_ns;

    struct timespec ts;
    ts.tv_sec = (time_t)(wall_deadline_ns / 1000000000ULL);
    ts.tv_nsec = (long)(wall_deadline_ns % 1000000000ULL);
    int rc = pthread_cond_timedwait(&cond->handle, &mutex->handle, &ts);
    return rc == 0 ? 1 : 0;
}

/* ---- The cause of a failed system call (pal.h) ---- */

static int pal_os_error_kind_of_errno(int e) {
    switch (e) {
        case ENOENT: return PAL_OSERR_ENOENT;
        case EACCES: return PAL_OSERR_EACCES;
        case EPERM: return PAL_OSERR_EPERM;
        case EEXIST: return PAL_OSERR_EEXIST;
        case ENOTDIR: return PAL_OSERR_ENOTDIR;
        case EISDIR: return PAL_OSERR_EISDIR;
#if defined(EEXIST) && ENOTEMPTY != EEXIST
        case ENOTEMPTY: return PAL_OSERR_ENOTEMPTY;
#endif
        case ENOSPC: return PAL_OSERR_ENOSPC;
#ifdef EDQUOT
        case EDQUOT: return PAL_OSERR_EDQUOT;
#endif
        case EROFS: return PAL_OSERR_EROFS;
        case EMFILE: return PAL_OSERR_EMFILE;
        case ENFILE: return PAL_OSERR_ENFILE;
        case ENAMETOOLONG: return PAL_OSERR_ENAMETOOLONG;
        case ELOOP: return PAL_OSERR_ELOOP;
        case EXDEV: return PAL_OSERR_EXDEV;
        case EBUSY: return PAL_OSERR_EBUSY;
        case ETXTBSY: return PAL_OSERR_ETXTBSY;
        case EFBIG: return PAL_OSERR_EFBIG;
        case EINVAL: return PAL_OSERR_EINVAL;
        case EBADF: return PAL_OSERR_EBADF;
        case EIO: return PAL_OSERR_EIO;
        case ENOMEM: return PAL_OSERR_ENOMEM;
        case ENODEV: return PAL_OSERR_ENODEV;
        case ENXIO: return PAL_OSERR_ENXIO;
        case EPIPE: return PAL_OSERR_EPIPE;
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
        case EWOULDBLOCK:
#endif
        case EAGAIN: return PAL_OSERR_EAGAIN;
        case EINTR: return PAL_OSERR_EINTR;
        case ECONNREFUSED: return PAL_OSERR_ECONNREFUSED;
        case ECONNRESET: return PAL_OSERR_ECONNRESET;
        case ECONNABORTED: return PAL_OSERR_ECONNABORTED;
        case ETIMEDOUT: return PAL_OSERR_ETIMEDOUT;
        case EHOSTUNREACH: return PAL_OSERR_EHOSTUNREACH;
        case ENETUNREACH: return PAL_OSERR_ENETUNREACH;
        case ENETDOWN: return PAL_OSERR_ENETDOWN;
        case EADDRINUSE: return PAL_OSERR_EADDRINUSE;
        case EADDRNOTAVAIL: return PAL_OSERR_EADDRNOTAVAIL;
        case ENOTCONN: return PAL_OSERR_ENOTCONN;
        case EISCONN: return PAL_OSERR_EISCONN;
        case EAFNOSUPPORT: return PAL_OSERR_EAFNOSUPPORT;
        case EPROTONOSUPPORT: return PAL_OSERR_EPROTONOSUPPORT;
#if defined(ENOTSUP) && ENOTSUP != EOPNOTSUPP
        case ENOTSUP:
#endif
        case EOPNOTSUPP: return PAL_OSERR_EOPNOTSUPP;
        case EMSGSIZE: return PAL_OSERR_EMSGSIZE;
        case ENOTSOCK: return PAL_OSERR_ENOTSOCK;
        case EINPROGRESS: return PAL_OSERR_EINPROGRESS;
        case EALREADY: return PAL_OSERR_EALREADY;
        case ENOEXEC: return PAL_OSERR_ENOEXEC;
        case E2BIG: return PAL_OSERR_E2BIG;
        case ESRCH: return PAL_OSERR_ESRCH;
        case ECHILD: return PAL_OSERR_ECHILD;
        default: return PAL_OSERR_OTHER;
    }
}

void pal_os_error_clear(void) {
    errno = 0;
}

pal_os_error_t pal_os_error_take(void) {
    pal_os_error_t err;
    err.code = errno;
    err.kind = err.code == 0 ? PAL_OSERR_NONE : pal_os_error_kind_of_errno(err.code);
    return err;
}

/* ---- Local sockets: the peer, inheritance, passing a socket (pal.h) ---- */

int pal_socket_family(pal_socket_t sock) {
    struct sockaddr_storage sa;
    socklen_t len = sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    if (getsockname(sock, (struct sockaddr*)&sa, &len) != 0) {
        return -1;
    }
    switch (sa.ss_family) {
        case AF_INET: return PAL_NET_INET;
        case AF_INET6: return PAL_NET_INET6;
        case AF_UNIX: return PAL_NET_UNIX;
        default: return -1;
    }
}

int pal_socket_peer_identity(pal_socket_t sock, char* user, size_t user_cap, int64_t* out_pid) {
#if defined(__APPLE__)
    uid_t uid;
    gid_t gid;
    if (getpeereid(sock, &uid, &gid) != 0) {
        return 0;
    }
    pid_t pid = 0;
    socklen_t len = sizeof(pid);
    if (getsockopt(sock, SOL_LOCAL, LOCAL_PEERPID, &pid, &len) != 0) {
        return 0;
    }
    if (snprintf(user, user_cap, "%u", (unsigned)uid) >= (int)user_cap) return 0;   /* whole or not at all */
    *out_pid = (int64_t)pid;
    return 1;
#elif defined(__EMSCRIPTEN__)
    /* Emscripten defines SO_PEERCRED but has no struct ucred, and a page has no
     * peer process to name. */
    (void)sock; (void)user; (void)user_cap; (void)out_pid;
    return 0;
#elif defined(SO_PEERCRED)
    struct ucred cred;
    socklen_t len = sizeof(cred);
    if (getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) {
        return 0;
    }
    if (snprintf(user, user_cap, "%u", (unsigned)cred.uid) >= (int)user_cap) return 0;
    *out_pid = (int64_t)cred.pid;
    return 1;
#else
    uid_t uid;
    gid_t gid;
    if (getpeereid(sock, &uid, &gid) != 0) {
        return 0;
    }
    if (snprintf(user, user_cap, "%u", (unsigned)uid) >= (int)user_cap) return 0;
    *out_pid = -1; /* this system does not say the peer's process */
    return 1;
#endif
}

int pal_socket_set_inheritable(pal_socket_t sock, int inheritable) {
    int flags = fcntl(sock, F_GETFD);
    if (flags < 0) {
        return 0;
    }
    flags = inheritable ? (flags & ~FD_CLOEXEC) : (flags | FD_CLOEXEC);
    return fcntl(sock, F_SETFD, flags) == 0;
}

int pal_socket_handle_text(pal_socket_t sock, char* out, size_t cap) {
    return snprintf(out, cap, "%d", (int)sock) > 0;
}

pal_socket_t pal_socket_from_text(const char* text) {
    char* end = NULL;
    long n = strtol(text, &end, 10);
    struct stat st;
    if (end == text || *end != '\0' || n < 0 || n > INT32_MAX || fstat((int)n, &st) != 0 || !S_ISSOCK(st.st_mode)) {
        errno = EBADF;
        return PAL_SOCKET_INVALID;
    }
    (void)fcntl((int)n, F_SETFD, FD_CLOEXEC);   /* adopted: not passed on again unless asked */
    return (pal_socket_t)n;
}

int pal_socket_send_socket(pal_socket_t over, pal_socket_t sock) {
    char byte = 'S';
    struct iovec iov;
    iov.iov_base = &byte;
    iov.iov_len = 1;
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.buf;
    msg.msg_controllen = sizeof(control.buf);
    struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    int fd = (int)sock;
    memcpy(CMSG_DATA(c), &fd, sizeof(int));
    ssize_t n;
    do {
        n = sendmsg(over, &msg, 0);
    } while (n < 0 && errno == EINTR);
    return n == 1;
}

pal_socket_t pal_socket_recv_socket(pal_socket_t over) {
    char byte = 0;
    struct iovec iov;
    iov.iov_base = &byte;
    iov.iov_len = 1;
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.buf;
    msg.msg_controllen = sizeof(control.buf);
    ssize_t n;
    do {
        n = recvmsg(over, &msg, 0);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) {
        if (n == 0) errno = ECONNRESET;   /* the peer closed before passing one */
        return PAL_SOCKET_INVALID;
    }
    struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
    if (c == NULL || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) {
        errno = EBADMSG;
        return PAL_SOCKET_INVALID;
    }
    int fd = -1;
    memcpy(&fd, CMSG_DATA(c), sizeof(int));
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    return (pal_socket_t)fd;
}

/* ---- The guarded range (pal_mem_guard_region) ---------------------------- */

static const uint8_t* g_guard_start = NULL;
static size_t g_guard_size = 0;
static const char* g_guard_message = NULL;
static struct sigaction g_guard_prev_segv;
static struct sigaction g_guard_prev_bus;

/* Hexadecimal, without stdio: inside a signal handler only write() is safe. */
static void pal_guard_write_hex(uintptr_t v) {
    char buf[2 + 2 * sizeof(uintptr_t)];
    size_t n = sizeof buf;
    do {
        buf[--n] = "0123456789abcdef"[v & 0xFu];
        v >>= 4;
    } while (v != 0 && n > 2);
    buf[--n] = 'x';
    buf[--n] = '0';
    (void)!write(2, buf + n, sizeof buf - n);
}

static void pal_guard_handler(int sig, siginfo_t* info, void* context) {
    const uint8_t* at = (const uint8_t*)info->si_addr;
    if (g_guard_start != NULL && at >= g_guard_start && at < g_guard_start + g_guard_size) {
        /* the program's output first: the fault is a write by the interpreter into a sealed page,
         * never inside stdio, so this thread holds no stream's lock (fflush is not async-signal-safe
         * in general) */
        fflush(stdout);
        (void)!write(2, "kqvm: ", 6);
        (void)!write(2, g_guard_message, strlen(g_guard_message));
        (void)!write(2, " (at offset ", 12);
        pal_guard_write_hex((uintptr_t)(at - g_guard_start));
        (void)!write(2, ")\n", 2);
        _exit(70);
    }
    const struct sigaction* prev = sig == SIGBUS ? &g_guard_prev_bus : &g_guard_prev_segv;
    if (prev->sa_flags & SA_SIGINFO) {
        if (prev->sa_sigaction != NULL) {
            prev->sa_sigaction(sig, info, context);
            return;
        }
    } else if (prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN && prev->sa_handler != NULL) {
        prev->sa_handler(sig);
        return;
    }
    /* the default: the same signal again, without this handler */
    signal(sig, SIG_DFL);
    raise(sig);
}

int pal_mem_guard_region(const void* start, size_t size, const char* message) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = pal_guard_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    g_guard_start = (const uint8_t*)start;
    g_guard_size = size;
    g_guard_message = message;
    if (sigaction(SIGSEGV, &sa, &g_guard_prev_segv) != 0) {
        return 0;
    }
    return sigaction(SIGBUS, &sa, &g_guard_prev_bus) == 0;
}

long long pal_file_read_at(FILE* f, uint64_t offset, void* buf, size_t len) {
    int fd = fileno(f);
    size_t got = 0;
    while (got < len) {
        ssize_t n = pread(fd, (char*)buf + got, len - got, (off_t)(offset + got));
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;                       /* the end of the file */
        got += (size_t)n;
    }
    return (long long)got;
}

int pal_file_write_at(FILE* f, uint64_t offset, const void* buf, size_t len) {
    int fd = fileno(f);
    size_t put = 0;
    while (put < len) {
        ssize_t n = pwrite(fd, (const char*)buf + put, len - put, (off_t)(offset + put));
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
        put += (size_t)n;
    }
    return 1;
}

int pal_file_sync(FILE* f) {
    int fd = fileno(f);
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    if (fcntl(fd, F_FULLFSYNC) == 0) return 1;   /* not every file system has it: fsync then */
#endif
    return fsync(fd) == 0;
}

int pal_dir_sync(const char* path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    int ok = fsync(fd) == 0;
    close(fd);
    return ok;
}
