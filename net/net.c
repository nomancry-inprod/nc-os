#include "ncos.h"

/*
 * NC-OS Bare-Metal Ethernet + ARP + IPv4 + ICMP Echo Stack
 * Guest IP: 10.0.2.15, QEMU SLIRP Gateway IP: 10.0.2.2
 */


static uint16_t be16(uint16_t v) {
    return (uint16_t)((v >> 8) | (v << 8));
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

size_t net_build_arp_request(uint8_t *out, size_t cap,
                             const uint8_t src_mac[6],
                             const uint8_t src_ip[4],
                             const uint8_t target_ip[4]) {
    if (!out || cap < 42U || !src_mac || !src_ip || !target_ip) {
        return 0U;
    }
    kmemset(out, 0, 42U);
    /* Ethernet header (14 bytes) */
    kmemset(out + 0, 0xFF, 6U);       /* Broadcast dst MAC */
    kmemcpy(out + 6, src_mac, 6U);
    out[12] = 0x08U; out[13] = 0x06U; /* EtherType ARP */

    /* ARP payload (28 bytes) */
    out[14] = 0x00U; out[15] = 0x01U; /* HTYPE Ethernet */
    out[16] = 0x08U; out[17] = 0x00U; /* PTYPE IPv4 */
    out[18] = 6U;    out[19] = 4U;    /* HLEN=6, PLEN=4 */
    out[20] = 0x00U; out[21] = 0x01U; /* OPER Request */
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
        return false; /* Not ARP reply */
    }
    if (kmemcmp(frame + 28, expected_ip, 4U) != 0) {
        return false;
    }
    kmemcpy(out_mac, frame + 22, 6U);
    return true;
}

size_t net_build_icmp_echo(uint8_t *out, size_t cap,
                           const uint8_t src_mac[6], const uint8_t dst_mac[6],
                           const uint8_t src_ip[4], const uint8_t dst_ip[4],
                           uint16_t id, uint16_t seq) {
    uint16_t csum;
    uint16_t id_be  = be16(id);
    uint16_t seq_be = be16(seq);
    static const char payload[16] = "NCOS-PING-V0.4!";
    size_t icmp_len = 8U + sizeof(payload);
    size_t ip_len   = 20U + icmp_len;
    size_t total    = 14U + ip_len;

    if (!out || cap < total || !src_mac || !dst_mac || !src_ip || !dst_ip) {
        return 0U;
    }
    kmemset(out, 0, total);

    /* Ethernet header */
    kmemcpy(out + 0, dst_mac, 6U);
    kmemcpy(out + 6, src_mac, 6U);
    out[12] = 0x08U; out[13] = 0x00U; /* IPv4 */

    /* IPv4 header (20 bytes) */
    out[14] = 0x45U;
    out[15] = 0x00U;
    out[16] = (uint8_t)((ip_len >> 8) & 0xFFU);
    out[17] = (uint8_t)(ip_len & 0xFFU);
    out[18] = (uint8_t)((seq >> 8) & 0xFFU);
    out[19] = (uint8_t)(seq & 0xFFU);
    out[20] = 0x00U; out[21] = 0x00U;
    out[22] = 64U;                    /* TTL */
    out[23] = 1U;                     /* Protocol ICMP */
    kmemcpy(out + 26, src_ip, 4U);
    kmemcpy(out + 30, dst_ip, 4U);
    csum = net_checksum16(out + 14, 20U);
    out[24] = (uint8_t)((csum >> 8) & 0xFFU);
    out[25] = (uint8_t)(csum & 0xFFU);

    /* ICMP Echo Request */
    out[34] = 8U; /* Type: Echo Request */
    out[35] = 0U; /* Code: 0 */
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
        return false; /* Not IPv4 ICMP */
    }
    if (frame[34] != 0U || frame[35] != 0U) {
        return false; /* Not Echo Reply */
    }
    if (kmemcmp(frame + 38, &id_be, 2U) != 0 || kmemcmp(frame + 40, &seq_be, 2U) != 0) {
        return false;
    }
    return true;
}

#ifndef NCOS_HOST_TEST

static const uint8_t g_guest_ip[4] = { 10U, 0U, 2U, 15U };
static const uint8_t g_gw_ip[4]    = { 10U, 0U, 2U, 2U };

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
    virtio_net_get_mac(my_mac);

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

    start_ms = pit_uptime_ms();
    tx_len = net_build_icmp_echo(tx, sizeof(tx), my_mac, gw_mac, g_guest_ip, g_gw_ip, 0x4E43U, seq);
    if (!virtio_net_send(tx, tx_len)) {
        return false;
    }

    while (pit_uptime_ms() - start_ms < 2000U) {
        if (virtio_net_poll_recv(rx, sizeof(rx), &rx_len)) {
            if (net_parse_icmp_reply(rx, rx_len, 0x4E43U, seq)) {
                if (out_rtt_ms) {
                    *out_rtt_ms = pit_uptime_ms() - start_ms;
                }
                return true;
            }
        }
        sched_yield();
    }
    return false;
}

#endif /* NCOS_HOST_TEST */
