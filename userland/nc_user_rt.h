#ifndef NC_USER_RT_H
#define NC_USER_RT_H

#include "ncos_user.h"

/* Opt-in link-time guard for allocation-free (#[no_heap]) translation units.
 * Compiling with -DNC_NO_HEAP=1 turns any malloc/calloc/realloc call into a
 * reference to an undefined symbol so heap usage fails cleanly at link time.
 */
#if defined(NC_NO_HEAP) && (NC_NO_HEAP != 0)
extern void *nc_no_heap_forbidden_alloc(void);
#undef malloc
#undef calloc
#undef realloc
#define malloc(sz) nc_no_heap_forbidden_alloc()
#define calloc(nmemb, sz) nc_no_heap_forbidden_alloc()
#define realloc(ptr, sz) nc_no_heap_forbidden_alloc()
#endif

/* Core scalar and string types matching `nc emit-c` conventions. */
typedef int64_t nc_i64;
typedef uint64_t nc_u64;
typedef const char *nc_str;

/* Write a NUL-terminated string to console without appending a newline. */
static inline void nc_stdout_write(nc_str s) {
    if (s != NULL) {
        (void)sys_print(s);
    }
}

/* Print a NUL-terminated string followed by a newline. */
static inline void nc_print_str(nc_str s) {
    if (s != NULL) {
        (void)sys_print(s);
    }
    (void)sys_print("\n");
}

/* Print a signed 64-bit integer followed by a newline (UB-safe for INT64_MIN). */
static inline void nc_print_i64(nc_i64 n) {
    uint64_t mag;
    if (n < 0) {
        (void)sys_print("-");
        mag = (uint64_t)0U - (uint64_t)n;
    } else {
        mag = (uint64_t)n;
    }
    u_print_u64(mag);
    (void)sys_print("\n");
}

/* Print a boolean value followed by a newline. */
static inline void nc_print_bool(bool b) {
    (void)sys_print(b ? "true\n" : "false\n");
}

/* Terminate the current Ring-3 task with an exit status code. */
static inline void nc_exit(nc_i64 code) {
    sys_exit((int64_t)code);
}

/* Minimal syscall helpers usable from #[no_heap] Nomancry programs. */
static inline nc_i64 nc_sys_getpid(void) {
    return (nc_i64)sys_getpid();
}

static inline nc_i64 nc_sys_uptime(void) {
    return (nc_i64)sys_uptime();
}

static inline nc_i64 nc_sys_active_tasks(void) {
    return (nc_i64)sys_active_tasks();
}

#endif /* NC_USER_RT_H */
