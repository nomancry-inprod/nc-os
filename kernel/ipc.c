#include "ncos.h"

typedef struct {
    bool      used;
    ipc_msg_t msg;
} ipc_slot_t;

static ipc_slot_t  g_ipc_slots[IPC_QUEUE_CAP];
static ipc_stats_t g_ipc_stats;

void ipc_init(void) {
    kmemset(g_ipc_slots, 0, sizeof(g_ipc_slots));
    kmemset(&g_ipc_stats, 0, sizeof(g_ipc_stats));
}

bool ipc_send(uint32_t src_pid, uint32_t dst_pid, uint32_t tag, const char *payload) {
    size_t i;
    if (!payload || payload[0] == '\0') {
        g_ipc_stats.dropped_total++;
        return false;
    }
    for (i = 0; i < IPC_QUEUE_CAP; i++) {
        if (!g_ipc_slots[i].used) {
            g_ipc_slots[i].used        = true;
            g_ipc_slots[i].msg.src_pid = src_pid;
            g_ipc_slots[i].msg.dst_pid = dst_pid;
            g_ipc_slots[i].msg.tag     = tag;
            kstrncpy(g_ipc_slots[i].msg.payload, payload, IPC_MSG_MAX);
            g_ipc_stats.queued++;
            g_ipc_stats.sent_total++;
            return true;
        }
    }
    g_ipc_stats.dropped_total++;
    return false;
}

bool ipc_recv(uint32_t dst_pid, ipc_msg_t *out) {
    size_t i;
    if (!out) {
        return false;
    }
    for (i = 0; i < IPC_QUEUE_CAP; i++) {
        if (g_ipc_slots[i].used && g_ipc_slots[i].msg.dst_pid == dst_pid) {
            *out = g_ipc_slots[i].msg;
            g_ipc_slots[i].used = false;
            if (g_ipc_stats.queued > 0U) {
                g_ipc_stats.queued--;
            }
            g_ipc_stats.recv_total++;
            return true;
        }
    }
    return false;
}

void ipc_get_stats(ipc_stats_t *out) {
    if (out) {
        *out = g_ipc_stats;
    }
}
