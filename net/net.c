#include "ncos.h"

/*
 * NC-OS Bare-Metal Ethernet + ARP + IPv4 + ICMP + UDP + AI-RPC Stack
 * Guest IP: 10.0.2.15, QEMU SLIRP Gateway IP: 10.0.2.2, AI-RPC Port: UDP 9000
 */

static uint16_t be16(uint16_t v) {
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

uint16_t net_checksum16(const uint8_t *data, size_t len) {
    uint32_t sum = 0U;
    size_t i = 0U;
    while (i + 1U < len) {
        uint16_t word = (uint16_t)(((uint16_t)data[i] << 8) | data[i + 1U]);
        sum += word;
        i += 2U;
    }
    if (i < len) {
        sum += (uint32_t)((uint16_t)data[i] << 8);
    }
    while ((sum >> 16) != 0U) {
        sum = (sum & 0xFFFFU) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xFFFFU);
}

static uint16_t udp_checksum16(const uint8_t src_ip[4], const uint8_t dst_ip[4],
                               const uint8_t *udp_hdr_and_data, size_t udp_len) {
    uint32_t sum = 0U;
    size_t i = 0U;

    /* IPv4 pseudo-header */
    sum += ((uint32_t)src_ip[0] << 8) | (uint32_t)src_ip[1];
    sum += ((uint32_t)src_ip[2] << 8) | (uint32_t)src_ip[3];
    sum += ((uint32_t)dst_ip[0] << 8) | (uint32_t)dst_ip[1];
    sum += ((uint32_t)dst_ip[2] << 8) | (uint32_t)dst_ip[3];
    sum += 17U; /* Protocol UDP */
    sum += (uint32_t)(udp_len & 0xFFFFU);

    while (i + 1U < udp_len) {
        sum += ((uint32_t)udp_hdr_and_data[i] << 8) | (uint32_t)udp_hdr_and_data[i + 1U];
        i += 2U;
    }
    if (i < udp_len) {
        sum += (uint32_t)udp_hdr_and_data[i] << 8;
    }
    while ((sum >> 16) != 0U) {
        sum = (sum & 0xFFFFU) + (sum >> 16);
    }
    {
        uint16_t res = (uint16_t)(~sum & 0xFFFFU);
        return (res == 0U) ? 0xFFFFU : res;
    }
}

size_t net_build_arp_request(uint8_t *out, size_t cap,
                             const uint8_t src_mac[6],
                             const uint8_t src_ip[4],
                             const uint8_t target_ip[4]) {
    if (!out || cap < 42U || !src_mac || !src_ip || !target_ip) {
        return 0U;
    }
    kmemset(out, 0, 42U);
    kmemset(out + 0, 0xFF, 6U);
    kmemcpy(out + 6, src_mac, 6U);
    out[12] = 0x08U; out[13] = 0x06U;

    out[14] = 0x00U; out[15] = 0x01U;
    out[16] = 0x08U; out[17] = 0x00U;
    out[18] = 6U;    out[19] = 4U;
    out[20] = 0x00U; out[21] = 0x01U;
    kmemcpy(out + 22, src_mac, 6U);
    kmemcpy(out + 28, src_ip, 4U);
    kmemset(out + 32, 0x00, 6U);
    kmemcpy(out + 38, target_ip, 4U);
    return 42U;
}

bool net_parse_arp_reply(const uint8_t *frame, size_t len,
                         const uint8_t expected_ip[4],
                         uint8_t out_mac[6]) {
    if (!frame || len < 42U || !expected_ip || !out_mac) {
        return false;
    }
    if (frame[12] != 0x08U || frame[13] != 0x06U) {
        return false;
    }
    if (frame[20] != 0x00U || frame[21] != 0x02U) {
        return false;
    }
    if (kmemcmp(frame + 28, expected_ip, 4U) != 0) {
        return false;
    }
    kmemcpy(out_mac, frame + 22, 6U);
    return true;
}

bool net_is_arp_request_for(const uint8_t *frame, size_t len,
                            const uint8_t my_ip[4],
                            uint8_t out_sender_mac[6],
                            uint8_t out_sender_ip[4]) {
    if (!frame || len < 42U || !my_ip) {
        return false;
    }
    if (frame[12] != 0x08U || frame[13] != 0x06U) {
        return false;
    }
    if (frame[20] != 0x00U || frame[21] != 0x01U) {
        return false; /* Not ARP Request */
    }
    if (kmemcmp(frame + 38, my_ip, 4U) != 0) {
        return false;
    }
    if (out_sender_mac) {
        kmemcpy(out_sender_mac, frame + 22, 6U);
    }
    if (out_sender_ip) {
        kmemcpy(out_sender_ip, frame + 28, 4U);
    }
    return true;
}

size_t net_build_arp_reply(uint8_t *out, size_t cap,
                           const uint8_t src_mac[6], const uint8_t src_ip[4],
                           const uint8_t dst_mac[6], const uint8_t dst_ip[4]) {
    if (!out || cap < 42U || !src_mac || !src_ip || !dst_mac || !dst_ip) {
        return 0U;
    }
    kmemset(out, 0, 42U);
    kmemcpy(out + 0, dst_mac, 6U);
    kmemcpy(out + 6, src_mac, 6U);
    out[12] = 0x08U; out[13] = 0x06U;

    out[14] = 0x00U; out[15] = 0x01U;
    out[16] = 0x08U; out[17] = 0x00U;
    out[18] = 6U;    out[19] = 4U;
    out[20] = 0x00U; out[21] = 0x02U; /* OPER Reply */
    kmemcpy(out + 22, src_mac, 6U);
    kmemcpy(out + 28, src_ip, 4U);
    kmemcpy(out + 32, dst_mac, 6U);
    kmemcpy(out + 38, dst_ip, 4U);
    return 42U;
}

size_t net_build_icmp_echo(uint8_t *out, size_t cap,
                           const uint8_t src_mac[6], const uint8_t dst_mac[6],
                           const uint8_t src_ip[4], const uint8_t dst_ip[4],
                           uint16_t id, uint16_t seq) {
    uint16_t csum;
    uint16_t id_be  = be16(id);
    uint16_t seq_be = be16(seq);
    static const char payload[16] = "NCOS-PING-V0.5!";
    size_t icmp_len = 8U + sizeof(payload);
    size_t ip_len   = 20U + icmp_len;
    size_t total    = 14U + ip_len;

    if (!out || cap < total || !src_mac || !dst_mac || !src_ip || !dst_ip) {
        return 0U;
    }
    kmemset(out, 0, total);

    kmemcpy(out + 0, dst_mac, 6U);
    kmemcpy(out + 6, src_mac, 6U);
    out[12] = 0x08U; out[13] = 0x00U;

    out[14] = 0x45U;
    out[15] = 0x00U;
    out[16] = (uint8_t)((ip_len >> 8) & 0xFFU);
    out[17] = (uint8_t)(ip_len & 0xFFU);
    out[18] = (uint8_t)((seq >> 8) & 0xFFU);
    out[19] = (uint8_t)(seq & 0xFFU);
    out[20] = 0x00U; out[21] = 0x00U;
    out[22] = 64U;
    out[23] = 1U;
    kmemcpy(out + 26, src_ip, 4U);
    kmemcpy(out + 30, dst_ip, 4U);
    csum = net_checksum16(out + 14, 20U);
    out[24] = (uint8_t)((csum >> 8) & 0xFFU);
    out[25] = (uint8_t)(csum & 0xFFU);

    out[34] = 8U;
    out[35] = 0U;
    kmemcpy(out + 38, &id_be, 2U);
    kmemcpy(out + 40, &seq_be, 2U);
    kmemcpy(out + 42, payload, sizeof(payload));
    csum = net_checksum16(out + 34, icmp_len);
    out[36] = (uint8_t)((csum >> 8) & 0xFFU);
    out[37] = (uint8_t)(csum & 0xFFU);

    return total;
}

bool net_parse_icmp_reply(const uint8_t *frame, size_t len,
                          uint16_t expected_id, uint16_t expected_seq) {
    uint16_t id_be  = be16(expected_id);
    uint16_t seq_be = be16(expected_seq);
    if (!frame || len < 42U) {
        return false;
    }
    if (frame[12] != 0x08U || frame[13] != 0x00U) {
        return false;
    }
    if ((frame[14] >> 4) != 4U || frame[23] != 1U) {
        return false;
    }
    if (frame[34] != 0U || frame[35] != 0U) {
        return false;
    }
    if (kmemcmp(frame + 38, &id_be, 2U) != 0 || kmemcmp(frame + 40, &seq_be, 2U) != 0) {
        return false;
    }
    return true;
}

size_t net_build_udp(uint8_t *out, size_t cap,
                     const uint8_t src_mac[6], const uint8_t dst_mac[6],
                     const uint8_t src_ip[4], const uint8_t dst_ip[4],
                     uint16_t src_port, uint16_t dst_port,
                     const uint8_t *payload, size_t payload_len) {
    static uint16_t g_ip_id = 1U;
    size_t udp_len = 8U + payload_len;
    size_t ip_len  = 20U + udp_len;
    size_t total   = 14U + ip_len;
    uint16_t ip_csum;
    uint16_t u_csum;
    uint16_t id_val;

    if (!out || cap < total || !src_mac || !dst_mac || !src_ip || !dst_ip) {
        return 0U;
    }
    if (payload_len > 0U && !payload) {
        return 0U;
    }
    if (payload_len > 1400U) {
        return 0U;
    }

    kmemset(out, 0, total);
    kmemcpy(out + 0, dst_mac, 6U);
    kmemcpy(out + 6, src_mac, 6U);
    out[12] = 0x08U; out[13] = 0x00U;

    id_val = g_ip_id++;
    out[14] = 0x45U;
    out[15] = 0x00U;
    out[16] = (uint8_t)((ip_len >> 8) & 0xFFU);
    out[17] = (uint8_t)(ip_len & 0xFFU);
    out[18] = (uint8_t)((id_val >> 8) & 0xFFU);
    out[19] = (uint8_t)(id_val & 0xFFU);
    out[20] = 0x00U; out[21] = 0x00U;
    out[22] = 64U;
    out[23] = 17U; /* Protocol UDP */
    kmemcpy(out + 26, src_ip, 4U);
    kmemcpy(out + 30, dst_ip, 4U);
    ip_csum = net_checksum16(out + 14, 20U);
    out[24] = (uint8_t)((ip_csum >> 8) & 0xFFU);
    out[25] = (uint8_t)(ip_csum & 0xFFU);

    out[34] = (uint8_t)((src_port >> 8) & 0xFFU);
    out[35] = (uint8_t)(src_port & 0xFFU);
    out[36] = (uint8_t)((dst_port >> 8) & 0xFFU);
    out[37] = (uint8_t)(dst_port & 0xFFU);
    out[38] = (uint8_t)((udp_len >> 8) & 0xFFU);
    out[39] = (uint8_t)(udp_len & 0xFFU);
    out[40] = 0U;
    out[41] = 0U;
    if (payload_len > 0U) {
        kmemcpy(out + 42, payload, payload_len);
    }
    u_csum = udp_checksum16(src_ip, dst_ip, out + 34, udp_len);
    out[40] = (uint8_t)((u_csum >> 8) & 0xFFU);
    out[41] = (uint8_t)(u_csum & 0xFFU);

    return total;
}

bool net_parse_udp(const uint8_t *frame, size_t len,
                   const uint8_t expected_dst_ip[4],
                   uint16_t expected_dst_port,
                   net_udp_packet_t *out) {
    size_t ihl;
    size_t udp_off;
    size_t udp_len;
    size_t pay_len;
    uint16_t dst_port;

    if (!frame || !expected_dst_ip || !out || len < 42U) {
        return false;
    }
    if (frame[12] != 0x08U || frame[13] != 0x00U) {
        return false;
    }
    if ((frame[14] >> 4) != 4U) {
        return false;
    }
    ihl = (size_t)(frame[14] & 0x0FU) * 4U;
    if (ihl < 20U || 14U + ihl + 8U > len) {
        return false;
    }
    if (frame[23] != 17U) {
        return false; /* Not UDP */
    }
    if (kmemcmp(frame + 30, expected_dst_ip, 4U) != 0) {
        return false;
    }
    udp_off = 14U + ihl;
    dst_port = read_be16(frame + udp_off + 2U);
    if (dst_port != expected_dst_port) {
        return false;
    }
    udp_len = (size_t)read_be16(frame + udp_off + 4U);
    if (udp_len < 8U || udp_off + udp_len > len) {
        return false;
    }
    pay_len = udp_len - 8U;
    if (pay_len >= NET_UDP_PAYLOAD_MAX) {
        pay_len = NET_UDP_PAYLOAD_MAX - 1U;
    }

    kmemset(out, 0, sizeof(*out));
    kmemcpy(out->src_mac, frame + 6, 6U);
    kmemcpy(out->src_ip, frame + 26, 4U);
    out->src_port    = read_be16(frame + udp_off + 0U);
    out->dst_port    = dst_port;
    out->payload_len = pay_len;
    if (pay_len > 0U) {
        kmemcpy(out->payload, frame + udp_off + 8U, pay_len);
    }
    out->payload[pay_len] = '\0';
    return true;
}

static size_t append_str(char *dst, size_t cap, size_t pos, const char *s) {
    if (!dst || !s || cap == 0U) {
        return pos;
    }
    while (*s != '\0' && pos + 1U < cap) {
        dst[pos++] = *s++;
    }
    dst[pos] = '\0';
    return pos;
}

static size_t append_u64(char *dst, size_t cap, size_t pos, uint64_t v) {
    char num[24];
    ku64_to_str(v, num, sizeof(num));
    return append_str(dst, cap, pos, num);
}

static const char *rpc_skip_ws(const char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
        s++;
    }
    return s;
}

size_t net_rpc_handle_command(const char *req, char *resp, size_t resp_cap) {
    char clean[NET_UDP_PAYLOAD_MAX];
    size_t len;
    const char *p;
    size_t pos = 0U;

    if (!req || !resp || resp_cap < 16U) {
        return 0U;
    }
    kstrncpy(clean, req, sizeof(clean));
    len = kstrlen(clean);
    while (len > 0U && (clean[len - 1U] == '\r' || clean[len - 1U] == '\n' || clean[len - 1U] == ' ')) {
        clean[--len] = '\0';
    }
    p = rpc_skip_ws(clean);
    resp[0] = '\0';

    if (kstrcmp(p, "PING") == 0) {
        pos = append_str(resp, resp_cap, pos, "PONG NC-OS v" NCOS_VERSION "\n");
        return pos;
    }

    if (kstrncmp(p, "ASK ", 4U) == 0) {
        ai_infer_result_t res;
        const char *q = rpc_skip_ws(p + 4U);
        if (ai_classify(q, &res)) {
            pos = append_str(resp, resp_cap, pos, "INTENT=");
            pos = append_str(resp, resp_cap, pos, ai_intent_name(res.intent));
            pos = append_str(resp, resp_cap, pos, " CONF=");
            pos = append_u64(resp, resp_cap, pos, (uint64_t)(res.confidence_pct >= 0 ? res.confidence_pct : 0));
            pos = append_str(resp, resp_cap, pos, "%\n");
            return pos;
        }
        return append_str(resp, resp_cap, 0U, "ERR classify failed\n");
    }

    if (kstrncmp(p, "RECALL ", 7U) == 0) {
        ai_mem_hit_t hit;
        const char *q = rpc_skip_ws(p + 7U);
        if (ai_mem_recall(q, &hit)) {
            pos = append_str(resp, resp_cap, pos, "FACT=");
            pos = append_str(resp, resp_cap, pos, hit.text);
            pos = append_str(resp, resp_cap, pos, "\n");
            return pos;
        }
        return append_str(resp, resp_cap, 0U, "NO_MATCH\n");
    }

    if (kstrncmp(p, "REMEMBER ", 9U) == 0) {
        const char *fact = rpc_skip_ws(p + 9U);
        if (ai_mem_remember(fact)) {
#ifndef NCOS_HOST_TEST
            (void)ai_mem_persist_disk();
#endif
            pos = append_str(resp, resp_cap, pos, "STORED count=");
            pos = append_u64(resp, resp_cap, pos, (uint64_t)ai_mem_count());
            pos = append_str(resp, resp_cap, pos, "\n");
            return pos;
        }
        return append_str(resp, resp_cap, 0U, "ERR remember failed\n");
    }

    if (kstrncmp(p, "XFORM ", 6U) == 0) {
        ai_xform_result_t xr;
        const char *sent = rpc_skip_ws(p + 6U);
        if (ai_transformer_forward(sent, &xr)) {
            pos = append_str(resp, resp_cap, pos, "HEADS=2 H0=");
            pos = append_str(resp, resp_cap, pos, xr.tokens[xr.head_focus_idx[0]]);
            pos = append_str(resp, resp_cap, pos, " H1=");
            pos = append_str(resp, resp_cap, pos, xr.tokens[xr.head_focus_idx[1]]);
            pos = append_str(resp, resp_cap, pos, " TOKENS=");
            pos = append_u64(resp, resp_cap, pos, (uint64_t)xr.num_tokens);
            pos = append_str(resp, resp_cap, pos, "\n");
            return pos;
        }
        return append_str(resp, resp_cap, 0U, "ERR xform failed\n");
    }

    if (kstrncmp(p, "ATTN ", 5U) == 0) {
        ai_attn_result_t ar;
        const char *sent = rpc_skip_ws(p + 5U);
        if (ai_attn_forward(sent, &ar)) {
            pos = append_str(resp, resp_cap, pos, "TOP_FOCUS=");
            pos = append_str(resp, resp_cap, pos, ar.tokens[ar.top_focus_idx]);
            pos = append_str(resp, resp_cap, pos, " TOKENS=");
            pos = append_u64(resp, resp_cap, pos, (uint64_t)ar.num_tokens);
            pos = append_str(resp, resp_cap, pos, "\n");
            return pos;
        }
        return append_str(resp, resp_cap, 0U, "ERR attn failed\n");
    }

    if (kstrcmp(p, "STATUS") == 0) {
        kheap_stats_t hs;
        kheap_get_stats(&hs);
        pos = append_str(resp, resp_cap, pos, "NC-OS v" NCOS_VERSION);
#ifndef NCOS_HOST_TEST
        pos = append_str(resp, resp_cap, pos, " UPTIME=");
        pos = append_u64(resp, resp_cap, pos, pit_uptime_ms());
        pos = append_str(resp, resp_cap, pos, "ms TASKS=");
        pos = append_u64(resp, resp_cap, pos, (uint64_t)sched_active_count());
#endif
        pos = append_str(resp, resp_cap, pos, " MEM_USED=");
        pos = append_u64(resp, resp_cap, pos, (uint64_t)hs.used_bytes);
        pos = append_str(resp, resp_cap, pos, "B RAG_FACTS=");
        pos = append_u64(resp, resp_cap, pos, (uint64_t)ai_mem_count());
        pos = append_str(resp, resp_cap, pos, "\n");
        return pos;
    }

    return append_str(resp, resp_cap, 0U, "ERR unknown command (use PING|ASK|RECALL|REMEMBER|ATTN|XFORM|STATUS)\n");
}

#ifndef NCOS_HOST_TEST

static const uint8_t g_guest_ip[4] = { 10U, 0U, 2U, 15U };
static const uint8_t g_gw_ip[4]    = { 10U, 0U, 2U, 2U };
static bool          g_net_sync_busy = false;
static uint64_t      g_rpc_handled   = 0U;

uint64_t net_rpc_handled_count(void) {
    return g_rpc_handled;
}

void net_rpc_poll_once(void) {
    static uint8_t rx[1600];
    static uint8_t tx[512];
    size_t rx_len = 0U;
    uint8_t my_mac[6];
    uint8_t sender_mac[6];
    uint8_t sender_ip[4];
    net_udp_packet_t pkt;

    if (g_net_sync_busy || !virtio_net_ready()) {
        return;
    }
    if (!virtio_net_poll_recv(rx, sizeof(rx), &rx_len)) {
        return;
    }

    virtio_net_get_mac(my_mac);

    if (net_is_arp_request_for(rx, rx_len, g_guest_ip, sender_mac, sender_ip)) {
        size_t arp_len = net_build_arp_reply(tx, sizeof(tx), my_mac, g_guest_ip, sender_mac, sender_ip);
        if (arp_len > 0U) {
            (void)virtio_net_send(tx, arp_len);
        }
        return;
    }

    if (net_parse_udp(rx, rx_len, g_guest_ip, NET_RPC_PORT, &pkt)) {
        char resp[NET_UDP_PAYLOAD_MAX];
        size_t rlen = net_rpc_handle_command((const char *)pkt.payload, resp, sizeof(resp));
        if (rlen > 0U) {
            size_t ulen = net_build_udp(tx, sizeof(tx),
                                        my_mac, pkt.src_mac,
                                        g_guest_ip, pkt.src_ip,
                                        NET_RPC_PORT, pkt.src_port,
                                        (const uint8_t *)resp, rlen);
            if (ulen > 0U) {
                (void)virtio_net_send(tx, ulen);
                g_rpc_handled++;
            }
        }
    }
}

bool net_ping_gateway(uint16_t seq, uint64_t *out_rtt_ms) {
    static uint8_t gw_mac[6];
    static bool    have_gw_mac = false;
    uint8_t my_mac[6];
    uint8_t tx[128];
    uint8_t rx[1600];
    size_t  tx_len;
    size_t  rx_len = 0U;
    uint64_t start_ms;

    if (!virtio_net_ready()) {
        return false;
    }
    g_net_sync_busy = true;
    virtio_net_get_mac(my_mac);

    if (!have_gw_mac) {
        uint64_t arp_start = pit_uptime_ms();
        tx_len = net_build_arp_request(tx, sizeof(tx), my_mac, g_guest_ip, g_gw_ip);
        if (!virtio_net_send(tx, tx_len)) {
            g_net_sync_busy = false;
            return false;
        }
        while (pit_uptime_ms() - arp_start < 2000U) {
            if (virtio_net_poll_recv(rx, sizeof(rx), &rx_len)) {
                if (net_parse_arp_reply(rx, rx_len, g_gw_ip, gw_mac)) {
                    have_gw_mac = true;
                    break;
                }
            }
            sched_yield();
        }
        if (!have_gw_mac) {
            g_net_sync_busy = false;
            return false;
        }
    }

    start_ms = pit_uptime_ms();
    tx_len = net_build_icmp_echo(tx, sizeof(tx), my_mac, gw_mac, g_guest_ip, g_gw_ip, 0x4E43U, seq);
    if (!virtio_net_send(tx, tx_len)) {
        g_net_sync_busy = false;
        return false;
    }

    while (pit_uptime_ms() - start_ms < 2000U) {
        if (virtio_net_poll_recv(rx, sizeof(rx), &rx_len)) {
            if (net_parse_icmp_reply(rx, rx_len, 0x4E43U, seq)) {
                if (out_rtt_ms) {
                    *out_rtt_ms = pit_uptime_ms() - start_ms;
                }
                g_net_sync_busy = false;
                return true;
            }
        }
        sched_yield();
    }
    g_net_sync_busy = false;
    return false;
}

#endif /* NCOS_HOST_TEST */
