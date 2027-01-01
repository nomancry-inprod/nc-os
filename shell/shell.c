#include "platform.h"
#include "system_disk.h"
#include "ncos.h"
#include "llm_bridge.h"

#define SHELL_LINE_MAX    256U
#define SHELL_HIST_MAX    16U

static char   g_hist[SHELL_HIST_MAX][SHELL_LINE_MAX];
static size_t g_hist_count = 0U;
static bool   g_ai_auto_route = true;

static void hist_push(const char *line) {
    size_t i;
    if (!line || line[0] == '\0' || line[0] == '!') {
        return;
    }
    if (g_hist_count > 0U && kstrcmp(g_hist[g_hist_count - 1U], line) == 0) {
        return;
    }
    if (g_hist_count < SHELL_HIST_MAX) {
        kstrncpy(g_hist[g_hist_count], line, SHELL_LINE_MAX);
        g_hist_count++;
    } else {
        for (i = 1U; i < SHELL_HIST_MAX; i++) {
            kstrncpy(g_hist[i - 1U], g_hist[i], SHELL_LINE_MAX);
        }
        kstrncpy(g_hist[SHELL_HIST_MAX - 1U], line, SHELL_LINE_MAX);
    }
}

static void cmd_history(void) {
    size_t i;
    if (g_hist_count == 0U) {
        kputs("[history] empty\n");
        return;
    }
    for (i = 0U; i < g_hist_count; i++) {
        kprint_u64(i + 1U);
        kputs("  ");
        kputs(g_hist[i]);
        kputs("\n");
    }
}

static void cmd_ai_agent(const char *sub) {
    ai_agent_stats_t st;
    ai_watchdog_get_stats(&st);
    if (sub && kstrcmp(sub, "audit") == 0) {
        bool heap_ok = kheap_verify();
        pmm_stats_t ps;
        pmm_get_stats(&ps);
        kputs("[ai-agent] audit=");
        kputs((heap_ok && st.canary_failures == 0U) ? "ALL_HEALTHY" : "DEGRADED");
        kputs(" kheap_canary=");
        kputs(heap_ok ? "OK" : "CORRUPT");
        kputs(" pmm_free=");
        kprint_u64(ps.free_pages);
        kputs(" ncfs=");
        kputs(ncfs_is_mounted() ? "MOUNTED" : "UNMOUNTED");
        kputs(" udp_rpc=");
        kprint_u64(net_rpc_handled_count());
        kputs(" rag_facts=");
        kprint_u64(ai_mem_count());
        kputs(" preempt_sw=");
        kprint_u64(sched_preempt_switches());
        kputs("\n");
        return;
    }
    kputs("[ai-agent] watchdog_cycles=");
    kprint_u64(st.cycles);
    kputs(" canary_checks=");
    kprint_u64(st.canary_checks);
    kputs(" failures=");
    kprint_u64(st.canary_failures);
    kputs(" peak_pressure=");
    kprint_q16(st.peak_pressure_q16);
    kputs(" auto_route=");
    kputs(g_ai_auto_route ? "ON\n" : "OFF\n");
}
#define AI_DISK_START_SEC 8U

static void agent_worker_entry(void *arg) {
    (void)arg;
    for (;;) {
        kheap_stats_t hs;
        kheap_get_stats(&hs);
        ai_reflex_update(hs.used_bytes, hs.total_bytes, sched_active_count(), SCHED_MAX_TASKS, NULL);
        sched_yield();
    }
}

static const char *skip_spaces(const char *s) {
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    return s;
}

static size_t next_token(const char *s, char *out, size_t out_cap) {
    size_t i = 0;
    while (s[i] != '\0' && s[i] != ' ' && s[i] != '\t') {
        if (i + 1U < out_cap) {
            out[i] = s[i];
        }
        i++;
    }
    if (out_cap > 0) {
        size_t end = (i < out_cap - 1U) ? i : (out_cap - 1U);
        out[end] = '\0';
    }
    return i;
}

static char        g_cwd[RAMFS_MAX_PATH] = "/";
static const char *g_stdin_buf = NULL;
static size_t      g_stdin_len = 0U;
static bool        g_stdin_active = false;
static bool        g_pipe_quiet_exec = false;
static char        g_pipe_buf[2048];
static char        g_pipe_buf2[2048];
static char        g_redir_buf[2048];

#define ENV_MAX_VARS 16U
#define ENV_KEY_MAX  24U
#define ENV_VAL_MAX  64U

typedef struct {
    bool used;
    char key[ENV_KEY_MAX];
    char val[ENV_VAL_MAX];
} env_var_t;

static env_var_t g_env[ENV_MAX_VARS];

static bool env_set(const char *key, const char *val) {
    size_t i;
    int free_slot = -1;
    if (!key || key[0] == '\0' || !val) {
        return false;
    }
    for (i = 0U; i < ENV_MAX_VARS; i++) {
        if (g_env[i].used && kstrcmp(g_env[i].key, key) == 0) {
            kstrncpy(g_env[i].val, val, ENV_VAL_MAX);
            return true;
        }
        if (!g_env[i].used && free_slot < 0) {
            free_slot = (int)i;
        }
    }
    if (free_slot < 0) {
        return false;
    }
    g_env[free_slot].used = true;
    kstrncpy(g_env[free_slot].key, key, ENV_KEY_MAX);
    kstrncpy(g_env[free_slot].val, val, ENV_VAL_MAX);
    return true;
}

static const char *env_get(const char *key) {
    size_t i;
    if (!key || key[0] == '\0') {
        return NULL;
    }
    for (i = 0U; i < ENV_MAX_VARS; i++) {
        if (g_env[i].used && kstrcmp(g_env[i].key, key) == 0) {
            return g_env[i].val;
        }
    }
    return NULL;
}

static bool env_unset(const char *key) {
    size_t i;
    for (i = 0U; i < ENV_MAX_VARS; i++) {
        if (g_env[i].used && kstrcmp(g_env[i].key, key) == 0) {
            g_env[i].used = false;
            g_env[i].key[0] = '\0';
            g_env[i].val[0] = '\0';
            return true;
        }
    }
    return false;
}

static void env_init_defaults(void) {
    kmemset(g_env, 0, sizeof(g_env));
    (void)env_set("OS", "NC-OS");
    (void)env_set("ARCH", NCOS_ARCH);
    (void)env_set("VERSION", NCOS_VERSION);
    (void)env_set("HOME", "/home");
    (void)env_set("PATH", "/mnt/ncfs:/bin");
}

static bool is_env_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

static int64_t g_last_exit_code = 0;

static void expand_env_vars(const char *src, char *dst, size_t cap) {
    size_t i = 0U;
    size_t out = 0U;
    char quote = 0;
    if (!src || !dst || cap == 0U) {
        return;
    }
    while (src[i] != '\0' && out + 1U < cap) {
        if (quote == 0 && (src[i] == '\'' || src[i] == '"')) {
            quote = src[i];
            dst[out++] = src[i++];
            continue;
        }
        if (quote != 0 && src[i] == quote) {
            quote = 0;
            dst[out++] = src[i++];
            continue;
        }
        if (quote != '\'' && src[i] == '$' && src[i + 1U] == '?') {
            char rc_str[24];
            size_t j = 0U;
            ki64_to_str(g_last_exit_code, rc_str, sizeof(rc_str));
            i += 2U;
            while (rc_str[j] != '\0' && out + 1U < cap) {
                dst[out++] = rc_str[j++];
            }
        } else if (quote != '\'' && src[i] == '$' && is_env_char(src[i + 1U])) {
            char key[ENV_KEY_MAX];
            size_t klen = 0U;
            const char *val;
            i++;
            while (is_env_char(src[i]) && klen + 1U < sizeof(key)) {
                key[klen++] = src[i++];
            }
            key[klen] = '\0';
            val = env_get(key);
            if (val) {
                size_t j = 0U;
                while (val[j] != '\0' && out + 1U < cap) {
                    dst[out++] = val[j++];
                }
            }
        } else {
            dst[out++] = src[i++];
        }
    }
    dst[out] = '\0';
}

#define SHELL_MAX_JOBS 8U

typedef struct {
    bool              used;
    uint32_t          job_id;
    uint32_t          pid;
    char              name[SCHED_NAME_MAX];
    volatile bool     done;
    volatile int64_t  exit_code;
    uint8_t           elf_buf[2048];
    size_t            elf_len;
    int               argc;
    char              argv_buf[4][32];
} bg_job_t;

static bg_job_t g_jobs[SHELL_MAX_JOBS];
static uint32_t g_next_job_id = 1U;

static void bg_ring3_job_task(void *arg) {
    bg_job_t *job = (bg_job_t *)arg;
    void *pages[VMM_MAX_BASE_PAGES];
    vmm_space_t uspace;
    uint64_t entry = 0U;
    uint64_t user_rsp = (VMM_USER_VADDR + 16384ULL - 16ULL) & ~(uint64_t)0xFULL;
    uint64_t argv_vaddr = 0U;
    const char *argv_ptrs[4];
    size_t i;
    int a;

    for (i = 0U; i < VMM_MAX_BASE_PAGES; i++) {
        pages[i] = pmm_alloc_page();
    }
    if (!elf64_load_into_pages(job->elf_buf, job->elf_len, pages, VMM_MAX_BASE_PAGES, &entry) ||
        !vmm_create_user_space_pages(pages, VMM_MAX_BASE_PAGES, true, &uspace)) {
        for (i = 0U; i < VMM_MAX_BASE_PAGES; i++) {
            if (pages[i]) {
                (void)pmm_free_page(pages[i]);
            }
        }
        job->exit_code = -1;
        job->done = true;
        return;
    }
    for (a = 0; a < job->argc && a < 4; a++) {
        argv_ptrs[a] = job->argv_buf[a];
    }
    if (job->argc > 0) {
        (void)elf64_setup_user_argv((uint8_t *)pages[3], VMM_USER_VADDR + 0x3000ULL,
                                    job->argc, argv_ptrs, &user_rsp, &argv_vaddr);
    }
    sched_set_current_vmm(&uspace);
    job->exit_code = usermode_enter_args(entry, user_rsp, sched_current_umode_rsp_slot(),
                                         (uint64_t)job->argc, argv_vaddr);
    sched_set_current_vmm(NULL);
    fd_cleanup_pid(sched_current_pid());
    vmm_destroy_user_space(&uspace);
    sched_set_current_exit_code(job->exit_code);
    job->done = true;
}

static void cmd_jobs(void) {
    size_t i;
    size_t count = 0U;
    for (i = 0U; i < SHELL_MAX_JOBS; i++) {
        if (g_jobs[i].used) {
            if (!g_jobs[i].done && !sched_is_alive(g_jobs[i].pid)) {
                int64_t kcode = -9;
                (void)sched_get_exit_code(g_jobs[i].pid, &kcode);
                g_jobs[i].exit_code = kcode;
                g_jobs[i].done = true;
            }
            kputs("[");
            kprint_u64(g_jobs[i].job_id);
            kputs("] pid=");
            kprint_u64(g_jobs[i].pid);
            if (g_jobs[i].done) {
                kputs(" DONE(code=");
                kprint_i64(g_jobs[i].exit_code);
                kputs(") ");
            } else {
                kputs(" RUNNING ");
            }
            kputs(g_jobs[i].name);
            kputs("\n");
            count++;
        }
    }
    if (count == 0U) {
        kputs("[jobs] no background jobs\n");
    }
}

static void cmd_wait(const char *args) {
    char tok[24];
    uint64_t pid = 0U;
    size_t i;
    next_token(args, tok, sizeof(tok));
    if (!kparse_u64(tok, &pid) || pid == 0U) {
        kputs("[error] usage: wait <pid>\n");
        return;
    }
    if (!sched_wait_pid((uint32_t)pid, 5000U)) {
        kputs("[error] wait: timeout or invalid pid\n");
        return;
    }
    for (i = 0U; i < SHELL_MAX_JOBS; i++) {
        if (g_jobs[i].used && g_jobs[i].pid == (uint32_t)pid) {
            if (!g_jobs[i].done) {
                int64_t kcode = -9;
                (void)sched_get_exit_code(g_jobs[i].pid, &kcode);
                g_jobs[i].exit_code = kcode;
                g_jobs[i].done = true;
            }
            kputs("[wait] pid=");
            kprint_u64(pid);
            kputs(" finished code=");
            kprint_i64(g_jobs[i].exit_code);
            kputs("\n");
            return;
        }
    }
    kputs("[wait] pid=");
    kprint_u64(pid);
    kputs(" finished\n");
}

static void cmd_env(void) {
    size_t i;
    for (i = 0U; i < ENV_MAX_VARS; i++) {
        if (g_env[i].used) {
            kputs(g_env[i].key);
            kputc('=');
            kputs(g_env[i].val);
            kputs("\n");
        }
    }
}

static void cmd_export(const char *args) {
    char key[ENV_KEY_MAX];
    size_t i = 0U;
    if (!args || args[0] == '\0') {
        cmd_env();
        return;
    }
    while (args[i] != '\0' && args[i] != '=' && i + 1U < sizeof(key)) {
        key[i] = args[i];
        i++;
    }
    key[i] = '\0';
    if (args[i] != '=' || key[0] == '\0') {
        kputs("[error] usage: export KEY=VALUE\n");
        return;
    }
    if (!env_set(key, args + i + 1U)) {
        kputs("[error] env table full\n");
        return;
    }
    kputs("[env] ");
    kputs(key);
    kputc('=');
    kputs(args + i + 1U);
    kputs("\n");
}

static void cmd_unset(const char *args) {
    char key[ENV_KEY_MAX];
    next_token(args, key, sizeof(key));
    if (key[0] == '\0') {
        kputs("[error] usage: unset KEY\n");
        return;
    }
    if (env_unset(key)) {
        kputs("[env] unset ");
        kputs(key);
        kputs("\n");
    } else {
        kputs("[error] env var not found: ");
        kputs(key);
        kputs("\n");
    }
}

static void normalize_ramfs_path(const char *raw, char *out, size_t cap) {
    size_t len;
    if (!out || cap == 0U) {
        return;
    }
    if (!raw || raw[0] == '\0') {
        out[0] = '\0';
        return;
    }
    if (kstrcmp(raw, ".") == 0) {
        kstrncpy(out, g_cwd, cap);
        return;
    }
    if (kstrcmp(raw, "..") == 0) {
        size_t clen = kstrlen(g_cwd);
        kstrncpy(out, g_cwd, cap);
        if (clen > 1U) {
            size_t j = clen - 1U;
            while (j > 0U && out[j] != '/') {
                j--;
            }
            if (j == 0U) {
                out[1] = '\0';
            } else {
                out[j] = '\0';
            }
        }
        return;
    }
    if (raw[0] == '/') {
        kstrncpy(out, raw, cap);
    } else if (kstrcmp(g_cwd, "/") == 0) {
        out[0] = '/';
        if (cap > 1U) {
            kstrncpy(out + 1U, raw, cap - 1U);
        }
    } else {
        size_t clen = kstrlen(g_cwd);
        kstrncpy(out, g_cwd, cap);
        if (clen + 1U < cap) {
            out[clen] = '/';
            kstrncpy(out + clen + 1U, raw, cap - clen - 1U);
        }
    }
    len = kstrlen(out);
    while (len > 1U && out[len - 1U] == '/') {
        out[--len] = '\0';
    }
}

static uint32_t g_sh_depth = 0U;
static void execute_line(const char *line);

static bool vfs_is_ncfs_path(const char *path, const char **out_name) {
    const char *name;
    size_t i;
    if (!path || kstrncmp(path, "/mnt/ncfs/", 10U) != 0) {
        return false;
    }
    name = path + 10U;
    if (name[0] == '\0' || kstrlen(name) >= NCFS_NAME_MAX) {
        return false;
    }
    for (i = 0U; name[i] != '\0'; i++) {
        if (name[i] == '/') {
            return false;
        }
    }
    if (out_name) {
        *out_name = name;
    }
    return true;
}

static bool vfs_read(const char *path, char *out_buf, size_t cap, size_t *out_len) {
    const char *nname = NULL;
    if (vfs_is_ncfs_path(path, &nname)) {
        size_t nlen = 0U;
        if (!ncfs_is_mounted() || !out_buf || cap == 0U) {
            return false;
        }
        if (!ncfs_read(nname, (uint8_t *)out_buf, cap - 1U, &nlen)) {
            return false;
        }
        out_buf[nlen] = '\0';
        if (out_len) {
            *out_len = nlen;
        }
        return true;
    }
    return ramfs_read(path, out_buf, cap, out_len);
}

static bool vfs_write(const char *path, const char *data, size_t len) {
    const char *nname = NULL;
    if (vfs_is_ncfs_path(path, &nname)) {
        if (!ncfs_is_mounted()) {
            return false;
        }
        return ncfs_write(nname, (const uint8_t *)data, len);
    }
    return ramfs_write(path, data, len, false);
}

static bool vfs_delete(const char *path) {
    const char *nname = NULL;
    if (vfs_is_ncfs_path(path, &nname)) {
        if (!ncfs_is_mounted()) {
            return false;
        }
        return ncfs_delete(nname);
    }
    return ramfs_delete(path);
}

static void run_script_buffer(const char *label, const char *buf, size_t len) {
    size_t pos = 0U;
    uint64_t ran = 0U;
    char line[SHELL_LINE_MAX];

    if (g_sh_depth >= 4U) {
        kputs("[error] sh: max recursion depth exceeded\n");
        return;
    }
    g_sh_depth++;
    while (pos < len) {
        size_t start = pos;
        size_t llen;
        const char *trimmed;
        while (pos < len && buf[pos] != '\n' && buf[pos] != '\r') {
            pos++;
        }
        llen = pos - start;
        if (llen >= sizeof(line)) {
            llen = sizeof(line) - 1U;
        }
        kmemcpy(line, buf + start, llen);
        line[llen] = '\0';
        while (pos < len && (buf[pos] == '\r' || buf[pos] == '\n')) {
            pos++;
        }
        trimmed = skip_spaces(line);
        if (trimmed[0] == '\0' || trimmed[0] == '#') {
            continue;
        }
        execute_line(trimmed);
        ran++;
    }
    g_sh_depth--;
    kputs("[sh] executed ");
    kprint_u64(ran);
    kputs(" commands from ");
    kputs(label);
    kputs("\n");
}

static void cmd_sh(const char *args) {
    char raw[RAMFS_MAX_PATH];
    char path[RAMFS_MAX_PATH];
    char buf[RAMFS_MAX_CONTENT];
    size_t len = 0U;

    next_token(args, raw, sizeof(raw));
    if (raw[0] == '\0') {
        kputs("[error] usage: sh <script_path>\n");
        return;
    }
    normalize_ramfs_path(raw, path, sizeof(path));
    if (!vfs_read(path, buf, sizeof(buf), &len)) {
        kputs("[error] sh: script not found: ");
        kputs(raw);
        kputs("\n");
        return;
    }
    run_script_buffer(path, buf, len);
}

static void print_2d(uint8_t v) {
    if (v < 10U) {
        kputc('0');
    }
    kprint_u64(v);
}

static void help_pair(const char *left, const char *right) {
    size_t column = kstrlen(left);
    kputs("  ");
    kputs(left);
    while (column < 38U) {
        kputc(' ');
        ++column;
    }
    kputs(right);
    kputc('\n');
}

static void help_heading(const char *left, const char *right) {
    kansi(ANSI_BOLD ANSI_CYAN);
    help_pair(left, right);
    kansi(ANSI_RESET);
}

static void cmd_help(void) {
    help_heading("System & Scheduler", "Filesystem & Shell");
    help_pair("help | uname | uptime | date", "pwd | cd | mkdir | ls [-a]");
    help_pair("bootlog     Startup log", "cat | write | cp | mv | rm | echo");
    help_pair("sysinfo     RAM & Heap usage", "grep | wc | cmd1|cmd2 > file");
    help_pair("mem | pmm   Allocator details", "sh <file> | /mnt/ncfs/rc.sh");
    help_pair("ps | top | ups", "disk <info|read|write>");
    help_pair("spawn <name> | kill <pid>", "ncfs <format|ls|write|cat|rm>");
    help_pair("yield | preempt", "env | export K=V | unset K");
    help_pair("ipc <send|recv|stats>", "test | if | for | sleep");
    help_pair("fsck        Check GPT and NCFS2", "Recovery: GRUB read-only entry");
    help_pair("selftest | reboot | halt", "history | !! | !<n>");
    kputs("\n");
    help_heading("Userland & Network", "AI Neural Core (Q16.16)");
    help_pair("jobs | wait <pid> | cmd &", "ai ask <query> | ? <msg>");
    help_pair("exec <file> [args...] [&]", "ai train <intent> <phrase>");
    help_pair("mkbin <type> <file>", "ai save | ai load | ai auto <on|off>");
    help_pair("net <info|ping|rpc|http>", "ai attn|xform <sentence>");
    help_pair("UDP 9000  RPC  /  TCP 8080  HTTP", "ai remember|recall <text>");
    help_pair("Ring-3 ELF64 demos", "ai reflex | ai agent [audit]");
    kputs("  ring3 [hello|fsio|fault|brk|pipe|args|sleep|mp]\n");
}

static void cmd_date(void) {
    rtc_time_t t;
    rtc_read(&t);
    kputs("[rtc] ");
    kprint_u64(t.year);
    kputc('-');
    print_2d(t.month);
    kputc('-');
    print_2d(t.day);
    kputc(' ');
    print_2d(t.hour);
    kputc(':');
    print_2d(t.minute);
    kputc(':');
    print_2d(t.second);
    kputs(" UTC\n");
}

static void cmd_mem(void) {
    kheap_stats_t hs;
    bool ok = kheap_verify();
    kheap_get_stats(&hs);
    kputs("[mem] total=");
    kprint_u64(hs.total_bytes);
    kputs("B used=");
    kprint_u64(hs.used_bytes);
    kputs("B free=");
    kprint_u64(hs.free_bytes);
    kputs("B allocs=");
    kprint_u64(hs.alloc_count);
    kputs(" frees=");
    kprint_u64(hs.free_count);
    kputs(" bad_frees=");
    kprint_u64(hs.bad_frees);
    kputs(" canary=");
    kputs(ok ? "OK\n" : "CORRUPT\n");
}

static void cmd_pmm(void) {
    pmm_stats_t ps;
    pmm_get_stats(&ps);
    kputs("[pmm] page_size=4096B total=");
    kprint_u64(ps.total_pages);
    kputs(" used=");
    kprint_u64(ps.used_pages);
    kputs(" free=");
    kprint_u64(ps.free_pages);
    kputs(" bad_frees=");
    kprint_u64(ps.bad_frees);
    kputs("\n");
}

static void cmd_ps(bool show_ticks) {
    task_info_t list[SCHED_MAX_TASKS];
    size_t n = sched_list(list, SCHED_MAX_TASKS);
    size_t i;
    if (show_ticks) {
        kputs("[top] preempt_quanta=");
        kprint_u64(sched_preempt_count());
        kputs(" preempt_switches=");
        kprint_u64(sched_preempt_switches());
        kputs(" pit_ticks=");
        kprint_u64(pit_ticks());
        kputs("\n");
        kputs("PID  STATE     PRIO  TICKS  SWITCHES  NAME\n");
    } else {
        kputs("PID  STATE     PRIO  SWITCHES  NAME\n");
    }
    for (i = 0; i < n; i++) {
        kprint_u64(list[i].pid);
        kputs("    ");
        if (list[i].state == TASK_RUNNING) {
            kputs("RUNNING   ");
        } else if (list[i].state == TASK_READY) {
            kputs("READY     ");
        } else if (list[i].state == TASK_SLEEPING) {
            kputs("SLEEPING  ");
        } else if (list[i].state == TASK_ZOMBIE) {
            kputs("ZOMBIE    ");
        } else {
            kputs("UNUSED    ");
        }
        kprint_u64(list[i].priority);
        kputs("     ");
        if (show_ticks) {
            kprint_u64(list[i].ticks_run);
            kputs("      ");
        }
        kprint_u64(list[i].switches);
        kputs("         ");
        kputs(list[i].name);
        kputs("\n");
    }
}

static bool str_contains_sub(const char *hay, size_t hay_len, const char *needle) {
    size_t nlen = kstrlen(needle);
    size_t i;
    if (nlen == 0U || nlen > hay_len) {
        return false;
    }
    for (i = 0U; i + nlen <= hay_len; i++) {
        if (kmemcmp(hay + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_direct_child(const char *dir, const char *item_path, const char **out_name) {
    size_t dlen = kstrlen(dir);
    const char *rel;
    size_t j;
    if (kstrcmp(dir, "/") == 0) {
        if (item_path[0] != '/' || item_path[1] == '\0') {
            return false;
        }
        rel = item_path + 1U;
    } else {
        if (kstrncmp(item_path, dir, dlen) != 0 || item_path[dlen] != '/' || item_path[dlen + 1U] == '\0') {
            return false;
        }
        rel = item_path + dlen + 1U;
    }
    for (j = 0U; rel[j] != '\0'; j++) {
        if (rel[j] == '/') {
            return false;
        }
    }
    *out_name = rel;
    return true;
}

static void cmd_ls(const char *args) {
    ramfs_stat_t items[RAMFS_MAX_FILES];
    size_t n = ramfs_list(items, RAMFS_MAX_FILES);
    size_t i;
    char arg[RAMFS_MAX_PATH];
    char target[RAMFS_MAX_PATH];
    bool show_all = false;
    size_t shown = 0U;

    arg[0] = '\0';
    if (args && *args != '\0') {
        next_token(args, arg, sizeof(arg));
        if (kstrcmp(arg, "-a") == 0) {
            show_all = true;
        }
    }

    if (show_all) {
        for (i = 0U; i < n; i++) {
            if (items[i].is_dir) {
                kputs("[DIR] ");
                kputs(items[i].path);
                kputs("/\n");
            } else {
                kputs(items[i].readonly ? "[RO]  " : "[RW]  ");
                kputs(items[i].path);
                kputs(" (");
                kprint_u64(items[i].size);
                kputs(" bytes)\n");
            }
        }
        return;
    }

    if (arg[0] == '\0') {
        kstrncpy(target, g_cwd, sizeof(target));
    } else {
        normalize_ramfs_path(arg, target, sizeof(target));
    }

    if (kstrcmp(target, "/mnt/ncfs") == 0) {
        ncfs_stat_t nitems[NCFS_MAX_FILES];
        size_t nn;
        if (!ncfs_is_mounted()) {
            kputs("(ncfs not mounted)\n");
            return;
        }
        nn = ncfs_list(nitems, NCFS_MAX_FILES);
        if (nn == 0U) {
            kputs("(empty)\n");
            return;
        }
        for (i = 0U; i < nn; i++) {
            kputs("[NCFS] ");
            kputs(nitems[i].name);
            kputs(" (");
            kprint_u64(nitems[i].size);
            kputs(" bytes)\n");
        }
        return;
    }

    if (!ramfs_is_dir(target)) {
        ramfs_stat_t st;
        if (ramfs_stat(target, &st)) {
            kputs(st.readonly ? "[RO]  " : "[RW]  ");
            kputs(st.path);
            kputs(" (");
            kprint_u64(st.size);
            kputs(" bytes)\n");
            return;
        }
        kputs("[error] ls: not found: ");
        kputs(arg);
        kputs("\n");
        return;
    }

    for (i = 0U; i < n; i++) {
        const char *name = NULL;
        if (is_direct_child(target, items[i].path, &name)) {
            if (items[i].is_dir) {
                kputs("[DIR] ");
                kputs(name);
                kputs("/\n");
            } else {
                kputs(items[i].readonly ? "[RO]  " : "[RW]  ");
                kputs(name);
                kputs(" (");
                kprint_u64(items[i].size);
                kputs(" bytes)\n");
            }
            shown++;
        }
    }
    if (shown == 0U) {
        kputs("(empty)\n");
    }
}

static const char *path_basename(const char *path) {
    size_t len = kstrlen(path);
    size_t i = len;
    while (i > 0U) {
        i--;
        if (path[i] == '/') {
            return path + i + 1U;
        }
    }
    return path;
}

static void cmd_cp(const char *args) {
    char raw_src[RAMFS_MAX_PATH];
    char raw_dst[RAMFS_MAX_PATH];
    char src[RAMFS_MAX_PATH];
    char dst[RAMFS_MAX_PATH];
    char buf[RAMFS_MAX_CONTENT];
    size_t slen = next_token(args, raw_src, sizeof(raw_src));
    const char *rest = skip_spaces(args + slen);
    size_t len = 0U;

    next_token(rest, raw_dst, sizeof(raw_dst));
    if (raw_src[0] == '\0' || raw_dst[0] == '\0') {
        kputs("[error] usage: cp <src> <dst>\n");
        return;
    }
    normalize_ramfs_path(raw_src, src, sizeof(src));
    normalize_ramfs_path(raw_dst, dst, sizeof(dst));
    if (!vfs_read(src, buf, sizeof(buf), &len)) {
        kputs("[error] cp: source not found: ");
        kputs(raw_src);
        kputs("\n");
        return;
    }
    if (ramfs_is_dir(dst)) {
        char joined[RAMFS_MAX_PATH];
        const char *base = path_basename(src);
        size_t dlen = kstrlen(dst);
        kstrncpy(joined, dst, sizeof(joined));
        if (dlen > 1U && dlen + 1U < sizeof(joined)) {
            joined[dlen++] = '/';
            joined[dlen] = '\0';
        }
        if (dlen < sizeof(joined)) {
            kstrncpy(joined + dlen, base, sizeof(joined) - dlen);
        }
        kstrncpy(dst, joined, sizeof(dst));
    }
    if (!vfs_write(dst, buf, len)) {
        kputs("[error] cp: failed to write destination: ");
        kputs(dst);
        kputs("\n");
        return;
    }
    kputs("[vfs] copied ");
    kputs(src);
    kputs(" -> ");
    kputs(dst);
    kputs(" (");
    kprint_u64((uint64_t)len);
    kputs(" bytes)\n");
}

static void cmd_mv(const char *args) {
    char raw_src[RAMFS_MAX_PATH];
    char raw_dst[RAMFS_MAX_PATH];
    char src[RAMFS_MAX_PATH];
    char dst[RAMFS_MAX_PATH];
    char buf[RAMFS_MAX_CONTENT];
    ramfs_stat_t st;
    size_t slen = next_token(args, raw_src, sizeof(raw_src));
    const char *rest = skip_spaces(args + slen);
    size_t len = 0U;

    next_token(rest, raw_dst, sizeof(raw_dst));
    if (raw_src[0] == '\0' || raw_dst[0] == '\0') {
        kputs("[error] usage: mv <src> <dst>\n");
        return;
    }
    normalize_ramfs_path(raw_src, src, sizeof(src));
    normalize_ramfs_path(raw_dst, dst, sizeof(dst));
    if (!vfs_is_ncfs_path(src, NULL)) {
        if (!ramfs_stat(src, &st) || st.is_dir) {
            kputs("[error] mv: source file not found: ");
            kputs(raw_src);
            kputs("\n");
            return;
        }
        if (st.readonly) {
            kputs("[error] mv: source is readonly: ");
            kputs(src);
            kputs("\n");
            return;
        }
    }
    if (!vfs_read(src, buf, sizeof(buf), &len)) {
        kputs("[error] mv: source file not found: ");
        kputs(raw_src);
        kputs("\n");
        return;
    }
    if (ramfs_is_dir(dst)) {
        char joined[RAMFS_MAX_PATH];
        const char *base = path_basename(src);
        size_t dlen = kstrlen(dst);
        kstrncpy(joined, dst, sizeof(joined));
        if (dlen > 1U && dlen + 1U < sizeof(joined)) {
            joined[dlen++] = '/';
            joined[dlen] = '\0';
        }
        if (dlen < sizeof(joined)) {
            kstrncpy(joined + dlen, base, sizeof(joined) - dlen);
        }
        kstrncpy(dst, joined, sizeof(dst));
    }
    if (kstrcmp(src, dst) == 0) {
        return;
    }
    if (!vfs_write(dst, buf, len)) {
        kputs("[error] mv: failed to write destination: ");
        kputs(dst);
        kputs("\n");
        return;
    }
    (void)vfs_delete(src);
    kputs("[vfs] moved ");
    kputs(src);
    kputs(" -> ");
    kputs(dst);
    kputs("\n");
}

static void cmd_grep(const char *args) {
    char pat[64];
    char raw[RAMFS_MAX_PATH];
    char path[RAMFS_MAX_PATH];
    char buf[RAMFS_MAX_CONTENT];
    const char *src_data = NULL;
    const char *label = "<stdin>";
    size_t plen = next_token(args, pat, sizeof(pat));
    const char *rest = skip_spaces(args + plen);
    size_t len = 0U;
    size_t pos = 0U;
    uint64_t line_no = 1U;
    uint64_t hits = 0U;

    next_token(rest, raw, sizeof(raw));
    if (pat[0] == '\0') {
        kputs("[error] usage: grep <pattern> [file]\n");
        return;
    }
    if (raw[0] == '\0') {
        if (!g_stdin_active || !g_stdin_buf) {
            kputs("[error] usage: grep <pattern> <file>\n");
            return;
        }
        src_data = g_stdin_buf;
        len = g_stdin_len;
    } else {
        normalize_ramfs_path(raw, path, sizeof(path));
        if (!vfs_read(path, buf, sizeof(buf), &len)) {
            kputs("[error] grep: file not found: ");
            kputs(raw);
            kputs("\n");
            return;
        }
        src_data = buf;
        label = path;
    }
    while (pos < len) {
        size_t start = pos;
        while (pos < len && src_data[pos] != '\n') {
            pos++;
        }
        {
            size_t llen = pos - start;
            if (str_contains_sub(src_data + start, llen, pat)) {
                size_t j;
                kputs("L");
                kprint_u64(line_no);
                kputs(": ");
                for (j = 0U; j < llen; j++) {
                    kputc(src_data[start + j]);
                }
                kputs("\n");
                hits++;
            }
        }
        if (pos < len && src_data[pos] == '\n') {
            pos++;
        }
        line_no++;
    }
    if (hits == 0U) {
        kputs("[grep] no matches in ");
        kputs(label);
        kputs("\n");
    }
}

static void cmd_wc(const char *args) {
    char raw[RAMFS_MAX_PATH];
    char path[RAMFS_MAX_PATH];
    char buf[RAMFS_MAX_CONTENT];
    const char *src_data = NULL;
    const char *label = "<stdin>";
    size_t len = 0U;
    size_t i;
    uint64_t lines = 0U;
    uint64_t words = 0U;
    bool in_word = false;

    next_token(args, raw, sizeof(raw));
    if (raw[0] == '\0') {
        if (!g_stdin_active || !g_stdin_buf) {
            kputs("[error] usage: wc <file>\n");
            return;
        }
        src_data = g_stdin_buf;
        len = g_stdin_len;
    } else {
        normalize_ramfs_path(raw, path, sizeof(path));
        if (!vfs_read(path, buf, sizeof(buf), &len)) {
            kputs("[error] wc: file not found: ");
            kputs(raw);
            kputs("\n");
            return;
        }
        src_data = buf;
        label = path;
    }
    for (i = 0U; i < len; i++) {
        char c = src_data[i];
        if (c == '\n') {
            lines++;
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            in_word = false;
        } else if (!in_word) {
            in_word = true;
            words++;
        }
    }
    if (len > 0U && src_data[len - 1U] != '\n') {
        lines++;
    }
    kputs("[wc] lines=");
    kprint_u64(lines);
    kputs(" words=");
    kprint_u64(words);
    kputs(" bytes=");
    kprint_u64((uint64_t)len);
    kputs(" ");
    kputs(label);
    kputs("\n");
}

static void cmd_ipc(const char *args) {
    char sub[16];
    size_t slen = next_token(args, sub, sizeof(sub));
    const char *rest = skip_spaces(args + slen);

    if (kstrcmp(sub, "send") == 0) {
        char pid_tok[16];
        size_t plen = next_token(rest, pid_tok, sizeof(pid_tok));
        const char *msg = skip_spaces(rest + plen);
        uint64_t dst = 0;
        if (!kparse_u64(pid_tok, &dst) || *msg == '\0') {
            kputs("[error] usage: ipc send <pid> <message>\n");
            return;
        }
        if (ipc_send(sched_current_pid(), (uint32_t)dst, 1U, msg)) {
            kputs("[ipc] sent to pid=");
            kprint_u64(dst);
            kputs("\n");
        } else {
            kputs("[error] ipc queue full or empty payload\n");
        }
    } else if (kstrcmp(sub, "recv") == 0) {
        ipc_msg_t m;
        if (ipc_recv(sched_current_pid(), &m)) {
            kputs("[ipc] from=");
            kprint_u64(m.src_pid);
            kputs(" tag=");
            kprint_u64(m.tag);
            kputs(" msg=");
            kputs(m.payload);
            kputs("\n");
        } else {
            kputs("[ipc] mailbox empty\n");
        }
    } else if (kstrcmp(sub, "stats") == 0) {
        ipc_stats_t st;
        ipc_get_stats(&st);
        kputs("[ipc] queued=");
        kprint_u64(st.queued);
        kputs(" sent=");
        kprint_u64(st.sent_total);
        kputs(" recv=");
        kprint_u64(st.recv_total);
        kputs(" dropped=");
        kprint_u64(st.dropped_total);
        kputs("\n");
    } else {
        kputs("[error] usage: ipc <send|recv|stats>\n");
    }
}

static void cmd_disk(const char *args) {
    char sub[16];
    size_t slen = next_token(args, sub, sizeof(sub));
    const char *rest = skip_spaces(args + slen);

    if (kstrcmp(sub, "info") == 0) {
        if (!block_ready()) {
            kputs("[disk] no supported disk attached\n");
            return;
        }
        kputs(nvme_sectors() ? "[disk] NVMe READY sectors=" : "[disk] VirtIO-Blk READY sectors=");
        kprint_u64(block_capacity_sectors());
        kputs(" bytes=");
        kprint_u64(block_capacity_sectors() * 512U);
        kputs("\n");
    } else if (kstrcmp(sub, "read") == 0) {
        char sec_tok[24];
        uint64_t sec = 0;
        uint8_t buf[512];
        size_t i;
        next_token(rest, sec_tok, sizeof(sec_tok));
        if (!kparse_u64(sec_tok, &sec)) {
            kputs("[error] usage: disk read <sector>\n");
            return;
        }
        if (!block_read_sector(sec, buf)) {
            kputs("[error] disk read failed\n");
            return;
        }
        kputs("[disk] sector ");
        kprint_u64(sec);
        kputs(": ");
        for (i = 0; i < 64U && buf[i] != 0U; i++) {
            char c = (char)buf[i];
            if ((unsigned char)c >= 0x20U && (unsigned char)c < 0x7FU) {
                kputc(c);
            }
        }
        kputs("\n");
    } else if (kstrcmp(sub, "write") == 0) {
        char sec_tok[24];
        size_t tlen = next_token(rest, sec_tok, sizeof(sec_tok));
        const char *text = skip_spaces(rest + tlen);
        uint64_t sec = 0;
        uint8_t buf[512];
        size_t len;
        if (!kparse_u64(sec_tok, &sec) || *text == '\0') {
            kputs("[error] usage: disk write <sector> <text>\n");
            return;
        }
        kmemset(buf, 0, sizeof(buf));
        len = kstrlen(text);
        if (len > 511U) {
            len = 511U;
        }
        kmemcpy(buf, text, len);
        if (!block_write_sector(sec, buf)) {
            kputs("[error] disk write failed\n");
            return;
        }
        kputs("[disk] wrote ");
        kprint_u64(len);
        kputs(" bytes to sector ");
        kprint_u64(sec);
        kputs("\n");
    } else {
        kputs("[error] usage: disk <info|read|write>\n");
    }
}



static void print_hex_byte(uint8_t b) {
    static const char hx[] = "0123456789abcdef";
    kputc(hx[(b >> 4) & 0xFU]);
    kputc(hx[b & 0xFU]);
}

static volatile uint64_t g_hog_iters = 0U;

static void cpu_hog_task(void *arg) {
    (void)arg;
    /* Intentionally NEVER calls sched_yield(): only hardware PIT IRQ0 can preempt this! */
    for (;;) {
        g_hog_iters++;
    }
}

static void cmd_preempt_test(void) {
    uint64_t sw_before = sched_preempt_switches();
    uint64_t start_ms;
    int pid;

    g_hog_iters = 0U;
    pid = sched_spawn("cpu_hog", cpu_hog_task, NULL, 5U);
    if (pid < 0) {
        kputs("[error] failed to spawn cpu_hog\n");
        return;
    }
    start_ms = pit_uptime_ms();
    while (pit_uptime_ms() - start_ms < 120U) {
        sched_yield();
    }
    (void)sched_kill((uint32_t)pid);
    kputs("[preempt] hardware IRQ0 preempted non-yielding cpu_hog iters=");
    kprint_u64(g_hog_iters);
    kputs(" preempt_switches=+");
    kprint_u64(sched_preempt_switches() - sw_before);
    kputs("\n");
}

typedef struct {
    uint32_t expected_code;
    volatile int64_t exit_code;
    volatile uint64_t cr3_used;
    volatile bool done;
} mp_worker_ctx_t;

static void r3_mp_worker_task(void *arg) {
    mp_worker_ctx_t *ctx = (mp_worker_ctx_t *)arg;
    uint8_t elf_buf[256];
    size_t elf_len;
    void *pages[VMM_MAX_BASE_PAGES];
    vmm_space_t uspace;
    uint64_t entry = 0U;
    uint64_t user_rsp = (VMM_USER_VADDR + 16384ULL - 16ULL) & ~(uint64_t)0xFULL;
    size_t i;

    for (i = 0U; i < VMM_MAX_BASE_PAGES; i++) {
        pages[i] = pmm_alloc_page();
    }
    elf_len = elf64_build_ring3_spin(elf_buf, sizeof(elf_buf), ctx->expected_code);
    if (elf_len == 0U || !elf64_load_into_pages(elf_buf, elf_len, pages, VMM_MAX_BASE_PAGES, &entry) ||
        !vmm_create_user_space_pages(pages, VMM_MAX_BASE_PAGES, true, &uspace)) {
        for (i = 0U; i < VMM_MAX_BASE_PAGES; i++) {
            if (pages[i]) {
                (void)pmm_free_page(pages[i]);
            }
        }
        ctx->exit_code = -1;
        ctx->done = true;
        return;
    }

    ctx->cr3_used = uspace.cr3;
    sched_set_current_vmm(&uspace);
    ctx->exit_code = usermode_enter(entry, user_rsp, sched_current_umode_rsp_slot());
    sched_set_current_vmm(NULL);
    vmm_destroy_user_space(&uspace);
    ctx->done = true;
}

static void cmd_ring3_mp(void) {
    static mp_worker_ctx_t w_a;
    static mp_worker_ctx_t w_b;
    pmm_stats_t pmm_before;
    pmm_stats_t pmm_after;
    uint64_t r3_sw_before = sched_ring3_preempt_switches();
    uint64_t deadline;

    kmemset(&w_a, 0, sizeof(w_a));
    kmemset(&w_b, 0, sizeof(w_b));
    w_a.expected_code = 101U;
    w_b.expected_code = 202U;

    pmm_get_stats(&pmm_before);
    if (sched_spawn("r3_worker_a", r3_mp_worker_task, &w_a, 5U) < 0 ||
        sched_spawn("r3_worker_b", r3_mp_worker_task, &w_b, 5U) < 0) {
        kputs("[error] failed to spawn concurrent Ring-3 workers\n");
        return;
    }

    deadline = pit_ticks() + 400U;
    while ((!w_a.done || !w_b.done) && pit_ticks() < deadline) {
        sched_yield();
    }
    pmm_get_stats(&pmm_after);

    kputs("[ring3-mp] worker_a(cr3=");
    kprint_hex(w_a.cr3_used);
    kputs(" exit=");
    kprint_i64(w_a.exit_code);
    kputs(") worker_b(cr3=");
    kprint_hex(w_b.cr3_used);
    kputs(" exit=");
    kprint_i64(w_b.exit_code);
    kputs(") r3_preempt_sw=+");
    kprint_u64(sched_ring3_preempt_switches() - r3_sw_before);
    kputs(" pmm_leaks=");
    kprint_u64(pmm_after.used_pages - pmm_before.used_pages);
    kputs("\n");
}

static void cmd_ring3(const char *args) {
    char mode[16];
    uint8_t elf_buf[512];
    size_t elf_len = 0U;
    uint64_t entry = 0U;
    vmm_space_t uspace;
    pmm_stats_t pmm_before;
    pmm_stats_t pmm_after;
    uint64_t user_entry = VMM_USER_VADDR;
    uint64_t user_rsp   = (VMM_USER_VADDR + 16384ULL - 16ULL) & ~(uint64_t)0xFULL;
    uint64_t ucr3;
    uint64_t demand_mapped;
    int64_t rc;

    next_token(args, mode, sizeof(mode));
    if (kstrcmp(mode, "mp") == 0) {
        cmd_ring3_mp();
        return;
    }
    if (mode[0] == '\0' || kstrcmp(mode, "hello") == 0) {
        elf_len = elf64_build_ring3_demo(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(mode, "fsio") == 0) {
        elf_len = elf64_build_ring3_fsio(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(mode, "fault") == 0) {
        elf_len = elf64_build_ring3_fault(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(mode, "brk") == 0) {
        elf_len = elf64_build_ring3_brk(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(mode, "pipe") == 0) {
        elf_len = elf64_build_ring3_pipe(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(mode, "args") == 0) {
        elf_len = elf64_build_ring3_args(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(mode, "sleep") == 0) {
        elf_len = elf64_build_ring3_sleep(elf_buf, sizeof(elf_buf));
    } else {
        kputs("[error] usage: ring3 [hello|fsio|fault|brk|pipe|args|sleep|mp]\n");
        return;
    }

    if (elf_len == 0U || !elf64_load_into_arena(elf_buf, elf_len, &entry)) {
        kputs("[error] ELF64 Ring-3 load failed\n");
        return;
    }
    pmm_get_stats(&pmm_before);
    if (!vmm_create_user_space(elf_user_arena_base(), 16384U, &uspace)) {
        kputs("[error] failed to create isolated CR3 user page tables\n");
        return;
    }
    ucr3 = uspace.cr3;
    fd_reset_table();
    {
        uint64_t rdi_argc = 0U;
        uint64_t rsi_argv = 0U;
        if (kstrcmp(mode, "args") == 0) {
            const char *rest_arg = skip_spaces(args + kstrlen(mode));
            const char *argv_demo[2];
            argv_demo[0] = "args";
            argv_demo[1] = (*rest_arg != '\0') ? rest_arg : "hello_argv_ring3";
            rdi_argc = 2U;
            (void)elf64_setup_user_argv((uint8_t *)(uintptr_t)(elf_user_arena_base() + 0x3000ULL),
                                        VMM_USER_VADDR + 0x3000ULL, 2, argv_demo, &user_rsp, &rsi_argv);
        }
        sched_set_current_vmm(&uspace);
        rc = usermode_enter_args(user_entry, user_rsp, sched_current_umode_rsp_slot(), rdi_argc, rsi_argv);
        sched_set_current_vmm(NULL);
    }
    demand_mapped = uspace.demand_pages;
    fd_reset_table();
    vmm_destroy_user_space(&uspace);
    pmm_get_stats(&pmm_after);

    g_last_exit_code = rc;
    kputs("[ring3] cr3=");
    kprint_hex(ucr3);
    kputs(" vaddr=");
    kprint_hex(user_entry);
    kputs(" code=");
    kprint_i64(rc);
    if (rc == 43) {
        kputs(" (CPL=3 + CR3 + W^X verified)");
    } else if (rc == -14) {
        kputs(" (hardware W^X #PF contained, pmm_leaks=");
        kprint_u64(pmm_after.used_pages - pmm_before.used_pages);
        kputs(")");
    } else if (kstrcmp(mode, "fsio") == 0 && rc == 45) {
        kputs(" (POSIX open/write/read/close verified)");
    } else if (kstrcmp(mode, "brk") == 0 && rc == 66) {
        kputs(" (demand_pages=");
        kprint_u64(demand_mapped);
        kputs(" pmm_leaks=");
        kprint_u64(pmm_after.used_pages - pmm_before.used_pages);
        kputs(")");
    } else if (kstrcmp(mode, "pipe") == 0 && rc == 32) {
        kputs(" (POSIX pipe IPC verified, pipes_open=");
        kprint_u64(fd_pipe_active_count());
        kputs(")");
    } else if (kstrcmp(mode, "sleep") == 0 && rc == 55) {
        kputs(" (POSIX SYS_SLEEP verified)");
    } else if (kstrcmp(mode, "args") == 0 && rc == 2) {
        kputs(" (Ring-3 argc/argv ABI verified)");
    }
    kputs("\n");
}

static void cmd_mkbin(const char *args) {
    char kind[16];
    char fname[NCFS_NAME_MAX];
    size_t klen = next_token(args, kind, sizeof(kind));
    const char *rest = skip_spaces(args + klen);
    uint8_t elf_buf[512];
    size_t elf_len = 0U;

    next_token(rest, fname, sizeof(fname));
    if (kind[0] == '\0' || fname[0] == '\0') {
        kputs("[error] usage: mkbin <hello|probe|fsio|fault> <ncfs_filename>\n");
        return;
    }
    if (!ncfs_is_mounted()) {
        kputs("[error] NCFS not mounted (run 'ncfs format' first)\n");
        return;
    }
    if (kstrcmp(kind, "hello") == 0) {
        elf_len = elf64_build_ring3_demo(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(kind, "probe") == 0) {
        elf_len = elf64_build_ring3_probe(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(kind, "fsio") == 0) {
        elf_len = elf64_build_ring3_fsio(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(kind, "fault") == 0) {
        elf_len = elf64_build_ring3_fault(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(kind, "pipe") == 0) {
        elf_len = elf64_build_ring3_pipe(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(kind, "args") == 0) {
        elf_len = elf64_build_ring3_args(elf_buf, sizeof(elf_buf));
    } else if (kstrcmp(kind, "sleep") == 0) {
        elf_len = elf64_build_ring3_sleep(elf_buf, sizeof(elf_buf));
    } else {
        kputs("[error] unknown binary kind (use hello, probe, fsio, pipe, args, sleep, or fault)\n");
        return;
    }
    if (elf_len == 0U || !ncfs_write(fname, elf_buf, elf_len)) {
        kputs("[error] failed to write ELF64 binary to NCFS\n");
        return;
    }
    kputs("[mkbin] installed ELF64 '");
    kputs(kind);
    kputs("' (");
    kprint_u64(elf_len);
    kputs(" bytes) to NCFS:");
    kputs(fname);
    kputs("\n");
}

static void cmd_exec(const char *args) {
    char fname[NCFS_NAME_MAX];
    char arg_store[8][48];
    const char *argv_ptrs[8];
    int argc = 0;
    const char *cur = args;
    uint8_t *elf_buf;
    size_t elf_len = 0U;
    uint64_t entry = 0U;
    vmm_space_t uspace;
    uint64_t ucr3;
    uint64_t user_rsp = (VMM_USER_VADDR + 16384ULL - 16ULL) & ~(uint64_t)0xFULL;
    uint64_t argv_vaddr = 0U;
    int64_t rc;

    while (*cur != '\0' && argc < 8) {
        size_t tlen = next_token(cur, arg_store[argc], sizeof(arg_store[argc]));
        if (tlen == 0U) {
            break;
        }
        argv_ptrs[argc] = arg_store[argc];
        argc++;
        cur = skip_spaces(cur + tlen);
    }
    if (argc == 0) {
        kputs("[error] usage: exec <ncfs_filename> [args...]\n");
        return;
    }
    kstrncpy(fname, arg_store[0], sizeof(fname));
    elf_buf = (uint8_t *)kmalloc(4096U);
    if (!elf_buf) {
        kputs("[error] OOM allocating ELF buffer\n");
        return;
    }
    {
        char vpath[RAMFS_MAX_PATH];
        bool loaded = false;
        normalize_ramfs_path(fname, vpath, sizeof(vpath));
        if (vfs_read(vpath, (char *)elf_buf, 4096U, &elf_len)) {
            loaded = true;
        } else if (ncfs_is_mounted() && ncfs_read(fname, elf_buf, 4096U, &elf_len)) {
            loaded = true;
        }
        if (!loaded) {
            kfree(elf_buf);
            g_last_exit_code = 1;
            kputs("[error] executable not found or CRC32 corrupt: ");
            kputs(fname);
            kputs("\n");
            return;
        }
    }
    if (!elf64_load_into_arena(elf_buf, elf_len, &entry)) {
        kfree(elf_buf);
        kputs("[error] invalid ELF64 binary: ");
        kputs(fname);
        kputs("\n");
        return;
    }
    kfree(elf_buf);

    if (!vmm_create_user_space(elf_user_arena_base(), 16384U, &uspace)) {
        kputs("[error] failed to allocate isolated CR3 address space\n");
        return;
    }
    ucr3 = uspace.cr3;
    (void)elf64_setup_user_argv((uint8_t *)(uintptr_t)(elf_user_arena_base() + 0x3000ULL),
                                VMM_USER_VADDR + 0x3000ULL, argc, argv_ptrs, &user_rsp, &argv_vaddr);
    fd_reset_table();
    if (g_stdin_active && g_stdin_buf) {
        fd_set_stdin_buf(g_stdin_buf, g_stdin_len);
    }
    sched_set_current_vmm(&uspace);
    rc = usermode_enter_args(entry, user_rsp, sched_current_umode_rsp_slot(), (uint64_t)argc, argv_vaddr);
    sched_set_current_vmm(NULL);
    fd_reset_table();
    vmm_destroy_user_space(&uspace);

    g_last_exit_code = rc;
    if (!g_pipe_quiet_exec) {
        kansi(ANSI_DIM);
        kputs("[exec] ");
        kputs(fname);
        kputs(" cr3=");
        kprint_hex(ucr3);
        kputs(" vaddr=");
        kprint_hex(entry);
        kputs(" exited cleanly with code=");
        kprint_i64(rc);
        kputs("\n");
        kansi(ANSI_RESET);
    }
}

static bool vfs_exists_file(const char *path) {
    const char *nname = NULL;
    ramfs_stat_t st;
    if (vfs_is_ncfs_path(path, &nname)) {
        ncfs_stat_t nitems[NCFS_MAX_FILES];
        size_t nn;
        size_t i;
        if (!ncfs_is_mounted()) {
            return false;
        }
        nn = ncfs_list(nitems, NCFS_MAX_FILES);
        for (i = 0U; i < nn; i++) {
            if (kstrcmp(nitems[i].name, nname) == 0) {
                return true;
            }
        }
        return false;
    }
    return ramfs_stat(path, &st) && !st.is_dir;
}

static bool resolve_cmd_in_path(const char *cmd, char *out_path, size_t cap) {
    const char *path_env = env_get("PATH");
    size_t i = 0U;
    if (!cmd || cmd[0] == '\0' || !path_env) {
        return false;
    }
    if (cmd[0] == '/') {
        if (vfs_exists_file(cmd)) {
            kstrncpy(out_path, cmd, cap);
            return true;
        }
        return false;
    }
    while (path_env[i] != '\0') {
        char dir[RAMFS_MAX_PATH];
        char cand[RAMFS_MAX_PATH];
        size_t dlen = 0U;
        while (path_env[i] != '\0' && path_env[i] != ':' && dlen + 1U < sizeof(dir)) {
            dir[dlen++] = path_env[i++];
        }
        dir[dlen] = '\0';
        if (path_env[i] == ':') {
            i++;
        }
        if (dlen == 0U) {
            continue;
        }
        /* Try <dir>/<cmd> */
        kstrncpy(cand, dir, sizeof(cand));
        if (dlen + 1U < sizeof(cand)) {
            cand[dlen] = '/';
            kstrncpy(cand + dlen + 1U, cmd, sizeof(cand) - dlen - 1U);
        }
        if (vfs_exists_file(cand)) {
            kstrncpy(out_path, cand, cap);
            return true;
        }
        /* Try <dir>/<cmd>.elf */
        {
            size_t clen = kstrlen(cand);
            if (clen + 4U < sizeof(cand)) {
                kstrncpy(cand + clen, ".elf", sizeof(cand) - clen);
                if (vfs_exists_file(cand)) {
                    kstrncpy(out_path, cand, cap);
                    return true;
                }
            }
        }
    }
    return false;
}

static void cmd_ai_xform(const char *sentence) {
    ai_xform_result_t xr;
    size_t d;
    if (!sentence || *sentence == '\0') {
        kputs("[error] usage: ai xform <sentence>\n");
        return;
    }
    if (!ai_transformer_forward(sentence, &xr)) {
        kputs("[error] ai_transformer_forward failed\n");
        return;
    }
    kputs("[ai-xform] heads=2 tokens=");
    kprint_u64(xr.num_tokens);
    kputs(" h0='");
    kputs(xr.tokens[xr.head_focus_idx[0]]);
    kputs("' h1='");
    kputs(xr.tokens[xr.head_focus_idx[1]]);
    kputs("' ctx=[");
    for (d = 0; d < 4U; d++) {
        if (d > 0U) kputs(", ");
        kprint_q16(xr.context_q16[d]);
    }
    kputs("]\n");
}

static void cmd_net(const char *args) {
    char sub[16];
    next_token(args, sub, sizeof(sub));
    if (kstrcmp(sub, "info") == 0) {
        uint8_t mac[6];
        uint64_t tx = 0U;
        uint64_t rx = 0U;
        size_t i;
        if (!virtio_net_ready()) {
            kputs("[net] no VirtIO-Net NIC attached\n");
            return;
        }
        virtio_net_get_mac(mac);
        virtio_net_get_counts(&tx, &rx);
        kputs("[net] VirtIO-Net READY mac=");
        for (i = 0; i < 6U; i++) {
            if (i > 0U) kputc(':');
            print_hex_byte(mac[i]);
        }
        kputs(" ip=10.0.2.15 gw=10.0.2.2 tx=");
        kprint_u64(tx);
        kputs(" rx=");
        kprint_u64(rx);
        kputs("\n");
    } else if (kstrcmp(sub, "ping") == 0) {
        static uint16_t ping_seq = 1U;
        uint64_t rtt = 0U;
        if (!virtio_net_ready()) {
            kputs("[error] no VirtIO-Net NIC attached\n");
            return;
        }
        if (net_ping_gateway(ping_seq, &rtt)) {
            kputs("[net] ICMP Echo Reply from 10.0.2.2 seq=");
            kprint_u64(ping_seq);
            kputs(" rtt=");
            kprint_u64(rtt);
            kputs("ms\n");
            ping_seq++;
        } else {
            kputs("[error] ping 10.0.2.2 timed out\n");
        }
    } else if (kstrcmp(sub, "rpc") == 0) {
        if (!virtio_net_ready()) {
            kputs("[net-rpc] VirtIO-Net not attached\n");
            return;
        }
        kputs("[net-rpc] UDP port=");
        kprint_u64(NET_RPC_PORT);
        kputs(" ip=10.0.2.15 handled=");
        kprint_u64(net_rpc_handled_count());
        kputs(" cmds=PING|ASK|RECALL|REMEMBER|ATTN|XFORM|STATUS\n");
    } else if (kstrcmp(sub, "http") == 0) {
        if (!virtio_net_ready()) {
            kputs("[net-http] VirtIO-Net not attached\n");
            return;
        }
        kputs("[net-http] TCP port=");
        kprint_u64(NET_HTTP_PORT);
        kputs(" ip=10.0.2.15 handled=");
        kprint_u64(net_http_handled_count());
        kputs(" routes=/ui,/status,/ps,/ls,/ask,/recall,/xform,POST:/remember,/train\n");
    } else {
        kputs("[error] usage: net <info|ping|rpc|http>\n");
    }
}

static void cmd_ncfs(const char *args) {
    char sub[16];
    size_t slen = next_token(args, sub, sizeof(sub));
    const char *rest = skip_spaces(args + slen);

    if (kstrcmp(sub, "format") == 0) {
        if (ncfs_format()) {
            kputs("[ncfs] formatted & mounted persistent filesystem on VirtIO disk\n");
        } else {
            kputs("[error] ncfs format failed (no disk attached)\n");
        }
    } else if (kstrcmp(sub, "ls") == 0) {
        ncfs_stat_t items[NCFS_MAX_FILES];
        size_t n = ncfs_list(items, NCFS_MAX_FILES);
        size_t i;
        if (!ncfs_is_mounted()) {
            kputs("[ncfs] not mounted (run 'ncfs format')\n");
            return;
        }
        for (i = 0; i < n; i++) {
            kputs("[NCFS] ");
            kputs(items[i].name);
            kputs(" (");
            kprint_u64(items[i].size);
            kputs(" bytes)\n");
        }
    } else if (kstrcmp(sub, "write") == 0) {
        char name[NCFS_NAME_MAX];
        size_t nlen = next_token(rest, name, sizeof(name));
        const char *text = skip_spaces(rest + nlen);
        if (name[0] == '\0' || *text == '\0') {
            kputs("[error] usage: ncfs write <name> <text>\n");
            return;
        }
        if (ncfs_write(name, (const uint8_t *)text, kstrlen(text))) {
            kputs("[ncfs] persisted ");
            kprint_u64(kstrlen(text));
            kputs(" bytes to ");
            kputs(name);
            kputs("\n");
        } else {
            kputs("[error] ncfs write failed\n");
        }
    } else if (kstrcmp(sub, "cat") == 0) {
        char name[NCFS_NAME_MAX];
        uint8_t buf[512];
        size_t len = 0;
        next_token(rest, name, sizeof(name));
        if (!ncfs_read(name, buf, sizeof(buf) - 1U, &len)) {
            kputs("[error] ncfs read failed or CRC32 mismatch\n");
            return;
        }
        buf[len] = '\0';
        kputs((const char *)buf);
        if (len == 0U || buf[len - 1U] != '\n') {
            kputs("\n");
        }
    } else if (kstrcmp(sub, "rm") == 0) {
        char name[NCFS_NAME_MAX];
        next_token(rest, name, sizeof(name));
        if (ncfs_delete(name)) {
            kputs("[ncfs] deleted ");
            kputs(name);
            kputs("\n");
        } else {
            kputs("[error] ncfs delete failed\n");
        }
    } else {
        kputs("[error] usage: ncfs <format|ls|write|cat|rm>\n");
    }
}

#define AI_BRAIN_PATH "/etc/ai_brain.bin"
#define AI_BRAIN_PREV "/etc/ai_brain.prev"

static void cmd_ai_save(void) {
    size_t need = ai_serialize_size();
    size_t nsec = (need + 511U) / 512U;
    uint8_t *buf;
    size_t out_len = 0;
    size_t i;

    if (system_disk_active()) {
        uint8_t *prev_buf;
        uint32_t prev_len = 0;
        bool had_prev = false;
        if (system_disk_readonly()) {
            kputs("[error] NCFS2 is read-only; ai save refused\n");
            return;
        }
        buf = (uint8_t *)kcalloc(nsec, 512U);
        if (!buf) {
            kputs("[error] OOM allocating persistence buffer\n");
            return;
        }
        prev_buf = (uint8_t *)kcalloc(nsec, 512U);
        if (prev_buf && ncfs2_read_file(AI_BRAIN_PATH, prev_buf, (uint32_t)(nsec * 512U), &prev_len) && prev_len > 0U) {
            if (ncfs2_write_file(AI_BRAIN_PREV, prev_buf, prev_len)) {
                had_prev = true;
            }
        }
        if (prev_buf) kfree(prev_buf);
        if (!ai_serialize(buf, nsec * 512U, &out_len)) {
            kfree(buf);
            kputs("[error] ai_serialize failed\n");
            return;
        }
        if (!ncfs2_write_file(AI_BRAIN_PATH, buf, (uint32_t)out_len)) {
            kfree(buf);
            kputs("[error] NCFS2 write failed during ai save\n");
            return;
        }
        kfree(buf);
        kputs("[ai-core] saved ");
        kprint_u64(out_len);
        kputs(" bytes (CRC32 protected) to " AI_BRAIN_PATH " on NCFS2");
        if (had_prev) kputs(" (backup: " AI_BRAIN_PREV ")");
        kputs("\n");
        return;
    }

    if (!block_ready()) {
        kputs("[error] no VirtIO-Blk disk attached for ai save\n");
        return;
    }
    buf = (uint8_t *)kcalloc(nsec, 512U);
    if (!buf) {
        kputs("[error] OOM allocating persistence buffer\n");
        return;
    }
    if (!ai_serialize(buf, nsec * 512U, &out_len)) {
        kfree(buf);
        kputs("[error] ai_serialize failed\n");
        return;
    }
    for (i = 0; i < nsec; i++) {
        if (!block_write_sector(AI_DISK_START_SEC + (uint64_t)i, buf + i * 512U)) {
            kfree(buf);
            kputs("[error] VirtIO write failed during ai save\n");
            return;
        }
    }
    kfree(buf);
    kputs("[ai-core] saved ");
    kprint_u64(out_len);
    kputs(" bytes (");
    kprint_u64(nsec);
    kputs(" sectors, CRC32 protected) to VirtIO disk\n");
}

static void cmd_ai_load(void) {
    size_t need = ai_serialize_size();
    size_t nsec = (need + 511U) / 512U;
    uint8_t *buf;
    size_t i;

    if (system_disk_active()) {
        uint32_t got = 0;
        buf = (uint8_t *)kcalloc(nsec, 512U);
        if (!buf) {
            kputs("[error] OOM allocating persistence buffer\n");
            return;
        }
        if (!ncfs2_read_file(AI_BRAIN_PATH, buf, (uint32_t)(nsec * 512U), &got) || got == 0U) {
            kfree(buf);
            kputs("[error] no saved AI brain at " AI_BRAIN_PATH "\n");
            return;
        }
        if (!ai_deserialize(buf, got)) {
            kfree(buf);
            kputs("[error] invalid or corrupt AI weight blob (magic/CRC32 mismatch)\n");
            return;
        }
        kfree(buf);
        kputs("[ai-core] loaded & verified AI weights from " AI_BRAIN_PATH " (CRC32 OK)\n");
        return;
    }

    if (!block_ready()) {
        kputs("[error] no VirtIO-Blk disk attached for ai load\n");
        return;
    }
    buf = (uint8_t *)kcalloc(nsec, 512U);
    if (!buf) {
        kputs("[error] OOM allocating persistence buffer\n");
        return;
    }
    for (i = 0; i < nsec; i++) {
        if (!block_read_sector(AI_DISK_START_SEC + (uint64_t)i, buf + i * 512U)) {
            kfree(buf);
            kputs("[error] VirtIO read failed during ai load\n");
            return;
        }
    }
    if (!ai_deserialize(buf, nsec * 512U)) {
        kfree(buf);
        kputs("[error] invalid or corrupt AI weight blob (magic/CRC32 mismatch)\n");
        return;
    }
    kfree(buf);
    kputs("[ai-core] loaded & verified AI weights from VirtIO disk (CRC32 OK)\n");
}

static void cmd_ai_rollback(void) {
    size_t need = ai_serialize_size();
    size_t nsec = (need + 511U) / 512U;
    uint8_t *buf;
    uint32_t got = 0;

    if (!system_disk_active()) {
        kputs("[error] ai rollback requires mounted NCFS2 system disk\n");
        return;
    }
    buf = (uint8_t *)kcalloc(nsec, 512U);
    if (!buf) {
        kputs("[error] OOM allocating rollback buffer\n");
        return;
    }
    if (!ncfs2_read_file(AI_BRAIN_PREV, buf, (uint32_t)(nsec * 512U), &got) || got == 0U) {
        kfree(buf);
        kputs("[error] no rollback snapshot at " AI_BRAIN_PREV "\n");
        return;
    }
    if (!ai_deserialize(buf, got)) {
        kfree(buf);
        kputs("[error] corrupt rollback snapshot (magic/CRC32 mismatch)\n");
        return;
    }
    if (!system_disk_readonly()) {
        (void)ncfs2_write_file(AI_BRAIN_PATH, buf, got);
    }
    kfree(buf);
    kputs("[ai-core] rolled back AI weights from " AI_BRAIN_PREV " (CRC32 OK)\n");
}

static void cmd_ai_status(void) {
    uint32_t inf = 0, upd = 0;
    ramfs_stat_t st;
    ai_get_stats(&inf, &upd);
    kputs("[ai-core] inferences=");
    kprint_u64(inf);
    kputs(" updates=");
    kprint_u64(upd);
    kputs(" mem_facts=");
    kprint_u64(ai_mem_count());
    kputs(" auto_route=");
    kputs(g_ai_auto_route ? "on" : "off");
    if (system_disk_active()) {
        kputs(" storage=NCFS2(");
        kputs(system_disk_readonly() ? "ro" : "rw");
        kputs(") saved=");
        kputs(ncfs2_stat(AI_BRAIN_PATH, &st) ? "yes" : "no");
        kputs(" prev=");
        kputs(ncfs2_stat(AI_BRAIN_PREV, &st) ? "yes" : "no");
    } else {
        kputs(" storage=");
        kputs(block_ready() ? "VirtIO-Blk" : "none");
    }
    kputs("\n");
}

static void cmd_ai_attn(const char *sentence) {
    ai_attn_result_t r;
    size_t i;
    if (!sentence || *sentence == '\0') {
        kputs("[error] usage: ai attn <sentence>\n");
        return;
    }
    if (!ai_attn_forward(sentence, &r)) {
        kputs("[error] ai_attn_forward failed\n");
        return;
    }
    kputs("[ai-attn] tokens=");
    kprint_u64(r.num_tokens);
    kputs(" top_focus='");
    kputs(r.tokens[r.top_focus_idx]);
    kputs("'\n  row0_softmax: ");
    for (i = 0; i < r.num_tokens; i++) {
        kputs(r.tokens[i]);
        kputc('=');
        kprint_q16(r.weights_q16[0][i]);
        kputc(' ');
    }
    kputs("\n");
}

static void cmd_ai_reflex(void) {
    kheap_stats_t hs;
    ai_reflex_state_t rs;
    uint32_t inf = 0U;
    uint32_t upd = 0U;

    kheap_get_stats(&hs);
    ai_reflex_update(hs.used_bytes, hs.total_bytes, sched_active_count(), SCHED_MAX_TASKS, &rs);
    ai_get_stats(&inf, &upd);

    kputs("[ai-reflex] level=");
    if (rs.level == REFLEX_NOMINAL) {
        kputs("NOMINAL");
    } else if (rs.level == REFLEX_ELEVATED) {
        kputs("ELEVATED");
    } else {
        kputs("CRITICAL");
    }
    kputs(" pressure=");
    kprint_q16(rs.pressure_q16);
    kputs(" mem_ratio=");
    kprint_q16(rs.mem_ratio_q16);
    kputs(" task_ratio=");
    kprint_q16(rs.task_ratio_q16);
    kputs(" samples=");
    kprint_u64(rs.samples);
    kputs(" inferences=");
    kprint_u64(inf);
    kputs(" weight_updates=");
    kprint_u64(upd);
    kputs("\n");
}

static void cmd_ai_ask(const char *query) {
    ai_infer_result_t res;
    if (!query || query[0] == '\0') {
        kputs("[error] usage: ai ask <query>\n");
        return;
    }
    if (!ai_classify(query, &res)) {
        kputs("[error] ai_classify failed (empty/invalid input)\n");
        return;
    }

    kputs("[ai-core] intent=");
    kputs(ai_intent_name(res.intent));
    kputs(" confidence=");
    kprint_i64((int64_t)res.confidence_pct);
    kputs("% inferences=");
    kprint_u64(res.inferences_total);
    kputs("\n");

    switch (res.intent) {
        case INTENT_SYS_STATUS:
            kputs("[ai-action] Live Kernel Telemetry -> uptime=");
            kprint_u64(pit_uptime_ms());
            kputs("ms tasks=");
            kprint_u64(sched_active_count());
            kputs("\n");
            break;
        case INTENT_MEM_DIAG:
            cmd_mem();
            break;
        case INTENT_FS_HELP:
            kputs("[ai-action] RamFS mounted. Files currently stored:\n");
            cmd_ls("-a");
            break;
        case INTENT_SCHED_INFO:
            cmd_ps(true);
            break;
        case INTENT_AI_EXPLAIN:
            kputs("[ai-action] NC-MLP-Q16 (64->16->6 + residual) & Q16 Self-Attention run in pure integer math with VirtIO CRC32 persistence.\n");
            break;
        case INTENT_SECURITY_CHECK:
            kputs("[ai-action] Kernel Integrity: kheap_canary=");
            kputs(kheap_verify() ? "PASS" : "FAIL");
            kputs(", ramfs_traversal_guard=ACTIVE, pid0_kill_guard=ACTIVE\n");
            break;
        default:
            break;
    }
}

static void cmd_ai_natural(const char *query) {
    ai_mem_hit_t hit;
    kputs("[ai-router] natural-language query -> \"");
    kputs(query);
    kputs("\"\n");
    if (ai_mem_recall(query, &hit) && hit.score_q16 >= 3276) {
        kputs("[ai-router] recalled memory (score=");
        kprint_q16(hit.score_q16);
        kputs("): ");
        kputs(hit.text);
        kputs("\n");
    }
    cmd_ai_ask(query);
}


static void cmd_test(const char *args) {
    char t1[RAMFS_MAX_PATH];
    char t2[RAMFS_MAX_PATH];
    char t3[RAMFS_MAX_PATH];
    size_t n1 = next_token(args, t1, sizeof(t1));
    const char *r1 = skip_spaces(args + n1);
    size_t n2 = next_token(r1, t2, sizeof(t2));
    const char *r2 = skip_spaces(r1 + n2);

    t3[0] = '\0';
    (void)next_token(r2, t3, sizeof(t3));

    if (kstrcmp(t1, "-f") == 0 && t2[0] != '\0') {
        char path[RAMFS_MAX_PATH];
        normalize_ramfs_path(t2, path, sizeof(path));
        g_last_exit_code = vfs_exists_file(path) ? 0 : 1;
        return;
    }
    if (kstrcmp(t1, "-d") == 0 && t2[0] != '\0') {
        char path[RAMFS_MAX_PATH];
        normalize_ramfs_path(t2, path, sizeof(path));
        g_last_exit_code = ramfs_is_dir(path) ? 0 : 1;
        return;
    }
    if (t1[0] != '\0' && kstrcmp(t2, "=") == 0) {
        g_last_exit_code = (kstrcmp(t1, t3) == 0) ? 0 : 1;
        return;
    }
    if (t1[0] != '\0' && kstrcmp(t2, "!=") == 0) {
        g_last_exit_code = (kstrcmp(t1, t3) != 0) ? 0 : 1;
        return;
    }
    g_last_exit_code = 1;
}

static void execute_single_cmd(const char *line) {
    const char *p = skip_spaces(line);
    char cmd[32];
    size_t n;

    if (*p == '\0') {
        return;
    }
    n = next_token(p, cmd, sizeof(cmd));
    p = skip_spaces(p + n);

    if (kstrcmp(cmd, "help") == 0) {
        cmd_help();
    } else if (kstrcmp(cmd, "bootlog") == 0) {
        boot_log_show();
    } else if (kstrcmp(cmd, "uname") == 0) {
        kputs("NC-OS " NCOS_VERSION " " NCOS_ARCH " bare-metal strict-c99\n");
    } else if (kstrcmp(cmd, "uptime") == 0) {
        kputs("[uptime] ticks=");
        kprint_u64(pit_ticks());
        kputs(" uptime_ms=");
        kprint_u64(pit_uptime_ms());
        kputs("\n");
    } else if (kstrcmp(cmd, "date") == 0) {
        cmd_date();
    } else if (kstrcmp(cmd, "mem") == 0) {
        cmd_mem();
    } else if (kstrcmp(cmd, "pmm") == 0) {
        cmd_pmm();
    } else if (kstrcmp(cmd, "ps") == 0) {
        cmd_ps(false);
    } else if (kstrcmp(cmd, "top") == 0) {
        cmd_ps(true);
    } else if (kstrcmp(cmd, "yield") == 0) {
        sched_yield();
        kputs("[sched] context switch completed\n");
    } else if (kstrcmp(cmd, "ipc") == 0) {
        cmd_ipc(p);
    } else if (kstrcmp(cmd, "disk") == 0) {
        cmd_disk(p);
    } else if (kstrcmp(cmd, "ncfs") == 0) {
        cmd_ncfs(p);
    } else if (kstrcmp(cmd, "net") == 0) {
        cmd_net(p);
    } else if (kstrcmp(cmd, "ring3") == 0) {
        cmd_ring3(p);
    } else if (kstrcmp(cmd, "preempt") == 0) {
        cmd_preempt_test();
    } else if (kstrcmp(cmd, "mkbin") == 0) {
        cmd_mkbin(p);
    } else if (kstrcmp(cmd, "exec") == 0) {
        cmd_exec(p);
    } else if (kstrcmp(cmd, "spawn") == 0) {
        char name[SCHED_NAME_MAX];
        if (*p == '\0') {
            kputs("[error] usage: spawn <name>\n");
            return;
        }
        next_token(p, name, sizeof(name));
        {
            int pid = sched_spawn(name, agent_worker_entry, NULL, 5U);
            if (pid < 0) {
                kputs("[error] failed to spawn task (table full or invalid name)\n");
            } else {
                kputs("[sched] spawned task '");
                kputs(name);
                kputs("' pid=");
                kprint_i64((int64_t)pid);
                kputs("\n");
            }
        }
    } else if (kstrcmp(cmd, "kill") == 0) {
        char tok[32];
        uint64_t pid = 0;
        next_token(p, tok, sizeof(tok));
        if (!kparse_u64(tok, &pid)) {
            kputs("[error] usage: kill <pid>\n");
            return;
        }
        if (!sched_kill((uint32_t)pid)) {
            kputs("[error] cannot kill pid ");
            kprint_u64(pid);
            kputs(" (protected or not found)\n");
        } else {
            kputs("[sched] killed pid=");
            kprint_u64(pid);
            kputs("\n");
        }
    } else if (kstrcmp(cmd, "pwd") == 0) {
        kputs(g_cwd);
        kputs("\n");
    } else if (kstrcmp(cmd, "cd") == 0) {
        char raw[RAMFS_MAX_PATH];
        char path[RAMFS_MAX_PATH];
        next_token(p, raw, sizeof(raw));
        if (raw[0] == '\0') {
            kstrncpy(g_cwd, "/", sizeof(g_cwd));
            return;
        }
        normalize_ramfs_path(raw, path, sizeof(path));
        if (!ramfs_is_dir(path)) {
            kputs("[error] not a directory: ");
            kputs(raw);
            kputs("\n");
        } else {
            kstrncpy(g_cwd, path, sizeof(g_cwd));
        }
    } else if (kstrcmp(cmd, "mkdir") == 0) {
        char raw[RAMFS_MAX_PATH];
        char path[RAMFS_MAX_PATH];
        next_token(p, raw, sizeof(raw));
        normalize_ramfs_path(raw, path, sizeof(path));
        if (path[0] == '\0' || !ramfs_mkdir(path)) {
            kputs("[error] failed to create directory: ");
            kputs(raw);
            kputs("\n");
        } else {
            kputs("[ramfs] mkdir ");
            kputs(path);
            kputs("\n");
        }
    } else if (kstrcmp(cmd, "ls") == 0) {
        cmd_ls(p);
    } else if (kstrcmp(cmd, "grep") == 0) {
        cmd_grep(p);
    } else if (kstrcmp(cmd, "wc") == 0) {
        cmd_wc(p);
    } else if (kstrcmp(cmd, "sh") == 0) {
        cmd_sh(p);
    } else if (kstrcmp(cmd, "env") == 0) {
        cmd_env();
    } else if (kstrcmp(cmd, "export") == 0) {
        cmd_export(p);
    } else if (kstrcmp(cmd, "unset") == 0) {
        cmd_unset(p);
    } else if (kstrcmp(cmd, "jobs") == 0) {
        cmd_jobs();
    } else if (kstrcmp(cmd, "wait") == 0) {
        cmd_wait(p);
    } else if (kstrcmp(cmd, "test") == 0) {
        cmd_test(p);
    } else if (kstrcmp(cmd, "sleep") == 0) {
        uint64_t ms = 0U;
        if (!kparse_u64(p, &ms)) {
            kputs("[error] usage: sleep <ms>\n");
            g_last_exit_code = 1;
        } else {
            if (ms > 5000U) ms = 5000U;
            sched_sleep_ms(ms);
            g_last_exit_code = 0;
        }
    } else if (kstrcmp(cmd, "echo") == 0) {
        char qbuf[SHELL_LINE_MAX];
        size_t qi = 0U;
        size_t qo = 0U;
        char qc = 0;
        while (p[qi] != '\0' && qo + 1U < sizeof(qbuf)) {
            if (qc == 0 && (p[qi] == '\'' || p[qi] == '"')) {
                qc = p[qi++];
            } else if (qc != 0 && p[qi] == qc) {
                qc = 0;
                qi++;
            } else {
                qbuf[qo++] = p[qi++];
            }
        }
        qbuf[qo] = '\0';
        kputs(qbuf);
        kputs("\n");
        g_last_exit_code = 0;
    } else if (kstrcmp(cmd, "cp") == 0) {
        cmd_cp(p);
    } else if (kstrcmp(cmd, "mv") == 0) {
        cmd_mv(p);
    } else if (kstrcmp(cmd, "cat") == 0) {
        char raw[RAMFS_MAX_PATH];
        char path[RAMFS_MAX_PATH];
        char buf[RAMFS_MAX_CONTENT];
        size_t len = 0;
        next_token(p, raw, sizeof(raw));
        if (raw[0] == '\0' && g_stdin_active && g_stdin_buf) {
            kputs(g_stdin_buf);
            if (g_stdin_len == 0U || g_stdin_buf[g_stdin_len - 1U] != '\n') {
                kputs("\n");
            }
            return;
        }
        normalize_ramfs_path(raw, path, sizeof(path));
        if (!vfs_read(path, buf, sizeof(buf), &len)) {
            kputs("[error] file not found or invalid path: ");
            kputs(raw);
            kputs("\n");
        } else {
            kputs(buf);
            if (len == 0 || buf[len - 1U] != '\n') {
                kputs("\n");
            }
        }
    } else if (kstrcmp(cmd, "write") == 0) {
        char raw[RAMFS_MAX_PATH];
        char path[RAMFS_MAX_PATH];
        size_t plen = next_token(p, raw, sizeof(raw));
        const char *content = skip_spaces(p + plen);
        normalize_ramfs_path(raw, path, sizeof(path));
        if (path[0] == '\0' || *content == '\0') {
            kputs("[error] usage: write <path> <text>\n");
            return;
        }
        if (!vfs_write(path, content, kstrlen(content))) {
            kputs("[error] failed to write file (invalid path, readonly, or full)\n");
        } else {
            kputs("[ramfs] wrote ");
            kprint_u64(kstrlen(content));
            kputs(" bytes to ");
            kputs(path);
            kputs("\n");
        }
    } else if (kstrcmp(cmd, "rm") == 0) {
        char raw[RAMFS_MAX_PATH];
        char path[RAMFS_MAX_PATH];
        next_token(p, raw, sizeof(raw));
        normalize_ramfs_path(raw, path, sizeof(path));
        if (!vfs_delete(path)) {
            kputs("[error] cannot delete file (readonly or not found): ");
            kputs(raw);
            kputs("\n");
        } else {
            kputs("[ramfs] deleted ");
            kputs(path);
            kputs("\n");
        }
    } else if (kstrcmp(cmd, "ai") == 0) {
        char sub[24];
        size_t slen = next_token(p, sub, sizeof(sub));
        const char *rest = skip_spaces(p + slen);
        if (kstrcmp(sub, "ask") == 0) {
            cmd_ai_ask(rest);
        } else if (kstrcmp(sub, "reflex") == 0) {
            cmd_ai_reflex();
        } else if (kstrcmp(sub, "agent") == 0) {
            cmd_ai_agent(rest);
        } else if (kstrcmp(sub, "auto") == 0) {
            if (kstrcmp(rest, "on") == 0) {
                g_ai_auto_route = true;
                kputs("[ai-router] natural-language auto-routing ON\n");
            } else if (kstrcmp(rest, "off") == 0) {
                g_ai_auto_route = false;
                kputs("[ai-router] natural-language auto-routing OFF\n");
            } else {
                kputs("[error] usage: ai auto <on|off>\n");
            }
        } else if (kstrcmp(sub, "save") == 0) {
            cmd_ai_save();
        } else if (kstrcmp(sub, "load") == 0) {
            cmd_ai_load();
        } else if (kstrcmp(sub, "rollback") == 0) {
            cmd_ai_rollback();
        } else if (kstrcmp(sub, "status") == 0) {
            cmd_ai_status();
        } else if (kstrcmp(sub, "attn") == 0) {
            cmd_ai_attn(rest);
        } else if (kstrcmp(sub, "xform") == 0) {
            cmd_ai_xform(rest);
        } else if (kstrcmp(sub, "remember") == 0) {
            if (ai_mem_remember(rest)) {
                bool persisted = ai_mem_persist_disk();
                kputs("[ai-mem] stored fact (count=");
                kprint_u64(ai_mem_count());
                kputs(persisted ? ", persisted)\n" : ")\n");
            } else {
                kputs("[error] ai remember failed\n");
            }
        } else if (kstrcmp(sub, "recall") == 0) {
            ai_mem_hit_t hit;
            if (ai_mem_recall(rest, &hit)) {
                kputs("[ai-mem] score=");
                kprint_q16(hit.score_q16);
                kputs(" fact=");
                kputs(hit.text);
                kputs("\n");
            } else {
                kputs("[ai-mem] no match found\n");
            }
        } else if (kstrcmp(sub, "train") == 0) {
            char iname[32];
            size_t ilen = next_token(rest, iname, sizeof(iname));
            const char *phrase = skip_spaces(rest + ilen);
            ai_intent_t target;
            if (!ai_parse_intent(iname, &target) || *phrase == '\0') {
                kputs("[error] usage: ai train <SYS_STATUS|MEM_DIAG|FS_HELP|SCHED_INFO|AI_EXPLAIN|SECURITY_CHECK> <phrase>\n");
                return;
            }
            if (ai_train_sample(target, phrase, 8U)) {
                kputs("[ai-core] trained intent=");
                kputs(ai_intent_name(target));
                kputs(" epochs=8 ok\n");
            } else {
                kputs("[error] training failed\n");
            }
        } else if (kstrcmp(sub, "llm") == 0) {
            llm_config_t lcfg;
            static char lreq[1280];
            size_t rlen;
            if (*rest == '\0') {
                kputs("[error] usage: ai llm <prompt>\n");
                return;
            }
            llm_config_default(&lcfg);
            rlen = llm_build_http_request(&lcfg, rest, lreq, sizeof(lreq));
            if (rlen == 0U) {
                kputs("[error] ai llm request build failed\n");
                return;
            }
            static char reply[32768], answer[16384];
            const char *error = net_gateway_request(lcfg.port, lreq, rlen, reply, sizeof(reply));
            if (error) {
                kputs("[ai-llm] ");
                kputs(error);
            } else if (kstrncmp(reply, "HTTP/1.0 200 ", 13U) &&
                       kstrncmp(reply, "HTTP/1.1 200 ", 13U)) {
                kputs("[ai-llm] HTTP error");
            } else if (!llm_extract_response(reply, answer, sizeof(answer))) {
                kputs("[ai-llm] invalid response");
            } else {
                kputs("[ai-llm] ");
                for (size_t i = 0; answer[i]; ++i) {
                    unsigned char ch = (unsigned char)answer[i];
                    if (ch == 10U || ch == 9U || (ch >= 32U && ch != 127U)) kputc((char)ch);
                }
            }
            kputs("\n");
        } else {
            kputs("[error] usage: ai <status|ask|train|save|load|rollback|attn|xform|remember|recall|reflex|agent|llm> ...\n");
        }
    } else if (kstrcmp(cmd, "fsck") == 0) {
        kputs(system_disk_check() ? "[fsck] GPT + NCFS2 OK\n" : "[fsck] failed or no system volume\n");
    } else if (kstrcmp(cmd, "selftest") == 0) {
        bool ok = kernel_run_selftest();
        kputs(ok ? "[selftest] ALL PASSED\n" : "[selftest] FAILED\n");
    } else if (kstrcmp(cmd, "reboot") == 0) {
        arch_reboot();
    } else if (kstrcmp(cmd, "history") == 0) {
        cmd_history();
    } else if (kstrcmp(cmd, "?") == 0) {
        if (*p == '\0') {
            kputs("[error] usage: ? <natural language query>\n");
        } else {
            cmd_ai_natural(p);
        }
    } else if (kstrcmp(cmd, "halt") == 0) {
        arch_shutdown_qemu(0U);
    } else {
        char resolved[RAMFS_MAX_PATH];
        if (resolve_cmd_in_path(cmd, resolved, sizeof(resolved))) {
            char exec_line[SHELL_LINE_MAX];
            size_t rlen;
            kstrncpy(exec_line, resolved, sizeof(exec_line));
            rlen = kstrlen(exec_line);
            if (*p != '\0' && rlen + 2U < sizeof(exec_line)) {
                exec_line[rlen++] = ' ';
                kstrncpy(exec_line + rlen, p, sizeof(exec_line) - rlen);
            }
            cmd_exec(exec_line);
        } else if (g_ai_auto_route && *p != '\0') {
            cmd_ai_natural(skip_spaces(line));
        } else {
            g_last_exit_code = 127;
            kputs("[error] unknown command: ");
            kputs(cmd);
            kputs(" (type 'help')\n");
        }
    }
}

static void trim_trailing_spaces(char *buf) {
    size_t len = kstrlen(buf);
    while (len > 0U && (buf[len - 1U] == ' ' || buf[len - 1U] == '\t')) {
        buf[--len] = '\0';
    }
}

static void write_redirect_output(const char *raw_target, bool append, const char *data, size_t len) {
    char path[RAMFS_MAX_PATH];
    char merged[RAMFS_MAX_CONTENT];
    size_t out_len = 0U;

    normalize_ramfs_path(raw_target, path, sizeof(path));
    if (path[0] == '\0') {
        kputs("[error] redirect: missing destination file\n");
        return;
    }
    if (append) {
        size_t exist_len = 0U;
        if (vfs_read(path, merged, sizeof(merged), &exist_len)) {
            out_len = exist_len;
        }
    }
    if (len > 0U) {
        size_t room = (out_len + 1U < sizeof(merged)) ? (sizeof(merged) - 1U - out_len) : 0U;
        size_t copy = (len < room) ? len : room;
        if (copy > 0U) {
            kmemcpy(merged + out_len, data, copy);
            out_len += copy;
        }
    }
    merged[out_len] = '\0';
    if (!vfs_write(path, merged, out_len)) {
        kputs("[error] redirect failed (readonly or invalid path): ");
        kputs(path);
        kputs("\n");
    }
}

static void launch_bg_job(const char *cmd_str) {
    char cmd[24];
    size_t clen = next_token(cmd_str, cmd, sizeof(cmd));
    const char *rest = skip_spaces(cmd_str + clen);
    int slot = -1;
    size_t i;
    int pid;

    for (i = 0U; i < SHELL_MAX_JOBS; i++) {
        if (!g_jobs[i].used || g_jobs[i].done) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        kputs("[error] bg job table full\n");
        return;
    }
    kmemset(&g_jobs[slot], 0, sizeof(bg_job_t));

    if (kstrcmp(cmd, "ring3") == 0) {
        char mode[16];
        size_t mlen = next_token(rest, mode, sizeof(mode));
        const char *extra = skip_spaces(rest + mlen);
        if (kstrcmp(mode, "sleep") == 0) {
            g_jobs[slot].elf_len = elf64_build_ring3_sleep(g_jobs[slot].elf_buf, sizeof(g_jobs[slot].elf_buf));
            kstrncpy(g_jobs[slot].name, "r3_sleep", SCHED_NAME_MAX);
        } else if (kstrcmp(mode, "args") == 0) {
            g_jobs[slot].elf_len = elf64_build_ring3_args(g_jobs[slot].elf_buf, sizeof(g_jobs[slot].elf_buf));
            kstrncpy(g_jobs[slot].name, "r3_args", SCHED_NAME_MAX);
            g_jobs[slot].argc = 2;
            kstrncpy(g_jobs[slot].argv_buf[0], "args", 32U);
            kstrncpy(g_jobs[slot].argv_buf[1], (*extra != '\0') ? extra : "bg_arg", 32U);
        } else if (kstrcmp(mode, "hello") == 0 || mode[0] == '\0') {
            g_jobs[slot].elf_len = elf64_build_ring3_demo(g_jobs[slot].elf_buf, sizeof(g_jobs[slot].elf_buf));
            kstrncpy(g_jobs[slot].name, "r3_hello", SCHED_NAME_MAX);
        } else {
            kputs("[error] bg '&' supports: ring3 <hello|sleep|args> & or exec <file> [args] &\n");
            return;
        }
    } else if (kstrcmp(cmd, "exec") == 0) {
        const char *cur = rest;
        int argc = 0;
        size_t flen = 0U;
        while (*cur != '\0' && argc < 4) {
            size_t tlen = next_token(cur, g_jobs[slot].argv_buf[argc], 32U);
            if (tlen == 0U) {
                break;
            }
            argc++;
            cur = skip_spaces(cur + tlen);
        }
        {
            char vpath[RAMFS_MAX_PATH];
            bool ok = false;
            if (argc > 0) {
                normalize_ramfs_path(g_jobs[slot].argv_buf[0], vpath, sizeof(vpath));
                if (vfs_read(vpath, (char *)g_jobs[slot].elf_buf, sizeof(g_jobs[slot].elf_buf), &flen)) {
                    ok = true;
                } else if (ncfs_is_mounted() &&
                           ncfs_read(g_jobs[slot].argv_buf[0], g_jobs[slot].elf_buf, sizeof(g_jobs[slot].elf_buf), &flen)) {
                    ok = true;
                }
            }
            if (!ok) {
                kputs("[error] bg exec: binary not found\n");
                return;
            }
        }
        g_jobs[slot].elf_len = flen;
        g_jobs[slot].argc = argc;
        kstrncpy(g_jobs[slot].name, g_jobs[slot].argv_buf[0], SCHED_NAME_MAX);
    } else {
        kputs("[error] bg '&' supports: ring3 <hello|sleep|args> & or exec <file> [args] &\n");
        return;
    }

    g_jobs[slot].used = true;
    g_jobs[slot].job_id = g_next_job_id++;
    pid = sched_spawn(g_jobs[slot].name, bg_ring3_job_task, &g_jobs[slot], 5U);
    if (pid < 0) {
        g_jobs[slot].used = false;
        kputs("[error] failed to spawn background job\n");
        return;
    }
    g_jobs[slot].pid = (uint32_t)pid;
    kputs("[job ");
    kprint_u64(g_jobs[slot].job_id);
    kputs("] started pid=");
    kprint_u64(g_jobs[slot].pid);
    kputs(" (");
    kputs(g_jobs[slot].name);
    kputs(")\n");
}

static void execute_pipeline_or_cmd(const char *line) {
    const char *p = skip_spaces(line);
    char expanded[SHELL_LINE_MAX];
    char work[SHELL_LINE_MAX];
    char redir_target[RAMFS_MAX_PATH];
    bool has_redir = false;
    bool redir_append = false;
    char *pipe_pos = NULL;
    size_t i;
    size_t wlen;

    if (*p == '\0') {
        return;
    }
    if (p[0] == '?') {
        execute_single_cmd(p);
        return;
    }

    expand_env_vars(p, expanded, sizeof(expanded));
    kstrncpy(work, skip_spaces(expanded), sizeof(work));
    trim_trailing_spaces(work);
    wlen = kstrlen(work);
    if (wlen == 0U) {
        return;
    }

    /* Background job launch via trailing '&' */
    if (work[wlen - 1U] == '&') {
        work[wlen - 1U] = '\0';
        trim_trailing_spaces(work);
        launch_bg_job(work);
        return;
    }
    redir_target[0] = '\0';

    /* Find output redirection (> or >>), ignoring quoted text */
    {
        char rq = 0;
        for (i = 0U; work[i] != '\0'; i++) {
            if (rq == 0 && (work[i] == '\'' || work[i] == '"')) {
                rq = work[i];
                continue;
            }
            if (rq != 0) {
                if (work[i] == rq) rq = 0;
                continue;
            }
            if (work[i] == '>') {
            const char *after;
            has_redir = true;
            if (work[i + 1U] == '>') {
                redir_append = true;
                after = skip_spaces(work + i + 2U);
            } else {
                after = skip_spaces(work + i + 1U);
            }
            next_token(after, redir_target, sizeof(redir_target));
            work[i] = '\0';
            trim_trailing_spaces(work);
            break;
        }
        }
    }

    /* Multi-stage Unix pipeline (cmd1 | cmd2 | cmd3 | cmd4), ignoring quoted text */
    {
        char pq = 0;
        for (i = 0U; work[i] != '\0'; i++) {
            if (pq == 0 && (work[i] == '\'' || work[i] == '"')) {
                pq = work[i];
                continue;
            }
            if (pq != 0) {
                if (work[i] == pq) pq = 0;
                continue;
            }
            if (work[i] == '|') {
                pipe_pos = work + i;
                break;
            }
        }
    }

    if (pipe_pos) {
        char stages[4][SHELL_LINE_MAX];
        size_t nstages = 0U;
        const char *seg_start = work;
        size_t s;
        char *cur_in = NULL;
        size_t cur_in_len = 0U;

        while (*seg_start != '\0' && nstages < 4U) {
            const char *bar = seg_start;
            size_t slen;
            {
                char sq = 0;
                while (*bar != '\0') {
                    if (sq == 0 && (*bar == '\'' || *bar == '"')) {
                        sq = *bar;
                    } else if (sq != 0 && *bar == sq) {
                        sq = 0;
                    } else if (sq == 0 && *bar == '|') {
                        break;
                    }
                    bar++;
                }
            }
            slen = (size_t)(bar - seg_start);
            if (slen >= SHELL_LINE_MAX) {
                slen = SHELL_LINE_MAX - 1U;
            }
            kmemcpy(stages[nstages], seg_start, slen);
            stages[nstages][slen] = '\0';
            kstrncpy(stages[nstages], skip_spaces(stages[nstages]), SHELL_LINE_MAX);
            trim_trailing_spaces(stages[nstages]);
            if (stages[nstages][0] == '\0') {
                kputs("[error] invalid pipe syntax\n");
                return;
            }
            nstages++;
            if (*bar == '|') {
                seg_start = bar + 1U;
                if (*skip_spaces(seg_start) == '\0') {
                    kputs("[error] invalid pipe syntax\n");
                    return;
                }
            } else {
                break;
            }
        }

        for (s = 0U; s < nstages; s++) {
            bool is_last = (s + 1U == nstages);
            char *out_buf = ((s & 1U) == 0U) ? g_pipe_buf : g_pipe_buf2;
            size_t out_len = 0U;

            if (s > 0U) {
                g_stdin_buf = cur_in;
                g_stdin_len = cur_in_len;
                g_stdin_active = true;
            } else {
                g_stdin_active = false;
                g_stdin_buf = NULL;
                g_stdin_len = 0U;
            }

            if (!is_last) {
                g_pipe_quiet_exec = true;
                console_capture_begin(out_buf, sizeof(g_pipe_buf), &out_len);
                execute_single_cmd(stages[s]);
                console_capture_end();
                g_pipe_quiet_exec = false;
                cur_in = out_buf;
                cur_in_len = out_len;
            } else if (has_redir) {
                size_t rlen = 0U;
                g_pipe_quiet_exec = true;
                console_capture_begin(g_redir_buf, sizeof(g_redir_buf), &rlen);
                execute_single_cmd(stages[s]);
                console_capture_end();
                g_pipe_quiet_exec = false;
                g_stdin_active = false;
                g_stdin_buf = NULL;
                g_stdin_len = 0U;
                write_redirect_output(redir_target, redir_append, g_redir_buf, rlen);
            } else {
                g_pipe_quiet_exec = true;
                execute_single_cmd(stages[s]);
                g_pipe_quiet_exec = false;
                g_stdin_active = false;
                g_stdin_buf = NULL;
                g_stdin_len = 0U;
            }
        }
        return;
    }

    if (has_redir) {
        size_t rlen = 0U;
        console_capture_begin(g_redir_buf, sizeof(g_redir_buf), &rlen);
        execute_single_cmd(work);
        console_capture_end();
        write_redirect_output(redir_target, redir_append, g_redir_buf, rlen);
        return;
    }

    execute_single_cmd(work);
}

typedef enum {
    CHAIN_OP_NONE = 0,
    CHAIN_OP_SEQ,
    CHAIN_OP_AND,
    CHAIN_OP_OR
} chain_op_t;

static const char *find_sub_str(const char *hay, const char *needle) {
    size_t nlen = kstrlen(needle);
    char q = 0;
    if (nlen == 0U) return hay;
    while (*hay != '\0') {
        if (q == 0 && (*hay == '\'' || *hay == '"')) {
            q = *hay;
        } else if (q != 0 && *hay == q) {
            q = 0;
        } else if (q == 0 && kstrncmp(hay, needle, nlen) == 0) {
            return hay;
        }
        hay++;
    }
    return NULL;
}

static void execute_line(const char *line) {
    const char *p = skip_spaces(line);
    char segs[8][SHELL_LINE_MAX];
    chain_op_t ops[8];
    size_t nsegs = 0U;
    size_t i = 0U;
    size_t seg_start = 0U;
    size_t k;

    if (*p == '\0') {
        return;
    }
    if (p[0] == '?') {
        execute_single_cmd(p);
        return;
    }

    /* Shell control flow: if <cond>; then <body1> [; else <body2>]; fi */
    if (kstrncmp(p, "if ", 3U) == 0) {
        const char *then_pos = find_sub_str(p + 3U, "; then ");
        const char *fi_pos   = then_pos ? find_sub_str(then_pos + 7U, "; fi") : NULL;
        if (then_pos && fi_pos) {
            char cond[SHELL_LINE_MAX];
            char then_body[SHELL_LINE_MAX];
            char else_body[SHELL_LINE_MAX];
            const char *else_pos = find_sub_str(then_pos + 7U, "; else ");
            size_t clen = (size_t)(then_pos - (p + 3U));
            if (clen >= sizeof(cond)) clen = sizeof(cond) - 1U;
            kmemcpy(cond, p + 3U, clen);
            cond[clen] = '\0';
            else_body[0] = '\0';
            if (else_pos && else_pos < fi_pos) {
                size_t tlen = (size_t)(else_pos - (then_pos + 7U));
                size_t elen = (size_t)(fi_pos - (else_pos + 7U));
                if (tlen >= sizeof(then_body)) tlen = sizeof(then_body) - 1U;
                if (elen >= sizeof(else_body)) elen = sizeof(else_body) - 1U;
                kmemcpy(then_body, then_pos + 7U, tlen);
                then_body[tlen] = '\0';
                kmemcpy(else_body, else_pos + 7U, elen);
                else_body[elen] = '\0';
            } else {
                size_t tlen = (size_t)(fi_pos - (then_pos + 7U));
                if (tlen >= sizeof(then_body)) tlen = sizeof(then_body) - 1U;
                kmemcpy(then_body, then_pos + 7U, tlen);
                then_body[tlen] = '\0';
            }
            execute_line(cond);
            if (g_last_exit_code == 0) {
                execute_line(then_body);
            } else if (else_body[0] != '\0') {
                execute_line(else_body);
            }
            return;
        }
    }

    /* Shell control flow: for <var> in <items...>; do <body>; done */
    if (kstrncmp(p, "for ", 4U) == 0) {
        char var_name[ENV_KEY_MAX];
        size_t vlen = next_token(p + 4U, var_name, sizeof(var_name));
        const char *after_var = skip_spaces(p + 4U + vlen);
        if (var_name[0] != '\0' && kstrncmp(after_var, "in ", 3U) == 0) {
            const char *do_pos   = find_sub_str(after_var + 3U, "; do ");
            const char *done_pos = do_pos ? find_sub_str(do_pos + 5U, "; done") : NULL;
            if (do_pos && done_pos) {
                char raw_items[SHELL_LINE_MAX];
                char exp_items[SHELL_LINE_MAX];
                char body[SHELL_LINE_MAX];
                const char *it;
                size_t ilen = (size_t)(do_pos - (after_var + 3U));
                size_t blen = (size_t)(done_pos - (do_pos + 5U));
                if (ilen >= sizeof(raw_items)) ilen = sizeof(raw_items) - 1U;
                if (blen >= sizeof(body)) blen = sizeof(body) - 1U;
                kmemcpy(raw_items, after_var + 3U, ilen);
                raw_items[ilen] = '\0';
                kmemcpy(body, do_pos + 5U, blen);
                body[blen] = '\0';
                expand_env_vars(raw_items, exp_items, sizeof(exp_items));
                it = skip_spaces(exp_items);
                while (*it != '\0') {
                    char tok[ENV_VAL_MAX];
                    size_t tl = next_token(it, tok, sizeof(tok));
                    if (tl == 0U) break;
                    (void)env_set(var_name, tok);
                    execute_line(body);
                    it = skip_spaces(it + tl);
                }
                return;
            }
        }
    }

    ops[0] = CHAIN_OP_NONE;
    {
        char cq = 0;
        while (p[i] != '\0' && nsegs < 8U) {
            chain_op_t found = CHAIN_OP_NONE;
            size_t adv = 0U;
            if (cq == 0 && (p[i] == '\'' || p[i] == '"')) {
                cq = p[i++];
                continue;
            }
            if (cq != 0) {
                if (p[i] == cq) cq = 0;
                i++;
                continue;
            }
            if (p[i] == ';') {
            found = CHAIN_OP_SEQ;
            adv = 1U;
        } else if (p[i] == '&' && p[i + 1U] == '&') {
            found = CHAIN_OP_AND;
            adv = 2U;
        } else if (p[i] == '|' && p[i + 1U] == '|') {
            found = CHAIN_OP_OR;
            adv = 2U;
        }
        if (found != CHAIN_OP_NONE) {
            size_t slen = i - seg_start;
            if (slen >= SHELL_LINE_MAX) slen = SHELL_LINE_MAX - 1U;
            kmemcpy(segs[nsegs], p + seg_start, slen);
            segs[nsegs][slen] = '\0';
            nsegs++;
            if (nsegs < 8U) {
                ops[nsegs] = found;
            }
            i += adv;
            seg_start = i;
        } else {
            i++;
        }
        }
    }
    if (nsegs < 8U) {
        size_t slen = i - seg_start;
        if (slen >= SHELL_LINE_MAX) slen = SHELL_LINE_MAX - 1U;
        kmemcpy(segs[nsegs], p + seg_start, slen);
        segs[nsegs][slen] = '\0';
        nsegs++;
    }

    for (k = 0U; k < nsegs; k++) {
        bool run = true;
        if (k > 0U) {
            if (ops[k] == CHAIN_OP_AND && g_last_exit_code != 0) {
                run = false;
            } else if (ops[k] == CHAIN_OP_OR && g_last_exit_code == 0) {
                run = false;
            }
        }
        if (run && *skip_spaces(segs[k]) != '\0') {
            execute_pipeline_or_cmd(segs[k]);
        }
    }
}

static void shell_replace_line(char *line, size_t *len, const char *replacement) {
    while (*len > 0U) {
        (*len)--;
        kputs("\b \b");
    }
    kstrncpy(line, replacement, SHELL_LINE_MAX);
    *len = kstrlen(line);
    kputs(line);
}

static void shell_try_tab_complete(char *line, size_t *len) {
    static const char *const cmds[] = {
        "help", "bootlog", "uname", "uptime", "date", "mem", "pmm", "ps", "top",
        "spawn", "kill", "yield", "ipc", "pwd", "cd", "mkdir", "ls", "cat", "write", "cp", "mv", "rm", "echo", "grep", "wc", "sh", "env", "export", "unset", "jobs", "wait", "sysinfo", "heapdemo", "aiclient", "test", "spawndemo", "worker", "ugrep", "uwc", "uls", "ucat", "shmdemo", "usig", "ufsmgr", "ummap", "udate", "umv", "ups", "uhead", "ucp", "sleep", "if", "for",
        "disk", "ncfs", "net", "ring3", "preempt", "mkbin", "exec",
        "ai", "history", "selftest", "reboot", "halt"
    };
    size_t i;
    size_t matches = 0U;
    size_t last_idx = 0U;
    if (*len == 0U) {
        return;
    }
    line[*len] = '\0';
    for (i = 0U; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        if (kstrncmp(cmds[i], line, *len) == 0) {
            matches++;
            last_idx = i;
        }
    }
    if (matches == 1U) {
        shell_replace_line(line, len, cmds[last_idx]);
    }
}

void shell_exec_capture(const char *cmd_line, char *out_buf, size_t out_cap, size_t *out_len) {
    size_t captured = 0U;
    if (!cmd_line || !out_buf || out_cap == 0U) {
        if (out_len) {
            *out_len = 0U;
        }
        return;
    }
    out_buf[0] = '\0';
    console_capture_begin(out_buf, out_cap, &captured);
    execute_line(cmd_line);
    console_capture_end();
    if (captured < out_cap) {
        out_buf[captured] = '\0';
    } else {
        out_buf[out_cap - 1U] = '\0';
    }
    if (out_len) {
        *out_len = captured;
    }
}

void shell_run(void) {
    char line[SHELL_LINE_MAX];
    size_t len;

    env_init_defaults();
    kmemset(g_jobs, 0, sizeof(g_jobs));
    if (ncfs_is_mounted() && !system_disk_readonly()) {
        char rc_buf[RAMFS_MAX_CONTENT];
        size_t rc_len = 0U;
        if (vfs_read("/mnt/ncfs/rc.sh", rc_buf, sizeof(rc_buf), &rc_len) && rc_len > 0U) {
            kputs("[rc] running /mnt/ncfs/rc.sh...\n");
            run_script_buffer("/mnt/ncfs/rc.sh", rc_buf, rc_len);
        }
    }

    for (;;) {
        size_t hist_cursor = g_hist_count;
        kansi(ANSI_BOLD ANSI_CYAN);
        kputs("nc-os:");
        kputs(g_cwd);
        kputs("> ");
        kansi(ANSI_RESET);
        len = 0U;
        for (;;) {
            char c = kgetc_blocking();
            if (c == 0x03) {
                kputs("^C\n");
                len = 0U;
                line[0] = '\0';
                break;
            }
            if (c == '\r' || c == '\n') {
                kputc('\n');
                line[len] = '\0';
                break;
            }
            if (c == 0x1B) {
                /* Handle ANSI Up/Down arrow keys: ESC [ A / ESC [ B */
                char c1 = kgetc_blocking();
                if (c1 == '[') {
                    char c2 = kgetc_blocking();
                    if (c2 == 'A' && g_hist_count > 0U) {
                        if (hist_cursor > 0U) {
                            hist_cursor--;
                        }
                        shell_replace_line(line, &len, g_hist[hist_cursor]);
                    } else if (c2 == 'B' && g_hist_count > 0U) {
                        if (hist_cursor + 1U < g_hist_count) {
                            hist_cursor++;
                            shell_replace_line(line, &len, g_hist[hist_cursor]);
                        } else {
                            hist_cursor = g_hist_count;
                            shell_replace_line(line, &len, "");
                        }
                    }
                }
                continue;
            }
            if (c == '\t') {
                shell_try_tab_complete(line, &len);
                continue;
            }
            if (c == '\b' || c == 0x7F) {
                if (len > 0U) {
                    len--;
                    kputs("\b \b");
                }
                continue;
            }
            if ((unsigned char)c >= 0x20U && (unsigned char)c < 0x7FU && len + 1U < SHELL_LINE_MAX) {
                line[len++] = c;
                kputc(c);
            }
        }
        {
            const char *trimmed = skip_spaces(line);
            if (trimmed[0] == '\0') {
                continue;
            }
            if (kstrcmp(trimmed, "!!") == 0) {
                if (g_hist_count == 0U) {
                    kputs("[error] history empty\n");
                    continue;
                }
                kstrncpy(line, g_hist[g_hist_count - 1U], SHELL_LINE_MAX);
                kputs("[replay] ");
                kputs(line);
                kputs("\n");
                execute_line(line);
                continue;
            }
            if (trimmed[0] == '!' && trimmed[1] != '\0') {
                uint64_t idx = 0U;
                if (!kparse_u64(trimmed + 1U, &idx) || idx == 0U || idx > (uint64_t)g_hist_count) {
                    kputs("[error] history entry not found\n");
                    continue;
                }
                kstrncpy(line, g_hist[idx - 1U], SHELL_LINE_MAX);
                kputs("[replay] ");
                kputs(line);
                kputs("\n");
                execute_line(line);
                continue;
            }
            hist_push(trimmed);
            execute_line(trimmed);
        }
    }
}
