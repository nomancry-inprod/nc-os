#include "ncos.h"
#include "http_ui.h"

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


static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

static void write_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8)  & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static uint16_t tcp_checksum16(const uint8_t src_ip[4], const uint8_t dst_ip[4],
                               const uint8_t *tcp_seg, size_t tcp_len) {
    uint32_t sum = 0U;
    size_t i = 0U;

    sum += ((uint32_t)src_ip[0] << 8) | (uint32_t)src_ip[1];
    sum += ((uint32_t)src_ip[2] << 8) | (uint32_t)src_ip[3];
    sum += ((uint32_t)dst_ip[0] << 8) | (uint32_t)dst_ip[1];
    sum += ((uint32_t)dst_ip[2] << 8) | (uint32_t)dst_ip[3];
    sum += 6U; /* Protocol TCP */
    sum += (uint32_t)(tcp_len & 0xFFFFU);

    while (i + 1U < tcp_len) {
        sum += ((uint32_t)tcp_seg[i] << 8) | (uint32_t)tcp_seg[i + 1U];
        i += 2U;
    }
    if (i < tcp_len) {
        sum += (uint32_t)tcp_seg[i] << 8;
    }
    while ((sum >> 16) != 0U) {
        sum = (sum & 0xFFFFU) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xFFFFU);
}

size_t net_build_tcp(uint8_t *out, size_t cap,
                     const uint8_t src_mac[6], const uint8_t dst_mac[6],
                     const uint8_t src_ip[4], const uint8_t dst_ip[4],
                     uint16_t src_port, uint16_t dst_port,
                     uint32_t seq, uint32_t ack, uint8_t flags,
                     const uint8_t *payload, size_t payload_len) {
    static uint16_t g_tcp_ip_id = 100U;
    size_t tcp_len = 20U + payload_len;
    size_t ip_len  = 20U + tcp_len;
    size_t total   = 14U + ip_len;
    uint16_t ip_csum;
    uint16_t t_csum;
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

    id_val = g_tcp_ip_id++;
    out[14] = 0x45U;
    out[15] = 0x00U;
    out[16] = (uint8_t)((ip_len >> 8) & 0xFFU);
    out[17] = (uint8_t)(ip_len & 0xFFU);
    out[18] = (uint8_t)((id_val >> 8) & 0xFFU);
    out[19] = (uint8_t)(id_val & 0xFFU);
    out[20] = 0x40U; out[21] = 0x00U; /* DF */
    out[22] = 64U;
    out[23] = 6U; /* Protocol TCP */
    kmemcpy(out + 26, src_ip, 4U);
    kmemcpy(out + 30, dst_ip, 4U);
    ip_csum = net_checksum16(out + 14, 20U);
    out[24] = (uint8_t)((ip_csum >> 8) & 0xFFU);
    out[25] = (uint8_t)(ip_csum & 0xFFU);

    /* TCP header (20 bytes, data offset = 5) */
    out[34] = (uint8_t)((src_port >> 8) & 0xFFU);
    out[35] = (uint8_t)(src_port & 0xFFU);
    out[36] = (uint8_t)((dst_port >> 8) & 0xFFU);
    out[37] = (uint8_t)(dst_port & 0xFFU);
    write_be32(out + 38, seq);
    write_be32(out + 42, ack);
    out[46] = 0x50U; /* Data offset = 5 (20 bytes) */
    out[47] = flags;
    out[48] = 0x10U; out[49] = 0x00U; /* Window = 4096 */
    out[50] = 0U;    out[51] = 0U;    /* Checksum placeholder */
    out[52] = 0U;    out[53] = 0U;    /* Urgent pointer */

    if (payload_len > 0U) {
        kmemcpy(out + 54, payload, payload_len);
    }
    t_csum = tcp_checksum16(src_ip, dst_ip, out + 34, tcp_len);
    out[50] = (uint8_t)((t_csum >> 8) & 0xFFU);
    out[51] = (uint8_t)(t_csum & 0xFFU);
    return total;
}

bool net_parse_tcp(const uint8_t *frame, size_t len,
                   const uint8_t expected_dst_ip[4],
                   uint16_t expected_dst_port,
                   net_tcp_packet_t *out) {
    size_t ihl;
    size_t ip_total;
    size_t tcp_off;
    size_t tcp_hdr_len;
    size_t pay_off;
    size_t pay_len;
    uint16_t dst_port;

    if (!frame || !expected_dst_ip || !out || len < 54U) {
        return false;
    }
    if (frame[12] != 0x08U || frame[13] != 0x00U) {
        return false;
    }
    if ((frame[14] >> 4) != 4U || frame[23] != 6U) {
        return false; /* Not IPv4 TCP */
    }
    ihl = (size_t)(frame[14] & 0x0FU) * 4U;
    ip_total = (size_t)read_be16(frame + 16);
    if (ihl < 20U || ip_total < ihl + 20U || 14U + ip_total > len) {
        return false;
    }
    if (kmemcmp(frame + 30, expected_dst_ip, 4U) != 0) {
        return false;
    }
    tcp_off = 14U + ihl;
    dst_port = read_be16(frame + tcp_off + 2U);
    if (dst_port != expected_dst_port) {
        return false;
    }
    tcp_hdr_len = (size_t)(frame[tcp_off + 12U] >> 4) * 4U;
    if (tcp_hdr_len < 20U || ihl + tcp_hdr_len > ip_total) {
        return false;
    }
    pay_off = tcp_off + tcp_hdr_len;
    pay_len = (14U + ip_total) - pay_off;
    if (pay_len >= NET_TCP_PAYLOAD_MAX) {
        pay_len = NET_TCP_PAYLOAD_MAX - 1U;
    }

    kmemset(out, 0, sizeof(*out));
    kmemcpy(out->src_mac, frame + 6, 6U);
    kmemcpy(out->src_ip, frame + 26, 4U);
    out->src_port    = read_be16(frame + tcp_off + 0U);
    out->dst_port    = dst_port;
    out->seq         = read_be32(frame + tcp_off + 4U);
    out->ack         = read_be32(frame + tcp_off + 8U);
    out->flags       = frame[tcp_off + 13U];
    out->payload_len = pay_len;
    if (pay_len > 0U) {
        kmemcpy(out->payload, frame + pay_off, pay_len);
    }
    out->payload[pay_len] = '\0';
    return true;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

static void url_decode(const char *src, char *dst, size_t cap) {
    size_t pos = 0U;
    if (!src || !dst || cap == 0U) {
        return;
    }
    while (*src != '\0' && pos + 1U < cap) {
        if (*src == '+') {
            dst[pos++] = ' ';
            src++;
        } else if (*src == '%' && src[1] != '\0' && src[2] != '\0') {
            int hi = hex_val(src[1]);
            int lo = hex_val(src[2]);
            if (hi >= 0 && lo >= 0) {
                dst[pos++] = (char)((hi << 4) | lo);
                src += 3;
                continue;
            }
            dst[pos++] = *src++;
        } else {
            dst[pos++] = *src++;
        }
    }
    dst[pos] = '\0';
}

static size_t append_json_safe(char *dst, size_t cap, size_t pos, const char *s) {
    if (!dst || !s) return pos;
    while (*s != '\0' && pos + 1U < cap) {
        char c = *s++;
        if (c == '"' || c == '\\') {
            c = '\'';
        }
        if (c == '\n') {
            if (pos + 2U < cap) {
                dst[pos++] = '\\';
                dst[pos++] = 'n';
            }
        } else if (c == '\t') {
            if (pos + 2U < cap) {
                dst[pos++] = '\\';
                dst[pos++] = 't';
            }
        } else if ((unsigned char)c >= 0x20U && (unsigned char)c < 0x7FU) {
            dst[pos++] = c;
        }
    }
    dst[pos] = '\0';
    return pos;
}

static size_t build_http_response(char *resp, size_t cap, const char *status,
                                  const char *content_type, const char *body) {
    size_t pos = 0U;
    size_t blen = kstrlen(body);
    pos = append_str(resp, cap, pos, "HTTP/1.0 ");
    pos = append_str(resp, cap, pos, status);
    pos = append_str(resp, cap, pos, "\r\nContent-Type: ");
    pos = append_str(resp, cap, pos, content_type);
    pos = append_str(resp, cap, pos, "\r\nContent-Length: ");
    pos = append_u64(resp, cap, pos, (uint64_t)blen);
    pos = append_str(resp, cap, pos, "\r\nConnection: close\r\n\r\n");
    pos = append_str(resp, cap, pos, body);
    return pos;
}

static size_t build_http_json(char *resp, size_t cap, const char *status, const char *body) {
    return build_http_response(resp, cap, status, "application/json", body);
}

static const char *find_http_body(const char *req) {
    size_t i;
    for (i = 0U; req[i] != '\0'; i++) {
        if (req[i] == '\r' && req[i + 1U] == '\n' &&
            req[i + 2U] == '\r' && req[i + 3U] == '\n') {
            return req + i + 4U;
        }
        if (req[i] == '\n' && req[i + 1U] == '\n') {
            return req + i + 2U;
        }
    }
    return NULL;
}

static void trim_http_body(const char *src, char *dst, size_t cap) {
    size_t len = 0U;
    if (!dst || cap == 0U) {
        return;
    }
    dst[0] = '\0';
    if (!src) {
        return;
    }
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') {
        src++;
    }
    while (src[len] != '\0' && len + 1U < cap) {
        dst[len] = src[len];
        len++;
    }
    while (len > 0U && (dst[len - 1U] == ' ' || dst[len - 1U] == '\t' ||
                        dst[len - 1U] == '\r' || dst[len - 1U] == '\n')) {
        len--;
    }
    dst[len] = '\0';
}

static bool is_safe_http_path(const char *p) {
    size_t i;
    if (!p || p[0] != '/' || p[1] == '\0') {
        return false;
    }
    for (i = 0U; p[i] != '\0'; i++) {
        if (i + 1U >= RAMFS_MAX_PATH) {
            return false;
        }
        if (p[i] == '.' && p[i + 1U] == '.') {
            return false;
        }
    }
    return true;
}

size_t net_http_handle_request(const char *req, char *resp, size_t resp_cap) {
    char path[192];
    char body[1220];
    bool is_post = false;
    const char *path_start;
    size_t i = 0U;
    size_t pos = 0U;

    if (!req || !resp || resp_cap < 128U) {
        return 0U;
    }
    if (kstrncmp(req, "GET ", 4U) == 0) {
        path_start = req + 4U;
    } else if (kstrncmp(req, "POST ", 5U) == 0) {
        is_post = true;
        path_start = req + 5U;
    } else {
        return build_http_json(resp, resp_cap, "405 Method Not Allowed", "{\"error\":\"method_not_allowed\"}\n");
    }
    while (path_start[i] != '\0' && path_start[i] != ' ' &&
           path_start[i] != '\r' && path_start[i] != '\n' && i + 1U < sizeof(path)) {
        path[i] = path_start[i];
        i++;
    }
    path[i] = '\0';
    body[0] = '\0';

    if (is_post) {
        char req_body[192];
        trim_http_body(find_http_body(req), req_body, sizeof(req_body));
        if (kstrcmp(path, "/remember") == 0) {
            if (req_body[0] == '\0' || !ai_mem_remember(req_body)) {
                return build_http_json(resp, resp_cap, "400 Bad Request", "{\"error\":\"empty_or_full\"}\n");
            }
            {
                bool persisted = false;
#ifndef NCOS_HOST_TEST
                persisted = ai_mem_persist_disk();
#endif
                pos = append_str(body, sizeof(body), pos, "{\"stored\":true,\"count\":");
                pos = append_u64(body, sizeof(body), pos, (uint64_t)ai_mem_count());
                pos = append_str(body, sizeof(body), pos, ",\"persisted\":");
                pos = append_str(body, sizeof(body), pos, persisted ? "true}\n" : "false}\n");
                return build_http_json(resp, resp_cap, "200 OK", body);
            }
        }
        if (kstrcmp(path, "/train") == 0) {
            char iname[32];
            size_t ilen = 0U;
            const char *phrase;
            ai_intent_t target;
            while (req_body[ilen] != '\0' && req_body[ilen] != ' ' && req_body[ilen] != '\t' && ilen + 1U < sizeof(iname)) {
                iname[ilen] = req_body[ilen];
                ilen++;
            }
            iname[ilen] = '\0';
            phrase = req_body + ilen;
            while (*phrase == ' ' || *phrase == '\t') {
                phrase++;
            }
            if (!ai_parse_intent(iname, &target) || *phrase == '\0' || !ai_train_sample(target, phrase, 8U)) {
                return build_http_json(resp, resp_cap, "400 Bad Request", "{\"error\":\"invalid_train_payload\"}\n");
            }
            pos = append_str(body, sizeof(body), pos, "{\"trained\":true,\"intent\":\"");
            pos = append_str(body, sizeof(body), pos, ai_intent_name(target));
            pos = append_str(body, sizeof(body), pos, "\"}\n");
            return build_http_json(resp, resp_cap, "200 OK", body);
        }
        if (kstrcmp(path, "/exec") == 0) {
            char cap_out[640];
            size_t cap_len = 0U;
            if (req_body[0] == '\0') {
                return build_http_json(resp, resp_cap, "400 Bad Request", "{\"error\":\"empty_command\"}\n");
            }
            if (kstrcmp(req_body, "halt") == 0 || kstrcmp(req_body, "reboot") == 0 ||
                kstrncmp(req_body, "halt ", 5U) == 0 || kstrncmp(req_body, "reboot ", 7U) == 0) {
                return build_http_json(resp, resp_cap, "403 Forbidden", "{\"error\":\"command_forbidden\"}\n");
            }
            cap_out[0] = '\0';
#ifndef NCOS_HOST_TEST
            shell_exec_capture(req_body, cap_out, sizeof(cap_out), &cap_len);
            (void)cap_len;
#else
            cap_len = append_str(cap_out, sizeof(cap_out), 0U, "host_exec:");
            (void)append_str(cap_out, sizeof(cap_out), cap_len, req_body);
#endif
            pos = append_str(body, sizeof(body), pos, "{\"ok\":true,\"output\":\"");
            pos = append_json_safe(body, sizeof(body), pos, cap_out);
            pos = append_str(body, sizeof(body), pos, "\"}\n");
            return build_http_json(resp, resp_cap, "200 OK", body);
        }
        if (kstrcmp(path, "/file") == 0) {
            char fpath[RAMFS_MAX_PATH];
            const char *nl = req_body;
            size_t plen = 0U;
            while (*nl != '\0' && *nl != '\n' && *nl != '\r' && plen + 1U < sizeof(fpath)) {
                fpath[plen++] = *nl++;
            }
            fpath[plen] = '\0';
            if (*nl == '\r') {
                nl++;
            }
            if (*nl == '\n') {
                nl++;
            }
            if (!is_safe_http_path(fpath) || ramfs_is_dir(fpath)) {
                return build_http_json(resp, resp_cap, "400 Bad Request",
                                       "{\"ok\":false,\"error\":\"invalid_path\"}\n");
            }
            if (!ramfs_write(fpath, nl, kstrlen(nl), false)) {
                return build_http_json(resp, resp_cap, "400 Bad Request",
                                       "{\"ok\":false,\"error\":\"write_failed\"}\n");
            }
            pos = append_str(body, sizeof(body), pos, "{\"ok\":true,\"path\":\"");
            pos = append_json_safe(body, sizeof(body), pos, fpath);
            pos = append_str(body, sizeof(body), pos, "\"}\n");
            return build_http_json(resp, resp_cap, "200 OK", body);
        }
        return build_http_json(resp, resp_cap, "404 Not Found", "{\"error\":\"not_found\"}\n");
    }

    if (kstrcmp(path, "/ui") == 0) {
        return build_http_response(resp, resp_cap, "200 OK",
                                   "text/html; charset=utf-8",
                                   NCOS_HTTP_UI_HTML);
    }

    if (kstrcmp(path, "/") == 0 || kstrcmp(path, "/status") == 0) {
        kheap_stats_t hs;
        pmm_stats_t ps;
        kheap_get_stats(&hs);
        pmm_get_stats(&ps);
        pos = append_str(body, sizeof(body), pos, "{\"os\":\"NC-OS\",\"version\":\"" NCOS_VERSION "\"");
#ifndef NCOS_HOST_TEST
        pos = append_str(body, sizeof(body), pos, ",\"uptime_ms\":");
        pos = append_u64(body, sizeof(body), pos, pit_uptime_ms());
        pos = append_str(body, sizeof(body), pos, ",\"tasks\":");
        pos = append_u64(body, sizeof(body), pos, (uint64_t)sched_active_count());
        pos = append_str(body, sizeof(body), pos, ",\"preempt_sw\":");
        pos = append_u64(body, sizeof(body), pos, sched_preempt_switches());
        pos = append_str(body, sizeof(body), pos, ",\"udp_rpc\":");
        pos = append_u64(body, sizeof(body), pos, net_rpc_handled_count());
#endif
        pos = append_str(body, sizeof(body), pos, ",\"mem_used\":");
        pos = append_u64(body, sizeof(body), pos, (uint64_t)hs.used_bytes);
        pos = append_str(body, sizeof(body), pos, ",\"pmm_free\":");
        pos = append_u64(body, sizeof(body), pos, (uint64_t)ps.free_pages);
        pos = append_str(body, sizeof(body), pos, ",\"rag_facts\":");
        pos = append_u64(body, sizeof(body), pos, (uint64_t)ai_mem_count());
        pos = append_str(body, sizeof(body), pos, "}\n");
        return build_http_json(resp, resp_cap, "200 OK", body);
    }

    if (kstrcmp(path, "/ps") == 0) {
        pos = append_str(body, sizeof(body), pos, "{\"tasks\":[");
#ifndef NCOS_HOST_TEST
        {
            task_info_t tasks[SCHED_MAX_TASKS];
            size_t n = sched_list(tasks, SCHED_MAX_TASKS);
            size_t t;
            for (t = 0U; t < n; t++) {
                const char *st_s = "ZOMBIE";
                if (tasks[t].state == TASK_RUNNING) st_s = "RUN";
                else if (tasks[t].state == TASK_READY) st_s = "READY";
                else if (tasks[t].state == TASK_SLEEPING) st_s = "SLEEP";
                if (t > 0U) pos = append_str(body, sizeof(body), pos, ",");
                pos = append_str(body, sizeof(body), pos, "{\"pid\":");
                pos = append_u64(body, sizeof(body), pos, (uint64_t)tasks[t].pid);
                pos = append_str(body, sizeof(body), pos, ",\"name\":\"");
                pos = append_json_safe(body, sizeof(body), pos, tasks[t].name);
                pos = append_str(body, sizeof(body), pos, "\",\"state\":\"");
                pos = append_str(body, sizeof(body), pos, st_s);
                pos = append_str(body, sizeof(body), pos, "\"}");
            }
        }
#else
        pos = append_str(body, sizeof(body), pos, "{\"pid\":0,\"name\":\"kernel_shell\",\"state\":\"RUN\"}");
#endif
        pos = append_str(body, sizeof(body), pos, "]}\n");
        return build_http_json(resp, resp_cap, "200 OK", body);
    }

    if (kstrcmp(path, "/ls") == 0) {
        ramfs_stat_t items[RAMFS_MAX_FILES];
        size_t n = ramfs_list(items, RAMFS_MAX_FILES);
        size_t f_i;
        size_t emitted = 0U;
        pos = append_str(body, sizeof(body), pos, "{\"files\":[");
        for (f_i = 0U; f_i < n; f_i++) {
            if (items[f_i].is_dir) {
                continue;
            }
            if (emitted > 0U) {
                pos = append_str(body, sizeof(body), pos, ",");
            }
            pos = append_str(body, sizeof(body), pos, "\"");
            pos = append_json_safe(body, sizeof(body), pos, items[f_i].path);
            pos = append_str(body, sizeof(body), pos, "\"");
            emitted++;
        }
        pos = append_str(body, sizeof(body), pos, "]}\n");
        return build_http_json(resp, resp_cap, "200 OK", body);
    }

    if (kstrncmp(path, "/file?p=", 8U) == 0) {
        char fpath[RAMFS_MAX_PATH];
        char fbuf[512];
        size_t flen = 0U;
        url_decode(path + 8U, fpath, sizeof(fpath));
        if (!is_safe_http_path(fpath)) {
            return build_http_json(resp, resp_cap, "400 Bad Request",
                                   "{\"ok\":false,\"error\":\"invalid_path\"}\n");
        }
        if (!ramfs_read(fpath, fbuf, sizeof(fbuf) - 1U, &flen)) {
            return build_http_json(resp, resp_cap, "404 Not Found",
                                   "{\"ok\":false,\"error\":\"not_found\"}\n");
        }
        fbuf[flen] = '\0';
        pos = append_str(body, sizeof(body), pos, "{\"ok\":true,\"path\":\"");
        pos = append_json_safe(body, sizeof(body), pos, fpath);
        pos = append_str(body, sizeof(body), pos, "\",\"content\":\"");
        pos = append_json_safe(body, sizeof(body), pos, fbuf);
        pos = append_str(body, sizeof(body), pos, "\"}\n");
        return build_http_json(resp, resp_cap, "200 OK", body);
    }

    if (kstrncmp(path, "/ask?q=", 7U) == 0) {
        char q[160];
        ai_infer_result_t res;
        url_decode(path + 7U, q, sizeof(q));
        if (ai_classify(q, &res)) {
            pos = append_str(body, sizeof(body), pos, "{\"intent\":\"");
            pos = append_str(body, sizeof(body), pos, ai_intent_name(res.intent));
            pos = append_str(body, sizeof(body), pos, "\",\"confidence\":");
            pos = append_u64(body, sizeof(body), pos, (uint64_t)(res.confidence_pct >= 0 ? res.confidence_pct : 0));
            pos = append_str(body, sizeof(body), pos, ",\"query\":\"");
            pos = append_json_safe(body, sizeof(body), pos, q);
            pos = append_str(body, sizeof(body), pos, "\"}\n");
            return build_http_json(resp, resp_cap, "200 OK", body);
        }
        return build_http_json(resp, resp_cap, "400 Bad Request", "{\"error\":\"empty_query\"}\n");
    }

    if (kstrncmp(path, "/recall?q=", 10U) == 0) {
        char q[160];
        ai_mem_hit_t hit;
        url_decode(path + 10U, q, sizeof(q));
        if (ai_mem_recall(q, &hit)) {
            pos = append_str(body, sizeof(body), pos, "{\"found\":true,\"fact\":\"");
            pos = append_json_safe(body, sizeof(body), pos, hit.text);
            pos = append_str(body, sizeof(body), pos, "\"}\n");
            return build_http_json(resp, resp_cap, "200 OK", body);
        }
        return build_http_json(resp, resp_cap, "200 OK", "{\"found\":false}\n");
    }

    if (kstrncmp(path, "/xform?q=", 9U) == 0) {
        char q[160];
        ai_xform_result_t xr;
        url_decode(path + 9U, q, sizeof(q));
        if (ai_transformer_forward(q, &xr)) {
            pos = append_str(body, sizeof(body), pos, "{\"heads\":2,\"h0\":\"");
            pos = append_json_safe(body, sizeof(body), pos, xr.tokens[xr.head_focus_idx[0]]);
            pos = append_str(body, sizeof(body), pos, "\",\"h1\":\"");
            pos = append_json_safe(body, sizeof(body), pos, xr.tokens[xr.head_focus_idx[1]]);
            pos = append_str(body, sizeof(body), pos, "\",\"tokens\":");
            pos = append_u64(body, sizeof(body), pos, (uint64_t)xr.num_tokens);
            pos = append_str(body, sizeof(body), pos, "}\n");
            return build_http_json(resp, resp_cap, "200 OK", body);
        }
        return build_http_json(resp, resp_cap, "400 Bad Request", "{\"error\":\"empty_query\"}\n");
    }

    return build_http_json(resp, resp_cap, "404 Not Found", "{\"error\":\"not_found\"}\n");
}

#ifndef NCOS_HOST_TEST

static const uint8_t g_guest_ip[4] = { 10U, 0U, 2U, 15U };
static const uint8_t g_gw_ip[4]    = { 10U, 0U, 2U, 2U };
static bool          g_net_sync_busy = false;
static uint64_t      g_rpc_handled   = 0U;
static uint64_t      g_http_handled  = 0U;
static uint32_t      g_tcp_conns     = 0U;
static uint32_t      g_tcp_srv_seq   = 0x4E430001U;
static bool          g_post_pending  = false;
static uint16_t      g_post_port     = 0U;
static char          g_post_buf[768];
static size_t        g_post_len      = 0U;
static size_t        g_post_need     = 0U;

static size_t parse_content_length(const char *hdr, size_t hdr_len) {
    size_t i;
    for (i = 0U; i + 15U < hdr_len; i++) {
        if ((hdr[i] == 'C' || hdr[i] == 'c') &&
            (hdr[i + 1U] == 'o' || hdr[i + 1U] == 'O') &&
            (hdr[i + 8U] == 'L' || hdr[i + 8U] == 'l') &&
            hdr[i + 14U] == ':') {
            const char *p = hdr + i + 15U;
            size_t val = 0U;
            while (*p == ' ' || *p == '\t') {
                p++;
            }
            while (*p >= '0' && *p <= '9') {
                val = val * 10U + (size_t)(*p - '0');
                p++;
            }
            return val;
        }
    }
    return 0U;
}

uint64_t net_rpc_handled_count(void) {
    return g_rpc_handled;
}

uint64_t net_http_handled_count(void) {
    return g_http_handled;
}

void net_rpc_poll_once(void) {
    static uint8_t rx[1600];
    static uint8_t tx[1514];
    size_t rx_len = 0U;
    uint8_t my_mac[6];
    uint8_t sender_mac[6];
    uint8_t sender_ip[4];
    net_udp_packet_t pkt;
    net_tcp_packet_t tpkt;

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
        return;
    }

    if (net_parse_tcp(rx, rx_len, g_guest_ip, NET_HTTP_PORT, &tpkt)) {
        if ((tpkt.flags & TCP_FLAG_SYN) != 0U && (tpkt.flags & TCP_FLAG_ACK) == 0U) {
            uint32_t isn = 0x4E430001U + (g_tcp_conns++ * 65536U);
            size_t tlen = net_build_tcp(tx, sizeof(tx),
                                        my_mac, tpkt.src_mac,
                                        g_guest_ip, tpkt.src_ip,
                                        NET_HTTP_PORT, tpkt.src_port,
                                        isn, tpkt.seq + 1U,
                                        (uint8_t)(TCP_FLAG_SYN | TCP_FLAG_ACK),
                                        NULL, 0U);
            g_tcp_srv_seq = isn + 1U;
            if (tlen > 0U) {
                (void)virtio_net_send(tx, tlen);
            }
        } else if (tpkt.payload_len > 0U) {
            static char hresp[1400];
            const char *req_ptr = (const char *)tpkt.payload;
            if (g_post_pending && tpkt.src_port == g_post_port) {
                size_t copy = tpkt.payload_len;
                if (g_post_len + copy >= sizeof(g_post_buf)) {
                    copy = sizeof(g_post_buf) - 1U - g_post_len;
                }
                if (copy > 0U) {
                    kmemcpy(g_post_buf + g_post_len, tpkt.payload, copy);
                    g_post_len += copy;
                    g_post_buf[g_post_len] = '\0';
                }
                if (g_post_len < g_post_need && g_post_len + 1U < sizeof(g_post_buf)) {
                    size_t alen = net_build_tcp(tx, sizeof(tx), my_mac, tpkt.src_mac,
                                                g_guest_ip, tpkt.src_ip, NET_HTTP_PORT, tpkt.src_port,
                                                g_tcp_srv_seq, tpkt.seq + (uint32_t)tpkt.payload_len,
                                                TCP_FLAG_ACK, NULL, 0U);
                    if (alen > 0U) {
                        (void)virtio_net_send(tx, alen);
                    }
                    return;
                }
                g_post_pending = false;
                req_ptr = g_post_buf;
            } else if (kstrncmp((const char *)tpkt.payload, "POST ", 5U) == 0) {
                const char *bptr = find_http_body((const char *)tpkt.payload);
                size_t clen = parse_content_length((const char *)tpkt.payload, tpkt.payload_len);
                if (bptr && clen > 0U) {
                    size_t hdr_bytes = (size_t)(bptr - (const char *)tpkt.payload);
                    size_t have_body = (tpkt.payload_len > hdr_bytes) ? (tpkt.payload_len - hdr_bytes) : 0U;
                    if (have_body < clen && hdr_bytes + clen < sizeof(g_post_buf)) {
                        size_t copy = tpkt.payload_len;
                        if (copy >= sizeof(g_post_buf)) {
                            copy = sizeof(g_post_buf) - 1U;
                        }
                        kmemcpy(g_post_buf, tpkt.payload, copy);
                        g_post_buf[copy] = '\0';
                        g_post_len = copy;
                        g_post_need = hdr_bytes + clen;
                        g_post_port = tpkt.src_port;
                        g_post_pending = true;
                        {
                            size_t alen = net_build_tcp(tx, sizeof(tx), my_mac, tpkt.src_mac,
                                                        g_guest_ip, tpkt.src_ip, NET_HTTP_PORT, tpkt.src_port,
                                                        g_tcp_srv_seq, tpkt.seq + (uint32_t)tpkt.payload_len,
                                                        TCP_FLAG_ACK, NULL, 0U);
                            if (alen > 0U) {
                                (void)virtio_net_send(tx, alen);
                            }
                        }
                        return;
                    }
                }
            }
            {
                size_t hlen = net_http_handle_request(req_ptr, hresp, sizeof(hresp));
                if (hlen > 0U) {
                    size_t tlen = net_build_tcp(tx, sizeof(tx),
                                                my_mac, tpkt.src_mac,
                                                g_guest_ip, tpkt.src_ip,
                                                NET_HTTP_PORT, tpkt.src_port,
                                                g_tcp_srv_seq,
                                                tpkt.seq + (uint32_t)tpkt.payload_len,
                                                (uint8_t)(TCP_FLAG_PSH | TCP_FLAG_ACK | TCP_FLAG_FIN),
                                                (const uint8_t *)hresp, hlen);
                    g_tcp_srv_seq += (uint32_t)hlen + 1U;
                    if (tlen > 0U) {
                        (void)virtio_net_send(tx, tlen);
                        g_http_handled++;
                    }
                }
            }
        } else if ((tpkt.flags & TCP_FLAG_FIN) != 0U) {
            size_t tlen = net_build_tcp(tx, sizeof(tx),
                                        my_mac, tpkt.src_mac,
                                        g_guest_ip, tpkt.src_ip,
                                        NET_HTTP_PORT, tpkt.src_port,
                                        g_tcp_srv_seq, tpkt.seq + 1U,
                                        TCP_FLAG_ACK,
                                        NULL, 0U);
            if (tlen > 0U) {
                (void)virtio_net_send(tx, tlen);
            }
        }
    }
}

static uint8_t gw_mac[6];

static bool resolve_gateway(const uint8_t my_mac[6]) {
    static bool have_gw_mac = false;
    uint8_t tx[128], rx[1600];
    size_t tx_len, rx_len;
    if (!have_gw_mac) {
        uint64_t arp_start = pit_uptime_ms();
        tx_len = net_build_arp_request(tx, sizeof(tx), my_mac, g_guest_ip, g_gw_ip);
        if (!virtio_net_send(tx, tx_len)) {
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
            return false;
        }
    }

    return true;
}

static bool client_send(uint16_t local, uint16_t port, uint32_t seq, uint32_t ack,
                        uint8_t flags, const char *data, size_t len) {
    uint8_t mac[6], frame[1514];
    virtio_net_get_mac(mac);
    size_t n = net_build_tcp(frame, sizeof(frame), mac, gw_mac, g_guest_ip, g_gw_ip,
                             local, port, seq, ack, flags, (const uint8_t *)data, len);
    return n && virtio_net_send(frame, n);
}

static const char *gateway_exchange(uint16_t port, const char *request, size_t len,
                                    char *reply, size_t capacity) {
    static uint16_t next_port = 49152U;
    static uint8_t frame[1600];
    static net_tcp_packet_t packet;
    uint8_t mac[6];
    uint16_t local = next_port++;
    uint32_t seq = (uint32_t)pit_ticks() + local;
    uint32_t ack = 0U;
    size_t used = 0U, received;
    bool connected = false;
    if (!next_port) next_port = 49152U;
    virtio_net_get_mac(mac);
    if (!resolve_gateway(mac)) return "gateway unreachable";
    if (!client_send(local, port, seq++, 0U, TCP_FLAG_SYN, NULL, 0U)) return "send failed";

    uint64_t start = pit_uptime_ms();
    while (pit_uptime_ms() - start < 30000U) {
        sched_yield();
        if (!virtio_net_poll_recv(frame, sizeof(frame), &received) ||
            !net_parse_tcp(frame, received, g_guest_ip, local, &packet) ||
            packet.src_port != port || kmemcmp(packet.src_ip, g_gw_ip, 4U)) continue;
        if (packet.flags & TCP_FLAG_RST) return "connection reset";
        if (!(packet.flags & TCP_FLAG_ACK) || packet.ack != seq) continue;
        if (!connected) {
            if (!(packet.flags & TCP_FLAG_SYN)) continue;
            ack = packet.seq + 1U;
            if (!client_send(local, port, seq, ack, TCP_FLAG_ACK | TCP_FLAG_PSH,
                             request, len)) return "request send failed";
            seq += (uint32_t)len;
            connected = true;
            continue;
        }
        if (!packet.payload_len && !(packet.flags & TCP_FLAG_FIN)) continue;
        /* Only consume contiguous bytes. Re-ACK gaps and duplicate segments. */
        if (packet.seq == ack) {
            if (packet.payload_len >= capacity - used) {
                client_send(local, port, seq, ack, TCP_FLAG_RST | TCP_FLAG_ACK, NULL, 0U);
                return "reply too large";
            }
            kmemcpy(reply + used, packet.payload, packet.payload_len);
            used += packet.payload_len;
            ack += (uint32_t)packet.payload_len;
            if (packet.flags & TCP_FLAG_FIN) {
                reply[used] = 0;
                client_send(local, port, seq, ack + 1U, TCP_FLAG_FIN | TCP_FLAG_ACK, NULL, 0U);
                return NULL;
            }
        }
        if (!client_send(local, port, seq, ack, TCP_FLAG_ACK, NULL, 0U)) return "ACK failed";
    }
    client_send(local, port, seq, ack, TCP_FLAG_RST | TCP_FLAG_ACK, NULL, 0U);
    return "timeout";
}

const char *net_gateway_request(uint16_t port, const char *request, size_t len,
                                char *reply, size_t capacity) {
    if (!virtio_net_ready() || g_net_sync_busy) return "network unavailable";
    g_net_sync_busy = true;
    const char *error = gateway_exchange(port, request, len, reply, capacity);
    g_net_sync_busy = false;
    return error;
}

bool net_ping_gateway(uint16_t seq, uint64_t *out_rtt_ms) {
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

    if (!resolve_gateway(my_mac)) {
        g_net_sync_busy = false;
        return false;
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
