#include "ncos.h"

#define SHELL_LINE_MAX 256U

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

static void cmd_help(void) {
    kputs("NC-OS v" NCOS_VERSION " (" NCOS_ARCH ") Commands:\n");
    kputs("  help                       - Show this help\n");
    kputs("  uname                      - Kernel version & architecture\n");
    kputs("  uptime                     - PIT ticks & uptime in ms\n");
    kputs("  mem                        - Kernel heap stats & canary verification\n");
    kputs("  ps                         - List kernel & AI agent tasks\n");
    kputs("  spawn <name>               - Spawn a background AI agent task\n");
    kputs("  kill <pid>                 - Terminate a task by PID\n");
    kputs("  yield                      - Trigger cooperative context switch\n");
    kputs("  ls                         - List files in RamFS\n");
    kputs("  cat <path>                 - Read a file from RamFS\n");
    kputs("  write <path> <text>        - Write/create a file in RamFS\n");
    kputs("  rm <path>                  - Delete a writable file from RamFS\n");
    kputs("  ai ask <query>             - Run Q16.16 neural intent classifier + kernel action\n");
    kputs("  ai train <intent> <phrase> - Live online training of the kernel neural core\n");
    kputs("  ai reflex                  - Show deterministic EWMA reflex telemetry\n");
    kputs("  selftest                   - Run in-kernel positive & negative self-tests\n");
    kputs("  reboot | halt              - Reboot or cleanly halt QEMU\n");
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

static void cmd_ps(void) {
    task_info_t list[SCHED_MAX_TASKS];
    size_t n = sched_list(list, SCHED_MAX_TASKS);
    size_t i;
    kputs("PID  STATE    PRIO  SWITCHES  NAME\n");
    for (i = 0; i < n; i++) {
        kprint_u64(list[i].pid);
        kputs("    ");
        if (list[i].state == TASK_RUNNING) {
            kputs("RUNNING  ");
        } else if (list[i].state == TASK_READY) {
            kputs("READY    ");
        } else if (list[i].state == TASK_ZOMBIE) {
            kputs("ZOMBIE   ");
        } else {
            kputs("UNUSED   ");
        }
        kprint_u64(list[i].priority);
        kputs("     ");
        kprint_u64(list[i].switches);
        kputs("         ");
        kputs(list[i].name);
        kputs("\n");
    }
}

static void cmd_ls(void) {
    ramfs_stat_t items[RAMFS_MAX_FILES];
    size_t n = ramfs_list(items, RAMFS_MAX_FILES);
    size_t i;
    for (i = 0; i < n; i++) {
        kputs(items[i].readonly ? "[RO] " : "[RW] ");
        kputs(items[i].path);
        kputs(" (");
        kprint_u64(items[i].size);
        kputs(" bytes)\n");
    }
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
            cmd_ls();
            break;
        case INTENT_SCHED_INFO:
            cmd_ps();
            break;
        case INTENT_AI_EXPLAIN:
            kputs("[ai-action] NC-MLP-Q16 runs 64->16(ReLU)->6 in pure Q16.16 integer math (no FPU/SSE) with live backprop via 'ai train'.\n");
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

static void execute_line(const char *line) {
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
    } else if (kstrcmp(cmd, "uname") == 0) {
        kputs("NC-OS " NCOS_VERSION " " NCOS_ARCH " bare-metal strict-c99\n");
    } else if (kstrcmp(cmd, "uptime") == 0) {
        kputs("[uptime] ticks=");
        kprint_u64(pit_ticks());
        kputs(" uptime_ms=");
        kprint_u64(pit_uptime_ms());
        kputs("\n");
    } else if (kstrcmp(cmd, "mem") == 0) {
        cmd_mem();
    } else if (kstrcmp(cmd, "ps") == 0) {
        cmd_ps();
    } else if (kstrcmp(cmd, "yield") == 0) {
        sched_yield();
        kputs("[sched] context switch completed\n");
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
    } else if (kstrcmp(cmd, "ls") == 0) {
        cmd_ls();
    } else if (kstrcmp(cmd, "cat") == 0) {
        char path[RAMFS_MAX_PATH];
        char buf[RAMFS_MAX_CONTENT];
        size_t len = 0;
        next_token(p, path, sizeof(path));
        if (!ramfs_read(path, buf, sizeof(buf), &len)) {
            kputs("[error] file not found or invalid path: ");
            kputs(path);
            kputs("\n");
        } else {
            kputs(buf);
            if (len == 0 || buf[len - 1U] != '\n') {
                kputs("\n");
            }
        }
    } else if (kstrcmp(cmd, "write") == 0) {
        char path[RAMFS_MAX_PATH];
        size_t plen = next_token(p, path, sizeof(path));
        const char *content = skip_spaces(p + plen);
        if (path[0] == '\0' || *content == '\0') {
            kputs("[error] usage: write <path> <text>\n");
            return;
        }
        if (!ramfs_write(path, content, kstrlen(content), false)) {
            kputs("[error] failed to write file (invalid path, readonly, or full)\n");
        } else {
            kputs("[ramfs] wrote ");
            kprint_u64(kstrlen(content));
            kputs(" bytes to ");
            kputs(path);
            kputs("\n");
        }
    } else if (kstrcmp(cmd, "rm") == 0) {
        char path[RAMFS_MAX_PATH];
        next_token(p, path, sizeof(path));
        if (!ramfs_delete(path)) {
            kputs("[error] cannot delete file (readonly or not found): ");
            kputs(path);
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
        } else {
            kputs("[error] usage: ai <ask|train|reflex> ...\n");
        }
    } else if (kstrcmp(cmd, "selftest") == 0) {
        bool ok = kernel_run_selftest();
        kputs(ok ? "[selftest] ALL PASSED\n" : "[selftest] FAILED\n");
    } else if (kstrcmp(cmd, "reboot") == 0) {
        arch_reboot();
    } else if (kstrcmp(cmd, "halt") == 0) {
        arch_shutdown_qemu(0U);
    } else {
        kputs("[error] unknown command: ");
        kputs(cmd);
        kputs(" (type 'help')\n");
    }
}

void shell_run(void) {
    char line[SHELL_LINE_MAX];
    size_t len;

    for (;;) {
        kputs("nc-os> ");
        len = 0;
        for (;;) {
            char c = kgetc_blocking();
            if (c == '\r' || c == '\n') {
                kputc('\n');
                line[len] = '\0';
                break;
            }
            if (c == '\b' || c == 0x7F) {
                if (len > 0) {
                    len--;
                    kputs("\b \b");
                }
                continue;
            }
            if ((unsigned char)c >= 0x20U && (unsigned char)c < 0x7FU) {
                if (len + 1U < SHELL_LINE_MAX) {
                    line[len++] = c;
                    kputc(c);
                }
            }
        }
        execute_line(line);
    }
}
