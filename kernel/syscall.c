#include "ncos.h"
#include "ncos_cap.h"

#ifndef NCOS_HOST_TEST

#define SYS_EFAULT ((uint64_t)(int64_t)-14)

static bool check_user_cstr(const vmm_space_t *sp, uint64_t addr, bool is_user, size_t max_len) {
    if (addr == 0U) {
        return false;
    }
    if (!is_user) {
        return true;
    }
    if (!vmm_is_user_range_space(sp, addr, 1U, false)) {
        return false;
    }
    {
        const char *s = (const char *)(uintptr_t)addr;
        size_t i;
        for (i = 0U; i < max_len; i++) {
            if (!vmm_is_user_range_space(sp, addr + i, 1U, false)) {
                return false;
            }
            if (s[i] == '\0') {
                return true;
            }
        }
    }
    return false;
}


#define PROC_MAX_SPAWN 4U

typedef struct {
    bool     in_use;
    uint32_t pid;
    uint8_t  elf_buf[4096];
    size_t   elf_len;
    int      argc;
    char     argv0[RAMFS_MAX_PATH];
    char     argv1[48];
} proc_spawn_ctx_t;

static proc_spawn_ctx_t g_spawn_pool[PROC_MAX_SPAWN];

static void proc_ring3_trampoline(void *arg) {
    proc_spawn_ctx_t *ctx = (proc_spawn_ctx_t *)arg;
    void *pages[VMM_MAX_BASE_PAGES];
    vmm_space_t uspace;
    uint64_t entry = 0U;
    uint64_t user_rsp = (VMM_USER_VADDR + 16384ULL - 16ULL) & ~(uint64_t)0xFULL;
    uint64_t argv_vaddr = 0U;
    const char *argv_ptrs[2];
    int64_t rc;
    size_t i;

    for (i = 0U; i < VMM_MAX_BASE_PAGES; i++) {
        pages[i] = pmm_alloc_page();
    }
    if (!elf64_load_into_pages(ctx->elf_buf, ctx->elf_len, pages, VMM_MAX_BASE_PAGES, &entry) ||
        !vmm_create_user_space_pages(pages, VMM_MAX_BASE_PAGES, true, &uspace)) {
        for (i = 0U; i < VMM_MAX_BASE_PAGES; i++) {
            if (pages[i]) {
                (void)pmm_free_page(pages[i]);
            }
        }
        sched_set_current_exit_code(-1);
        ctx->in_use = false;
        return;
    }

    argv_ptrs[0] = ctx->argv0;
    argv_ptrs[1] = ctx->argv1;
    (void)elf64_setup_user_argv((uint8_t *)pages[3], VMM_USER_VADDR + 0x3000ULL,
                                ctx->argc, argv_ptrs, &user_rsp, &argv_vaddr);
    sched_set_current_vmm(&uspace);
    rc = usermode_enter_args(entry, user_rsp, sched_current_umode_rsp_slot(),
                             (uint64_t)ctx->argc, argv_vaddr);
    sched_set_current_vmm(NULL);
    cap_reset_all();
    fd_cleanup_pid(sched_current_pid());
    vmm_destroy_user_space(&uspace);
    sched_set_current_exit_code(rc);
    ctx->in_use = false;
}

static int64_t proc_spawn_elf(const char *path, const char *arg1) {
    int slot = -1;
    size_t i;
    size_t elen = 0U;
    bool loaded = false;
    int pid;
    const char *base = path;
    char tname[SCHED_NAME_MAX];

    for (i = 0U; i < PROC_MAX_SPAWN; i++) {
        if (!g_spawn_pool[i].in_use ||
            (g_spawn_pool[i].pid != 0U && !sched_is_alive(g_spawn_pool[i].pid))) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        return -1;
    }

    kmemset(&g_spawn_pool[slot], 0, sizeof(proc_spawn_ctx_t));
    if (kstrncmp(path, "/mnt/ncfs/", 10U) == 0 && ncfs_is_mounted()) {
        loaded = ncfs_read(path + 10U, g_spawn_pool[slot].elf_buf, sizeof(g_spawn_pool[slot].elf_buf), &elen);
    } else if (ramfs_read(path, (char *)g_spawn_pool[slot].elf_buf, sizeof(g_spawn_pool[slot].elf_buf), &elen)) {
        loaded = true;
    } else if (ncfs_is_mounted() &&
               ncfs_read(path, g_spawn_pool[slot].elf_buf, sizeof(g_spawn_pool[slot].elf_buf), &elen)) {
        loaded = true;
    }

    if (!loaded || elen < 64U ||
        g_spawn_pool[slot].elf_buf[0] != 0x7FU ||
        g_spawn_pool[slot].elf_buf[1] != 'E' ||
        g_spawn_pool[slot].elf_buf[2] != 'L' ||
        g_spawn_pool[slot].elf_buf[3] != 'F') {
        return -1;
    }

    g_spawn_pool[slot].elf_len = elen;
    kstrncpy(g_spawn_pool[slot].argv0, path, sizeof(g_spawn_pool[slot].argv0));
    if (arg1 && arg1[0] != '\0') {
        kstrncpy(g_spawn_pool[slot].argv1, arg1, sizeof(g_spawn_pool[slot].argv1));
        g_spawn_pool[slot].argc = 2;
    } else {
        g_spawn_pool[slot].argc = 1;
    }

    for (i = 0U; path[i] != '\0'; i++) {
        if (path[i] == '/') {
            base = path + i + 1U;
        }
    }
    kstrncpy(tname, (*base != '\0') ? base : "r3_child", sizeof(tname));

    g_spawn_pool[slot].in_use = true;
    pid = sched_spawn(tname, proc_ring3_trampoline, &g_spawn_pool[slot], 5U);
    if (pid < 0) {
        g_spawn_pool[slot].in_use = false;
        return -1;
    }
    g_spawn_pool[slot].pid = (uint32_t)pid;
    return (int64_t)pid;
}

uint64_t syscall_dispatch(uint64_t num, uint64_t arg0, uint64_t arg1, uint64_t arg2) {
    vmm_space_t *cur_vmm = sched_current_vmm();
    bool is_user = (cur_vmm != NULL) || (vmm_read_cr3() != vmm_kernel_cr3());

    switch (num) {
        case SYS_UPTIME:
            return pit_uptime_ms();
        case SYS_GETPID:
            return (uint64_t)sched_current_pid();
        case SYS_ACTIVE_TASKS:
            return (uint64_t)sched_active_count();
        case SYS_AI_REMEMBER:
            if (is_user && !cap_check(NCOS_CAP_AI)) {
                return (uint64_t)(int64_t)-1;
            }
            if (!check_user_cstr(cur_vmm, arg0, is_user, AI_MEM_TEXT_MAX)) {
                return is_user ? SYS_EFAULT : 0U;
            }
            return ai_mem_remember((const char *)(uintptr_t)arg0) ? 1U : 0U;
        case SYS_PRINT:
            if (!check_user_cstr(cur_vmm, arg0, is_user, 256U)) {
                return is_user ? SYS_EFAULT : 0U;
            }
            kputs((const char *)(uintptr_t)arg0);
            return 1U;
        case SYS_EXIT:
            usermode_exit_to_kernel((int64_t)arg0, sched_current_umode_rsp());
            return 0U;
        case SYS_OPEN:
            if (!check_user_cstr(cur_vmm, arg0, is_user, RAMFS_MAX_PATH)) {
                return SYS_EFAULT;
            }
            return (uint64_t)fd_open((const char *)(uintptr_t)arg0, (uint32_t)arg1);
        case SYS_READ:
            if (is_user && !vmm_is_user_range_space(cur_vmm, arg1, (size_t)arg2, true)) {
                return SYS_EFAULT;
            }
            return (uint64_t)fd_read((int)arg0, (void *)(uintptr_t)arg1, (size_t)arg2);
        case SYS_WRITE:
            if (is_user && !vmm_is_user_range_space(cur_vmm, arg1, (size_t)arg2, false)) {
                return SYS_EFAULT;
            }
            return (uint64_t)fd_write((int)arg0, (const void *)(uintptr_t)arg1, (size_t)arg2);
        case SYS_CLOSE:
            return (uint64_t)fd_close((int)arg0);
        case SYS_BRK:
            return vmm_brk(cur_vmm, arg0);
        case SYS_PIPE:
            if (is_user && !vmm_is_user_range_space(cur_vmm, arg0, sizeof(int32_t) * 2U, true)) {
                return SYS_EFAULT;
            }
            return (uint64_t)fd_pipe((int32_t *)(uintptr_t)arg0);
        case SYS_SLEEP: {
            uint64_t ms = arg0;
            if (ms > 5000U) {
                ms = 5000U;
            }
            sched_sleep_ms(ms);
            return 0U;
        }
        case SYS_WAIT: {
            int64_t code = 0;
            if (!sched_wait_pid_code((uint32_t)arg0, 5000U, &code)) {
                return (uint64_t)(int64_t)-1;
            }
            return (uint64_t)code;
        }
        case SYS_IPC_SEND:
            if (!check_user_cstr(cur_vmm, arg2, is_user, IPC_MSG_MAX)) {
                return SYS_EFAULT;
            }
            return ipc_send(sched_current_pid(), (uint32_t)arg0, (uint32_t)arg1,
                            (const char *)(uintptr_t)arg2) ? 1U : 0U;
        case SYS_IPC_RECV: {
            ipc_msg_t m;
            size_t cap = (size_t)arg1;
            if (cap == 0U || (is_user && !vmm_is_user_range_space(cur_vmm, arg0, cap, true))) {
                return SYS_EFAULT;
            }
            if (!ipc_recv(sched_current_pid(), &m)) {
                return (uint64_t)(int64_t)-1;
            }
            kstrncpy((char *)(uintptr_t)arg0, m.payload, cap);
            return (uint64_t)kstrlen((const char *)(uintptr_t)arg0);
        }
        case SYS_AI_ASK: {
            ai_infer_result_t res;
            size_t cap = (size_t)arg2;
            if (is_user && !cap_check(NCOS_CAP_AI)) {
                return (uint64_t)(int64_t)-1;
            }
            if (!check_user_cstr(cur_vmm, arg0, is_user, 128U) ||
                cap == 0U || (is_user && !vmm_is_user_range_space(cur_vmm, arg1, cap, true))) {
                return SYS_EFAULT;
            }
            if (!ai_classify((const char *)(uintptr_t)arg0, &res)) {
                return (uint64_t)(int64_t)-1;
            }
            kstrncpy((char *)(uintptr_t)arg1, ai_intent_name(res.intent), cap);
            return (uint64_t)(res.confidence_pct >= 0 ? res.confidence_pct : 0);
        }
        case SYS_AI_RECALL: {
            ai_mem_hit_t hit;
            size_t cap = (size_t)arg2;
            if (is_user && !cap_check(NCOS_CAP_AI)) {
                return (uint64_t)(int64_t)-1;
            }
            if (!check_user_cstr(cur_vmm, arg0, is_user, 128U) ||
                cap == 0U || (is_user && !vmm_is_user_range_space(cur_vmm, arg1, cap, true))) {
                return SYS_EFAULT;
            }
            if (!ai_mem_recall((const char *)(uintptr_t)arg0, &hit)) {
                ((char *)(uintptr_t)arg1)[0] = '\0';
                return 0U;
            }
            kstrncpy((char *)(uintptr_t)arg1, hit.text, cap);
            return (uint64_t)(hit.score_q16 > 0 ? hit.score_q16 : 1);
        }
        case SYS_SPAWN: {
            char kpath[RAMFS_MAX_PATH];
            char karg1[48];
            if (is_user && !cap_check(NCOS_CAP_SPAWN)) {
                return (uint64_t)(int64_t)-1;
            }
            if (!check_user_cstr(cur_vmm, arg0, is_user, RAMFS_MAX_PATH)) {
                return SYS_EFAULT;
            }
            kstrncpy(kpath, (const char *)(uintptr_t)arg0, sizeof(kpath));
            karg1[0] = '\0';
            if (arg1 != 0U) {
                if (!check_user_cstr(cur_vmm, arg1, is_user, sizeof(karg1))) {
                    return SYS_EFAULT;
                }
                kstrncpy(karg1, (const char *)(uintptr_t)arg1, sizeof(karg1));
            }
            return (uint64_t)proc_spawn_elf(kpath, (arg1 != 0U) ? karg1 : NULL);
        }
        case SYS_KILL:
            return sched_kill((uint32_t)arg0) ? 1U : 0U;
        case SYS_DUP2:
            return (uint64_t)fd_dup2((int)arg0, (int)arg1);
        case SYS_STAT: {
            char kpath[RAMFS_MAX_PATH];
            ramfs_stat_t st;
            uint64_t fsz = 0U;
            if (!check_user_cstr(cur_vmm, arg0, is_user, RAMFS_MAX_PATH)) {
                return SYS_EFAULT;
            }
            if (arg1 != 0U && is_user && !vmm_is_user_range_space(cur_vmm, arg1, sizeof(uint64_t), true)) {
                return SYS_EFAULT;
            }
            kstrncpy(kpath, (const char *)(uintptr_t)arg0, sizeof(kpath));
            if (kstrncmp(kpath, "/mnt/ncfs/", 10U) == 0 && ncfs_is_mounted()) {
                ncfs_stat_t nitems[NCFS_MAX_FILES];
                size_t nn = ncfs_list(nitems, NCFS_MAX_FILES);
                size_t i;
                for (i = 0U; i < nn; i++) {
                    if (kstrcmp(nitems[i].name, kpath + 10U) == 0) {
                        fsz = (uint64_t)nitems[i].size;
                        if (arg1 != 0U) {
                            *(uint64_t *)(uintptr_t)arg1 = fsz;
                        }
                        return 1U;
                    }
                }
                return 0U;
            }
            if (ramfs_is_dir(kpath)) {
                if (arg1 != 0U) {
                    *(uint64_t *)(uintptr_t)arg1 = 0U;
                }
                return 2U;
            }
            if (ramfs_stat(kpath, &st)) {
                if (arg1 != 0U) {
                    *(uint64_t *)(uintptr_t)arg1 = (uint64_t)st.size;
                }
                return st.is_dir ? 2U : 1U;
            }
            return 0U;
        }
        case SYS_LISTDIR: {
            char kdir[RAMFS_MAX_PATH];
            char *ubuf = (char *)(uintptr_t)arg1;
            size_t cap = (size_t)arg2;
            size_t pos = 0U;
            if (!check_user_cstr(cur_vmm, arg0, is_user, RAMFS_MAX_PATH) ||
                cap < 2U || (is_user && !vmm_is_user_range_space(cur_vmm, arg1, cap, true))) {
                return SYS_EFAULT;
            }
            kstrncpy(kdir, (const char *)(uintptr_t)arg0, sizeof(kdir));
            if (kstrcmp(kdir, "/mnt/ncfs") == 0) {
                ncfs_stat_t nitems[NCFS_MAX_FILES];
                size_t nn = ncfs_is_mounted() ? ncfs_list(nitems, NCFS_MAX_FILES) : 0U;
                size_t i;
                for (i = 0U; i < nn; i++) {
                    size_t nl = kstrlen(nitems[i].name);
                    if (pos + nl + 2U < cap) {
                        kmemcpy(ubuf + pos, nitems[i].name, nl);
                        pos += nl;
                        ubuf[pos++] = '\n';
                    }
                }
                ubuf[pos] = '\0';
                return (uint64_t)pos;
            }
            if (!ramfs_is_dir(kdir)) {
                return (uint64_t)(int64_t)-1;
            }
            {
                ramfs_stat_t items[RAMFS_MAX_FILES];
                size_t n = ramfs_list(items, RAMFS_MAX_FILES);
                size_t dlen = kstrlen(kdir);
                size_t i;
                for (i = 0U; i < n; i++) {
                    const char *p = items[i].path;
                    const char *child = NULL;
                    if (kstrcmp(kdir, "/") == 0) {
                        if (p[0] == '/' && p[1] != '\0') {
                            child = p + 1U;
                        }
                    } else if (kstrncmp(p, kdir, dlen) == 0 && p[dlen] == '/' && p[dlen + 1U] != '\0') {
                        child = p + dlen + 1U;
                    }
                    if (child) {
                        size_t j = 0U;
                        bool direct = true;
                        while (child[j] != '\0') {
                            if (child[j] == '/') {
                                direct = false;
                                break;
                            }
                            j++;
                        }
                        if (direct && pos + j + 2U < cap) {
                            kmemcpy(ubuf + pos, child, j);
                            pos += j;
                            ubuf[pos++] = '\n';
                        }
                    }
                }
            }
            ubuf[pos] = '\0';
            return (uint64_t)pos;
        }
        case SYS_SHM_MAP:
            if (is_user && !cap_check(NCOS_CAP_SHM)) {
                return 0U;
            }
            return vmm_shm_map(cur_vmm, (uint32_t)arg0);
        case SYS_SHM_UNMAP:
            vmm_shm_unmap(cur_vmm);
            return 0U;
        case SYS_SIGSEND:
            return sched_send_signal((uint32_t)arg0, (uint32_t)arg1) ? 1U : 0U;
        case SYS_SIGPOLL:
            return (uint64_t)sched_poll_signals();
        case SYS_CHDIR: {
            char kpath[RAMFS_MAX_PATH];
            if (!check_user_cstr(cur_vmm, arg0, is_user, RAMFS_MAX_PATH)) {
                return SYS_EFAULT;
            }
            kstrncpy(kpath, (const char *)(uintptr_t)arg0, sizeof(kpath));
            return sched_set_cwd(kpath) ? 0U : (uint64_t)(int64_t)-1;
        }
        case SYS_GETCWD: {
            const char *cwd = sched_get_cwd();
            size_t cap = (size_t)arg1;
            size_t len;
            if (cap < 2U || (is_user && !vmm_is_user_range_space(cur_vmm, arg0, cap, true))) {
                return SYS_EFAULT;
            }
            kstrncpy((char *)(uintptr_t)arg0, cwd, cap);
            len = kstrlen((const char *)(uintptr_t)arg0);
            return (uint64_t)len;
        }
        case SYS_MKDIR: {
            char kpath[RAMFS_MAX_PATH];
            if (!check_user_cstr(cur_vmm, arg0, is_user, RAMFS_MAX_PATH)) {
                return SYS_EFAULT;
            }
            kstrncpy(kpath, (const char *)(uintptr_t)arg0, sizeof(kpath));
            return ramfs_mkdir(kpath) ? 0U : (uint64_t)(int64_t)-1;
        }
        case SYS_UNLINK: {
            char kpath[RAMFS_MAX_PATH];
            if (!check_user_cstr(cur_vmm, arg0, is_user, RAMFS_MAX_PATH)) {
                return SYS_EFAULT;
            }
            kstrncpy(kpath, (const char *)(uintptr_t)arg0, sizeof(kpath));
            if (kstrncmp(kpath, "/mnt/ncfs/", 10U) == 0 && ncfs_is_mounted()) {
                return ncfs_delete(kpath + 10U) ? 0U : (uint64_t)(int64_t)-1;
            }
            return ramfs_delete(kpath) ? 0U : (uint64_t)(int64_t)-1;
        }
        case SYS_MMAP:
            return vmm_mmap(cur_vmm, (size_t)arg0);
        case SYS_MUNMAP:
            return vmm_munmap(cur_vmm, arg0, (size_t)arg1) ? 0U : (uint64_t)(int64_t)-1;
        case SYS_TIME: {
            rtc_time_t rt;
            ncos_time_t *ut = (ncos_time_t *)(uintptr_t)arg0;
            if (arg0 == 0U || (is_user && !vmm_is_user_range_space(cur_vmm, arg0, sizeof(ncos_time_t), true))) {
                return SYS_EFAULT;
            }
            rtc_read(&rt);
            ut->year      = rt.year;
            ut->month     = rt.month;
            ut->day       = rt.day;
            ut->hour      = rt.hour;
            ut->minute    = rt.minute;
            ut->second    = rt.second;
            ut->reserved  = 0U;
            ut->uptime_ms = pit_uptime_ms();
            return 0U;
        }
        case SYS_RENAME: {
            char ksrc[RAMFS_MAX_PATH];
            char kdst[RAMFS_MAX_PATH];
            static char rbuf[RAMFS_MAX_CONTENT];
            size_t rlen = 0U;
            bool src_ncfs;
            bool dst_ncfs;
            if (!check_user_cstr(cur_vmm, arg0, is_user, RAMFS_MAX_PATH) ||
                !check_user_cstr(cur_vmm, arg1, is_user, RAMFS_MAX_PATH)) {
                return SYS_EFAULT;
            }
            kstrncpy(ksrc, (const char *)(uintptr_t)arg0, sizeof(ksrc));
            kstrncpy(kdst, (const char *)(uintptr_t)arg1, sizeof(kdst));
            if (kstrcmp(ksrc, kdst) == 0) {
                return 0U;
            }
            src_ncfs = (kstrncmp(ksrc, "/mnt/ncfs/", 10U) == 0);
            dst_ncfs = (kstrncmp(kdst, "/mnt/ncfs/", 10U) == 0);
            if (src_ncfs) {
                if (!ncfs_is_mounted() || !ncfs_read(ksrc + 10U, (uint8_t *)rbuf, sizeof(rbuf), &rlen)) {
                    return (uint64_t)(int64_t)-1;
                }
            } else {
                ramfs_stat_t st;
                if (!ramfs_stat(ksrc, &st) || st.readonly || st.is_dir ||
                    !ramfs_read(ksrc, rbuf, sizeof(rbuf), &rlen)) {
                    return (uint64_t)(int64_t)-1;
                }
            }
            if (dst_ncfs) {
                if (!ncfs_is_mounted() || !ncfs_write(kdst + 10U, (const uint8_t *)rbuf, rlen)) {
                    return (uint64_t)(int64_t)-1;
                }
            } else {
                if (!ramfs_write(kdst, rbuf, rlen, false)) {
                    return (uint64_t)(int64_t)-1;
                }
            }
            if (src_ncfs) {
                (void)ncfs_delete(ksrc + 10U);
            } else {
                (void)ramfs_delete(ksrc);
            }
            return 0U;
        }
        case SYS_GETPPID:
            return (uint64_t)sched_current_ppid();
        case SYS_MEM_STATS: {
            ncos_mem_stats_t *out = (ncos_mem_stats_t *)(uintptr_t)arg0;
            pmm_stats_t pages;
            kheap_stats_t heap;
            if (!out || (is_user && !vmm_is_user_range_space(cur_vmm, arg0, sizeof(*out), true))) {
                return SYS_EFAULT;
            }
            pmm_get_stats(&pages);
            kheap_get_stats(&heap);
            out->ram_used = pages.used_pages * PMM_PAGE_SIZE;
            out->ram_total = pages.total_pages * PMM_PAGE_SIZE;
            out->heap_used = heap.used_bytes;
            out->heap_total = heap.total_bytes;
            return 0U;
        }
        case SYS_PS: {
            size_t max_items = (size_t)arg1;
            task_info_t klist[SCHED_MAX_TASKS];
            ncos_proc_info_t *ulist = (ncos_proc_info_t *)(uintptr_t)arg0;
            size_t n;
            size_t i;
            if (arg0 == 0U || max_items == 0U) {
                return SYS_EFAULT;
            }
            if (max_items > SCHED_MAX_TASKS) {
                max_items = SCHED_MAX_TASKS;
            }
            if (is_user && !vmm_is_user_range_space(cur_vmm, arg0, max_items * sizeof(ncos_proc_info_t), true)) {
                return SYS_EFAULT;
            }
            n = sched_list(klist, max_items);
            for (i = 0U; i < n; i++) {
                ulist[i].pid      = klist[i].pid;
                ulist[i].ppid     = klist[i].ppid;
                ulist[i].state    = (uint32_t)klist[i].state;
                ulist[i].priority = klist[i].priority;
                ulist[i].switches = klist[i].switches;
                kstrncpy(ulist[i].name, klist[i].name, sizeof(ulist[i].name));
            }
            return (uint64_t)n;
        }
        default:
            return UINT64_MAX;
    }
}

uint64_t sys_call1(uint64_t num, uint64_t arg0) {
    uint64_t ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(num), "D"(arg0)
        : "memory"
    );
    return ret;
}

#endif /* NCOS_HOST_TEST */
