#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "ncos.h"
#include "ncfs2.h"
#include "q16.h"

static void test_kstring_and_crc32(void) {
    uint64_t v = 0;
    char buf[32];
    uint32_t c1;
    uint32_t c2;

    assert(kstrlen("nc-os") == 5U);
    assert(kstrcmp("abc", "abc") == 0);
    assert(kstrcmp("abc", "abd") < 0);
    assert(kparse_u64("12345", &v) && v == 12345U);
    assert(!kparse_u64("12x", &v));
    assert(!kparse_u64("", &v));
    ku64_to_str(42U, buf, sizeof(buf));
    assert(kstrcmp(buf, "42") == 0);
    ki64_to_str(-99, buf, sizeof(buf));
    assert(kstrcmp(buf, "-99") == 0);
    khex_to_str(0xBEEFU, buf, sizeof(buf));
    assert(kstrcmp(buf, "0xBEEF") == 0);

    c1 = kcrc32("123456789", 9U);
    assert(c1 == 0xCBF43926U); /* Standard IEEE 802.3 CRC32 check vector */
    c2 = kcrc32("123456780", 9U);
    assert(c2 != c1);
}

static void test_pmm(void) {
    void *p1;
    void *p2;
    pmm_stats_t st;
    int stack_dummy = 0;

    pmm_init();
    p1 = pmm_alloc_page();
    p2 = pmm_alloc_page();
    assert(p1 != NULL && p2 != NULL && p1 != p2);
    assert(((uintptr_t)p1 & 0xFFFU) == 0U);
    assert(((uintptr_t)p2 & 0xFFFU) == 0U);

    assert(pmm_free_page(p1));
    assert(!pmm_free_page(p1));                          /* Negative: double free */
    assert(!pmm_free_page((uint8_t *)p2 + 16U));         /* Negative: unaligned */
    assert(!pmm_free_page(&stack_dummy));                /* Negative: foreign ptr */
    assert(pmm_free_page(p2));

    pmm_get_stats(&st);
    assert(st.used_pages == 0U);
    assert(st.free_pages == PMM_NUM_PAGES);
    assert(st.bad_frees >= 3U);

    /* Per-process 4-level VMM / CR3 isolation positive + negative + 0-leak test */
    {
        vmm_space_t sp;
        uint64_t phys = 0U;
        assert(!vmm_create_user_space(0x12345ULL, 16384U, &sp)); /* Negative: unaligned */
        assert(!vmm_create_user_space(0x200000ULL, 0U, &sp));    /* Negative: 0 size */
        assert(vmm_create_user_space(0x200000ULL, 16384U, &sp));
        assert(sp.cr3 != 0U && sp.num_pages == 4U);
        assert(vmm_translate(&sp, VMM_USER_VADDR + 0x123ULL, &phys) && phys == 0x200123ULL);
        assert(vmm_translate(&sp, VMM_USER_VADDR + 0x3FFFULL, &phys) && phys == 0x203FFFULL);
        assert(!vmm_translate(&sp, VMM_USER_VADDR + 0x4000ULL, &phys)); /* Negative: unmapped page */
        assert(!vmm_translate(&sp, 0x80000000ULL, &phys));              /* Negative: unmapped PDPT */
        vmm_destroy_user_space(&sp);
        pmm_get_stats(&st);
        assert(st.used_pages == 0U); /* Zero leaked page-table frames */
    }
}

static void test_kheap(void) {
    void *a;
    void *b;
    kheap_stats_t st;
    int stack_dummy = 123;

    kheap_init();
    a = kmalloc(256U);
    b = kcalloc(32U, 16U);
    assert(a != NULL && b != NULL);
    assert(kheap_verify());

    assert(kfree(a));
    assert(!kfree(a));
    assert(!kfree(NULL));
    assert(!kfree(&stack_dummy));
    assert(kfree(b));

    assert(kmalloc(0U) == NULL);
    assert(kmalloc(KHEAP_SIZE + 1U) == NULL);
    assert(kcalloc(SIZE_MAX, 2U) == NULL);

    kheap_get_stats(&st);
    assert(st.used_bytes == 0U);
    assert(st.bad_frees >= 3U);
    assert(kheap_verify());
}

static void test_ipc(void) {
    ipc_msg_t m;
    ipc_stats_t st;

    ipc_init();
    assert(ipc_send(1U, 2U, 42U, "agent_ready"));
    assert(!ipc_send(1U, 2U, 1U, "")); /* Negative: empty payload */
    assert(!ipc_recv(99U, &m));        /* Negative: wrong dst_pid */
    assert(ipc_recv(2U, &m));
    assert(m.src_pid == 1U && m.dst_pid == 2U && m.tag == 42U);
    assert(kstrcmp(m.payload, "agent_ready") == 0);
    assert(!ipc_recv(2U, &m));

    ipc_get_stats(&st);
    assert(st.queued == 0U && st.sent_total == 1U && st.recv_total == 1U);
}

static void test_ramfs(void) {
    char buf[128];
    size_t len = 0;

    ramfs_init();
    assert(ramfs_read("/etc/motd", buf, sizeof(buf), &len));
    assert(len > 10U);

    assert(ramfs_write("/notes/a.txt", "ncos_data", 9U, false));
    assert(ramfs_read("/notes/a.txt", buf, sizeof(buf), &len));
    assert(len == 9U && kstrcmp(buf, "ncos_data") == 0);

    assert(!ramfs_write("relative.txt", "x", 1U, false));
    assert(!ramfs_write("/bad/../path", "x", 1U, false));
    assert(!ramfs_write("/etc/motd", "overwrite", 9U, false));
    assert(!ramfs_delete("/etc/motd"));
    assert(!ramfs_read("/does/not/exist", buf, sizeof(buf), &len));

    assert(ramfs_delete("/notes/a.txt"));
    assert(!ramfs_delete("/notes/a.txt"));
}

static void test_q16_ai_and_persistence(void) {
    ai_infer_result_t res;
    ai_reflex_state_t rfx;
    ai_attn_result_t  ar;
    size_t blob_sz;
    uint8_t *blob;
    size_t out_len = 0;
    q16_t row_sum = 0;
    size_t i;

    assert(q16_mul(q16_from_int(5), q16_from_int(-3)) == q16_from_int(-15));
    assert(q16_add(Q16_MAX, Q16_ONE) == Q16_MAX);
    assert(q16_sub(Q16_MIN, Q16_ONE) == Q16_MIN);
    assert(q16_div(Q16_ONE, 0) == Q16_MAX);
    assert(q16_div(-Q16_ONE, 0) == Q16_MIN);

    ai_init();
    assert(ai_classify("memory ram heap leak", &res));
    assert(res.intent == INTENT_MEM_DIAG);

    /* Online learning + CRC32 serialization round-trip */
    assert(ai_train_sample(INTENT_FS_HELP, "nvme superblock mount", 12U));
    assert(ai_classify("nvme superblock mount", &res));
    assert(res.intent == INTENT_FS_HELP);

    blob_sz = ai_serialize_size();
    blob = (uint8_t *)malloc(blob_sz);
    assert(blob != NULL);
    assert(ai_serialize(blob, blob_sz, &out_len) && out_len == blob_sz);

    /* Reset AI, restore from blob, verify learned phrase survives */
    ai_init();
    assert(ai_deserialize(blob, blob_sz));
    assert(ai_classify("nvme superblock mount", &res));
    assert(res.intent == INTENT_FS_HELP);

    /* Negative: corrupt 1 byte -> CRC32 must reject! */
    blob[blob_sz - 1U] ^= 0x55U;
    assert(!ai_deserialize(blob, blob_sz));
    free(blob);

    /* Self-Attention positive + softmax sum-to-1 invariant + negative empty */
    ai_attn_init();
    assert(ai_attn_forward("bare metal neural kernel", &ar));
    assert(ar.num_tokens == 4U);
    for (i = 0; i < ar.num_tokens; i++) {
        assert(ar.weights_q16[0][i] > 0);
        row_sum = q16_add(row_sum, ar.weights_q16[0][i]);
    }
    /* Row softmax sum must be ~1.0 (within +/- 0.01 in Q16.16) */
    assert(row_sum >= Q16_ONE - 655 && row_sum <= Q16_ONE + 655);
    assert(!ai_attn_forward("", &ar));
    assert(!ai_attn_forward("   ", &ar));

    /* Reflex controller */
    ai_reflex_update(1024U * 100U, 1024U * 2048U, 2U, 16U, &rfx);
    assert(rfx.level == REFLEX_NOMINAL);
    for (i = 0; i < 6U; i++) {
        ai_reflex_update(1024U * 2000U, 1024U * 2048U, 16U, 16U, &rfx);
    }
    assert(rfx.level == REFLEX_CRITICAL);
}


static uint8_t g_mock_disk[256][512];
static bool mock_read(uint64_t sec, uint8_t out[512]) {
    if (sec >= 256U) return false;
    kmemcpy(out, g_mock_disk[sec], 512U);
    return true;
}
static bool mock_write(uint64_t sec, const uint8_t in[512]) {
    if (sec >= 256U) return false;
    kmemcpy(g_mock_disk[sec], in, 512U);
    return true;
}

static void test_ncfs_and_vec_mem(void) {
    ncfs_blk_ops_t ops;
    uint8_t buf[64];
    size_t len = 0;
    ai_mem_hit_t hit;

    kmemset(g_mock_disk, 0, sizeof(g_mock_disk));
    ops.read_sector  = mock_read;
    ops.write_sector = mock_write;
    ncfs_bind_ops(ops);

    assert(!ncfs_mount()); /* Negative: unformatted disk */
    assert(ncfs_format());
    assert(ncfs_write("cfg.ini", (const uint8_t *)"mode=auto", 9U));
    assert(!ncfs_write("../evil", (const uint8_t *)"x", 1U)); /* Negative: traversal */

    /* Simulate cold reboot remount */
    ncfs_bind_ops(ops);
    assert(ncfs_mount());
    assert(ncfs_read("cfg.ini", buf, sizeof(buf), &len));
    assert(len == 9U && kmemcmp(buf, "mode=auto", 9U) == 0);

    /* Negative: corrupt data sector -> CRC32 must detect bit-rot */
    g_mock_disk[68][0] ^= 0xFFU;
    assert(!ncfs_read("cfg.ini", buf, sizeof(buf), &len));

    /* Vector associative memory (RAG) */
    ai_mem_init();
    assert(ai_mem_remember("ncos runs bare metal x86_64 kernel"));
    assert(ai_mem_remember("virtio block driver persists neural weights"));
    assert(!ai_mem_remember(""));
    assert(ai_mem_recall("persists neural weights", &hit));
    assert(kstrcmp(hit.text, "virtio block driver persists neural weights") == 0);

    /* Vector memory CRC32 serialization round-trip + corruption check */
    {
        size_t msz = ai_mem_serialize_size();
        uint8_t *mblob = (uint8_t *)malloc(msz);
        size_t mlen = 0U;
        assert(mblob != NULL);
        assert(ai_mem_serialize(mblob, msz, &mlen) && mlen == msz);
        ai_mem_init();
        assert(ai_mem_count() == 0U);
        assert(ai_mem_deserialize(mblob, msz));
        assert(ai_mem_count() == 2U);
        assert(ai_mem_recall("persists neural weights", &hit));
        assert(kstrcmp(hit.text, "virtio block driver persists neural weights") == 0);
        mblob[msz - 1U] ^= 0xAAU; /* Negative: bit-rot must fail CRC32 */
        assert(!ai_mem_deserialize(mblob, msz));
        free(mblob);
    }
}


static void test_elf64_and_net(void) {
    uint8_t elf[512];
    size_t elen;
    uint64_t entry = 0U;
    uint8_t pkt[128];
    uint8_t mac_a[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
    uint8_t mac_b[6] = { 0x52, 0x55, 0x0A, 0x00, 0x02, 0x02 };
    uint8_t ip_a[4]  = { 10, 0, 2, 15 };
    uint8_t ip_b[4]  = { 10, 0, 2, 2 };
    uint8_t parsed_mac[6];
    size_t plen;

    elen = elf64_build_ring3_demo(elf, sizeof(elf));
    assert(elen > 120U);
    assert(elf64_load_into_arena(elf, elen, &entry));
    assert(entry == VMM_USER_VADDR);

    /* Negative ELF64 tests: corrupt magic & truncated image */
    elf[0] = 0x00U;
    assert(!elf64_load_into_arena(elf, elen, &entry));
    assert(!elf64_load_into_arena(elf, 16U, &entry));

    /* Second Ring-3 probe ELF64 binary */
    elen = elf64_build_ring3_probe(elf, sizeof(elf));
    assert(elen > 120U);
    assert(elf64_load_into_arena(elf, elen, &entry));
    assert(entry == VMM_USER_VADDR);

    /* 2-Head Q16.16 Transformer Block positive + softmax-sum-to-1 + negative */
    {
        ai_xform_result_t xr;
        size_t h;
        size_t j;
        assert(ai_transformer_forward("bare metal neural kernel", &xr));
        assert(xr.num_tokens == 4U);
        for (h = 0; h < ATTN_HEADS; h++) {
            q16_t rsum = 0;
            for (j = 0; j < xr.num_tokens; j++) {
                assert(xr.head_weights_q16[h][0][j] > 0);
                rsum = q16_add(rsum, xr.head_weights_q16[h][0][j]);
            }
            assert(rsum >= Q16_ONE - 655 && rsum <= Q16_ONE + 655);
        }
        assert(!ai_transformer_forward("", &xr));
        assert(!ai_transformer_forward("   ", &xr));
    }

    /* Network packet builders & parsers */
    plen = net_build_arp_request(pkt, sizeof(pkt), mac_a, ip_a, ip_b);
    assert(plen == 42U);
    assert(!net_parse_arp_reply(pkt, plen, ip_b, parsed_mac)); /* Request is not Reply */

    /* Turn into synthetic ARP reply and verify parser */
    pkt[21] = 0x02U;
    kmemcpy(pkt + 22, mac_b, 6U);
    kmemcpy(pkt + 28, ip_b, 4U);
    assert(net_parse_arp_reply(pkt, plen, ip_b, parsed_mac));
    assert(kmemcmp(parsed_mac, mac_b, 6U) == 0);

    plen = net_build_icmp_echo(pkt, sizeof(pkt), mac_a, mac_b, ip_a, ip_b, 0x4E43U, 7U);
    assert(plen == 58U);
    assert(!net_parse_icmp_reply(pkt, plen, 0x4E43U, 7U)); /* Echo Request != Reply */
    pkt[34] = 0U; /* Flip to Echo Reply */
    assert(net_parse_icmp_reply(pkt, plen, 0x4E43U, 7U));
    assert(!net_parse_icmp_reply(pkt, 20U, 0x4E43U, 7U)); /* Negative: truncated */

    /* ARP responder + UDP build/parse (positive + negative) */
    {
        uint8_t s_mac[6];
        uint8_t s_ip[4];
        uint8_t rep[64];
        uint8_t ubuf[256];
        net_udp_packet_t upkt;
        char rpc_resp[256];
        size_t rlen;

        plen = net_build_arp_request(pkt, sizeof(pkt), mac_b, ip_b, ip_a);
        assert(plen == 42U);
        assert(net_is_arp_request_for(pkt, plen, ip_a, s_mac, s_ip));
        assert(kmemcmp(s_mac, mac_b, 6U) == 0 && kmemcmp(s_ip, ip_b, 4U) == 0);
        assert(!net_is_arp_request_for(pkt, plen, ip_b, s_mac, s_ip));

        rlen = net_build_arp_reply(rep, sizeof(rep), mac_a, ip_a, s_mac, s_ip);
        assert(rlen == 42U);
        assert(net_parse_arp_reply(rep, rlen, ip_a, parsed_mac));
        assert(kmemcmp(parsed_mac, mac_a, 6U) == 0);

        plen = net_build_udp(ubuf, sizeof(ubuf), mac_b, mac_a, ip_b, ip_a,
                             54321U, NET_RPC_PORT, (const uint8_t *)"PING", 4U);
        assert(plen == 46U);
        assert(net_parse_udp(ubuf, plen, ip_a, NET_RPC_PORT, &upkt));
        assert(upkt.src_port == 54321U && upkt.payload_len == 4U);
        assert(kstrcmp((const char *)upkt.payload, "PING") == 0);

        /* Negative UDP checks: wrong port, wrong IP, truncated frame */
        assert(!net_parse_udp(ubuf, plen, ip_a, 9001U, &upkt));
        assert(!net_parse_udp(ubuf, plen, ip_b, NET_RPC_PORT, &upkt));
        assert(!net_parse_udp(ubuf, 40U, ip_a, NET_RPC_PORT, &upkt));

        /* AI-RPC command handler checks */
        assert(net_rpc_handle_command("PING", rpc_resp, sizeof(rpc_resp)) > 0U);
        assert(kstrncmp(rpc_resp, "PONG NC-OS v0.28.0", 18U) == 0);

        assert(net_rpc_handle_command("ASK check memory heap", rpc_resp, sizeof(rpc_resp)) > 0U);
        assert(kstrncmp(rpc_resp, "INTENT=MEM_DIAG", 15U) == 0);

        assert(net_rpc_handle_command("REMEMBER udp rpc test fact", rpc_resp, sizeof(rpc_resp)) > 0U);
        assert(kstrncmp(rpc_resp, "STORED count=", 13U) == 0);

        assert(net_rpc_handle_command("RECALL udp rpc test", rpc_resp, sizeof(rpc_resp)) > 0U);
        assert(kstrncmp(rpc_resp, "FACT=udp rpc test fact", 22U) == 0);

        assert(net_rpc_handle_command("ATTN bare metal kernel", rpc_resp, sizeof(rpc_resp)) > 0U);
        assert(kstrncmp(rpc_resp, "TOP_FOCUS=", 10U) == 0);
        assert(net_rpc_handle_command("XFORM bare metal kernel", rpc_resp, sizeof(rpc_resp)) > 0U);
        assert(kstrncmp(rpc_resp, "HEADS=2 H0=", 11U) == 0);

        assert(net_rpc_handle_command("STATUS", rpc_resp, sizeof(rpc_resp)) > 0U);
        assert(kstrncmp(rpc_resp, "NC-OS v0.28.0", 13U) == 0);

        assert(net_rpc_handle_command("BOGUS_CMD", rpc_resp, sizeof(rpc_resp)) > 0U);
        assert(kstrncmp(rpc_resp, "ERR unknown", 11U) == 0);

        /* RFC 793 TCP build/parse + HTTP/1.0 JSON API tests (positive + negative) */
        {
            uint8_t tbuf[256];
            net_tcp_packet_t tpkt;
            char hresp[640];
            size_t tlen;

            tlen = net_build_tcp(tbuf, sizeof(tbuf), mac_b, mac_a, ip_b, ip_a,
                                 49152U, NET_HTTP_PORT, 1000U, 0U, TCP_FLAG_SYN, NULL, 0U);
            assert(tlen == 54U);
            assert(net_parse_tcp(tbuf, tlen, ip_a, NET_HTTP_PORT, &tpkt));
            assert(tpkt.src_port == 49152U && tpkt.seq == 1000U && tpkt.flags == TCP_FLAG_SYN);

            tlen = net_build_tcp(tbuf, sizeof(tbuf), mac_b, mac_a, ip_b, ip_a,
                                 49152U, NET_HTTP_PORT, 1001U, 2001U,
                                 (uint8_t)(TCP_FLAG_PSH | TCP_FLAG_ACK),
                                 (const uint8_t *)"GET /status HTTP/1.0\r\n\r\n", 24U);
            assert(tlen == 78U);
            assert(net_parse_tcp(tbuf, tlen, ip_a, NET_HTTP_PORT, &tpkt));
            assert(tpkt.payload_len == 24U);
            assert(!net_parse_tcp(tbuf, tlen, ip_a, 8081U, &tpkt));  /* Negative: wrong port */
            assert(!net_parse_tcp(tbuf, tlen, ip_b, NET_HTTP_PORT, &tpkt)); /* Negative: wrong IP */
            assert(!net_parse_tcp(tbuf, 40U, ip_a, NET_HTTP_PORT, &tpkt));  /* Negative: truncated */

            assert(net_http_handle_request("GET /status HTTP/1.0\r\n\r\n", hresp, sizeof(hresp)) > 0U);
            assert(kstrncmp(hresp, "HTTP/1.0 200 OK", 15U) == 0);
            assert(net_http_handle_request("GET /ask?q=check+memory+heap HTTP/1.0\r\n\r\n", hresp, sizeof(hresp)) > 0U);
            assert(kstrncmp(hresp, "HTTP/1.0 200 OK", 15U) == 0);
            assert(net_http_handle_request("GET /recall?q=udp+rpc+test HTTP/1.0\r\n\r\n", hresp, sizeof(hresp)) > 0U);
            assert(kstrncmp(hresp, "HTTP/1.0 200 OK", 15U) == 0);
            assert(net_http_handle_request("GET /xform?q=bare+metal+kernel HTTP/1.0\r\n\r\n", hresp, sizeof(hresp)) > 0U);
            assert(kstrncmp(hresp, "HTTP/1.0 200 OK", 15U) == 0);
            assert(net_http_handle_request("GET /nope HTTP/1.0\r\n\r\n", hresp, sizeof(hresp)) > 0U);
            assert(kstrncmp(hresp, "HTTP/1.0 404 Not Found", 22U) == 0);
            assert(net_http_handle_request("DELETE /status HTTP/1.0\r\n\r\n", hresp, sizeof(hresp)) > 0U);
            assert(kstrncmp(hresp, "HTTP/1.0 405 Method", 19U) == 0);
        }
    }
}


static void test_wx_and_posix_fd(void) {
    vmm_space_t sp;
    uint64_t flags = 0U;
    uint8_t elf[512];
    size_t elen;
    uint64_t entry = 0U;
    int64_t fd;
    char rbuf[64];
    int64_t n;

    /* 1. W^X + NX PTE flags verification */
    pmm_init();
    assert(vmm_create_user_space(0x200000ULL, 16384U, &sp));
    assert(vmm_page_flags(&sp, VMM_USER_VADDR, &flags));
    assert((flags & VMM_PTE_PRESENT) != 0U);
    assert((flags & VMM_PTE_USER) != 0U);
    assert((flags & VMM_PTE_WRITABLE) == 0U); /* Page 0 MUST be Read-Only! */
    assert((flags & VMM_PTE_NX) == 0U);       /* Page 0 MUST be Executable! */

    assert(vmm_page_flags(&sp, VMM_USER_VADDR + 4096ULL, &flags));
    assert((flags & VMM_PTE_PRESENT) != 0U);
    assert((flags & VMM_PTE_USER) != 0U);
    assert((flags & VMM_PTE_WRITABLE) != 0U); /* Page 1 MUST be Writable! */
    assert((flags & VMM_PTE_NX) != 0U);       /* Page 1 MUST be No-Execute! */
    vmm_destroy_user_space(&sp);

    /* 2. Ring-3 user-pointer bounds validator (positive + negative) */
    assert(vmm_is_user_range(VMM_USER_VADDR, 64U, false));          /* Read RO page 0 OK */
    assert(!vmm_is_user_range(VMM_USER_VADDR, 64U, true));          /* Write RO page 0 REJECTED */
    assert(vmm_is_user_range(VMM_USER_VADDR + 4096ULL, 64U, true)); /* Write RW page 1 OK */
    assert(!vmm_is_user_range(0x00100000ULL, 16U, false));          /* Kernel addr REJECTED */
    assert(!vmm_is_user_range(0x00100000ULL, 16U, true));           /* Kernel addr REJECTED */
    assert(!vmm_is_user_range(VMM_USER_VADDR + 16380ULL, 16U, true)); /* Overflow REJECTED */

    /* 3. Ring-3 fault & fsio ELF64 builders */
    elen = elf64_build_ring3_fault(elf, sizeof(elf));
    assert(elen > 120U && elf64_load_into_arena(elf, elen, &entry) && entry == VMM_USER_VADDR);
    elen = elf64_build_ring3_fsio(elf, sizeof(elf));
    assert(elen > 250U && elf64_load_into_arena(elf, elen, &entry) && entry == VMM_USER_VADDR);

    /* 4. POSIX FD table positive + negative tests (RamFS + NCFS + stdout) */
    ramfs_init();
    fd_reset_table();
    assert(fd_open_count() == 0U);
    assert(fd_open("/tmp/missing.txt", FD_O_RDONLY) == -1);
    assert(fd_open("relative.txt", FD_O_RDONLY) == -1);

    fd = fd_open("/tmp/posix.txt", FD_O_WRONLY | FD_O_CREAT | FD_O_TRUNC);
    assert(fd >= 3);
    assert(fd_open_count() == 1U);
    assert(fd_write((int)fd, "hello-fd", 8U) == 8);
    assert(fd_close((int)fd) == 0);
    assert(fd_open_count() == 0U);
    assert(fd_close((int)fd) == -1); /* Double close fails */

    fd = fd_open("/tmp/posix.txt", FD_O_RDONLY);
    assert(fd >= 3);
    assert(fd_write((int)fd, "nope", 4U) == -1); /* Write to O_RDONLY fails */
    kmemset(rbuf, 0, sizeof(rbuf));
    n = fd_read((int)fd, rbuf, sizeof(rbuf) - 1U);
    assert(n == 8 && kstrcmp(rbuf, "hello-fd") == 0);
    assert(fd_read((int)fd, rbuf, sizeof(rbuf)) == 0); /* EOF */
    assert(fd_close((int)fd) == 0);

    /* stdout fd=1 */
    assert(fd_write(1, "STDOUT_OK", 9U) == 9);
    assert(kstrcmp(fd_host_stdout_buf(), "STDOUT_OK") == 0);

    /* Invalid FDs */
    assert(fd_read(-1, rbuf, 4U) == -1);
    assert(fd_read(99, rbuf, 4U) == -1);
    assert(fd_write(0, "x", 1U) == -1);

    /* NCFS backend via ncfs:<name> */
    assert(ncfs_is_mounted());
    fd = fd_open("ncfs:fd_disk.txt", FD_O_WRONLY | FD_O_CREAT | FD_O_TRUNC);
    assert(fd >= 3);
    assert(fd_write((int)fd, "NCFS_FD_OK", 10U) == 10);
    assert(fd_close((int)fd) == 0);
    fd = fd_open("ncfs:fd_disk.txt", FD_O_RDONLY);
    assert(fd >= 3);
    kmemset(rbuf, 0, sizeof(rbuf));
    assert(fd_read((int)fd, rbuf, 32U) == 10 && kstrcmp(rbuf, "NCFS_FD_OK") == 0);
    assert(fd_close((int)fd) == 0);
    assert(fd_open_count() == 0U);

    /* 5. Demand Paging (SYS_BRK + lazy #PF) & Multi-Process Per-Page VMM (positive + negative) */
    {
        pmm_stats_t s0, s1;
        void *pages[VMM_MAX_BASE_PAGES];
        vmm_space_t msp;
        uint64_t phys = 0U;
        size_t i;

        pmm_get_stats(&s0);
        for (i = 0U; i < VMM_MAX_BASE_PAGES; i++) {
            pages[i] = pmm_alloc_page();
            assert(pages[i] != NULL);
        }
        elen = elf64_build_ring3_spin(elf, sizeof(elf), 101U);
        assert(elen > 120U && elf64_load_into_pages(elf, elen, pages, VMM_MAX_BASE_PAGES, &entry));
        assert(entry == VMM_USER_VADDR);
        assert(vmm_create_user_space_pages(pages, VMM_MAX_BASE_PAGES, true, &msp));

        /* SYS_BRK lazy reservation */
        assert(vmm_brk(&msp, 0U) == VMM_USER_VADDR + 0x4000ULL);
        assert(vmm_brk(&msp, VMM_USER_VADDR + 0x6000ULL) == VMM_USER_VADDR + 0x6000ULL);
        assert(!vmm_translate(&msp, VMM_USER_VADDR + 0x4000ULL, &phys)); /* Not mapped yet! */

        /* Negative #PF: present fault (err=0x7 W^X) or out-of-brk address MUST NOT be demand-mapped */
        assert(!vmm_handle_demand_pf(&msp, VMM_USER_VADDR + 0x4000ULL, 0x7U));
        assert(!vmm_handle_demand_pf(&msp, VMM_USER_VADDR + 0x7000ULL, 0x6U));

        /* Positive #PF: Not-Present fault inside [brk_base, brk_curr) maps fresh PMM page */
        assert(vmm_handle_demand_pf(&msp, VMM_USER_VADDR + 0x4010ULL, 0x6U));
        assert(vmm_handle_demand_pf(&msp, VMM_USER_VADDR + 0x5000ULL, 0x6U));
        assert(msp.demand_pages == 2U);
        assert(vmm_translate(&msp, VMM_USER_VADDR + 0x4010ULL, &phys));
        assert(vmm_translate(&msp, VMM_USER_VADDR + 0x5000ULL, &phys));
        assert(vmm_is_user_range_space(&msp, VMM_USER_VADDR + 0x4000ULL, 64U, true));

        /* Destroy frees base pages + page tables + demand-paged frames with ZERO PMM leaks! */
        vmm_destroy_user_space(&msp);
        pmm_get_stats(&s1);
        assert(s1.used_pages == s0.used_pages);

        /* Ring-3 brk ELF builder sanity */
        elen = elf64_build_ring3_brk(elf, sizeof(elf));
        assert(elen > 200U && elf64_load_into_arena(elf, elen, &entry) && entry == VMM_USER_VADDR);
    }

    /* 6. POSIX Anonymous Pipes (fd_pipe, EPIPE, EOF, auto-reclaim) & RamFS directories */
    {
        int32_t pfds[2] = { -1, -1 };
        char pbuf[64];

        fd_reset_table();
        assert(fd_pipe_active_count() == 0U);
        assert(fd_pipe(pfds) == 0);
        assert(pfds[0] >= 3 && pfds[1] >= 3 && pfds[0] != pfds[1]);
        assert(fd_pipe_active_count() == 1U);

        assert(fd_read(pfds[1], pbuf, 4U) == -1);
        assert(fd_write(pfds[0], "bad", 3U) == -1);

        assert(fd_write(pfds[1], "PIPE_IPC_DATA", 13U) == 13);
        assert(fd_close(pfds[1]) == 0);
        kmemset(pbuf, 0, sizeof(pbuf));
        assert(fd_read(pfds[0], pbuf, sizeof(pbuf) - 1U) == 13);
        assert(kstrcmp(pbuf, "PIPE_IPC_DATA") == 0);
        assert(fd_read(pfds[0], pbuf, 16U) == 0);
        assert(fd_close(pfds[0]) == 0);
        assert(fd_pipe_active_count() == 0U);

        assert(fd_pipe(pfds) == 0);
        assert(fd_close(pfds[0]) == 0);
        assert(fd_write(pfds[1], "x", 1U) == -32);
        assert(fd_close(pfds[1]) == 0);
        assert(fd_pipe_active_count() == 0U);

        ramfs_init();
        assert(ramfs_is_dir("/") && ramfs_is_dir("/etc") && ramfs_is_dir("/tmp") && ramfs_is_dir("/mnt/ncfs"));
        assert(ramfs_mkdir("/tmp/work"));
        assert(!ramfs_mkdir("/tmp/work"));
        assert(ramfs_is_dir("/tmp/work"));
        assert(!ramfs_write("/tmp/work", "no", 2U, false));
        assert(!ramfs_read("/tmp/work", pbuf, sizeof(pbuf), NULL));

        elen = elf64_build_ring3_pipe(elf, sizeof(elf));
        assert(elen > 200U && elf64_load_into_arena(elf, elen, &entry) && entry == VMM_USER_VADDR);
    }

    /* 7. HTTP/1.0 POST /remember, POST /train, GET /ui & 405/400 negative cases */
    {
        char hresp[1400];
        size_t hlen;
        ai_mem_hit_t hit;

        hlen = net_http_handle_request("GET /ui HTTP/1.0\r\nHost: localhost\r\n\r\n", hresp, sizeof(hresp));
        assert(hlen > 0U && strstr(hresp, "200 OK") != NULL);
        assert(strstr(hresp, "text/html") != NULL && strstr(hresp, "NC-OS v0.28.0") != NULL && strstr(hresp, "fetch('/exec'") != NULL);

        hlen = net_http_handle_request(
            "POST /remember HTTP/1.0\r\nContent-Length: 27\r\n\r\nhttp_post_fact_alpha_vector",
            hresp, sizeof(hresp));
        assert(hlen > 0U && strstr(hresp, "200 OK") != NULL && strstr(hresp, "\"stored\":true") != NULL);
        assert(ai_mem_recall("alpha vector", &hit) && strstr(hit.text, "http_post_fact_alpha_vector") != NULL);

        hlen = net_http_handle_request("POST /remember HTTP/1.0\r\nContent-Length: 0\r\n\r\n", hresp, sizeof(hresp));
        assert(hlen > 0U && strstr(hresp, "400 Bad Request") != NULL);

        hlen = net_http_handle_request(
            "POST /train HTTP/1.0\r\nContent-Length: 24\r\n\r\nMEM_DIAG http_heap_probe",
            hresp, sizeof(hresp));
        assert(hlen > 0U && strstr(hresp, "200 OK") != NULL && strstr(hresp, "\"trained\":true") != NULL);

        hlen = net_http_handle_request(
            "POST /train HTTP/1.0\r\nContent-Length: 11\r\n\r\nBAD_INTENT x",
            hresp, sizeof(hresp));
        assert(hlen > 0U && strstr(hresp, "400 Bad Request") != NULL);

        hlen = net_http_handle_request("DELETE /status HTTP/1.0\r\n\r\n", hresp, sizeof(hresp));
        assert(hlen > 0U && strstr(hresp, "405 Method Not Allowed") != NULL);
    }

    /* 8. Ring-3 User Stack argc/argv ABI & args/sleep ELF64 builders */
    {
        uint8_t stack_page[PMM_PAGE_SIZE];
        const char *argv_in[2] = { "args.elf", "hello_argv" };
        uint64_t rsp = 0U;
        uint64_t argv_va = 0U;
        uint64_t ptr0 = 0U;
        uint64_t ptr1 = 0U;
        uint64_t ptr2 = 1U;
        uint64_t base_va = VMM_USER_VADDR + 0x3000ULL;

        kmemset(stack_page, 0, sizeof(stack_page));
        assert(!elf64_setup_user_argv(NULL, base_va, 2, argv_in, &rsp, &argv_va));
        assert(!elf64_setup_user_argv(stack_page, base_va, -1, argv_in, &rsp, &argv_va));
        assert(elf64_setup_user_argv(stack_page, base_va, 2, argv_in, &rsp, &argv_va));
        assert((rsp & 0xFULL) == 0ULL && rsp < argv_va);
        kmemcpy(&ptr0, stack_page + (argv_va - base_va), 8U);
        kmemcpy(&ptr1, stack_page + (argv_va - base_va) + 8U, 8U);
        kmemcpy(&ptr2, stack_page + (argv_va - base_va) + 16U, 8U);
        assert(kstrcmp((const char *)(stack_page + (ptr0 - base_va)), "args.elf") == 0);
        assert(kstrcmp((const char *)(stack_page + (ptr1 - base_va)), "hello_argv") == 0);
        assert(ptr2 == 0ULL);

        elen = elf64_build_ring3_args(elf, sizeof(elf));
        assert(elen > 150U && elf64_load_into_arena(elf, elen, &entry) && entry == VMM_USER_VADDR);
        elen = elf64_build_ring3_sleep(elf, sizeof(elf));
        assert(elen > 180U && elf64_load_into_arena(elf, elen, &entry) && entry == VMM_USER_VADDR);

        /* Verify GCC-compiled userland ELF64 binaries embedded in /bin/ */
        {
            char ubin[4096];
            size_t ulen = 0U;
            ramfs_init();
            assert(ramfs_read("/bin/sysinfo.elf", ubin, sizeof(ubin), &ulen) && ulen > 256U);
            assert(elf64_load_into_arena((const uint8_t *)ubin, ulen, &entry) && entry == VMM_USER_VADDR);
            assert(ramfs_read("/bin/heapdemo.elf", ubin, sizeof(ubin), &ulen) && ulen > 256U);
            assert(elf64_load_into_arena((const uint8_t *)ubin, ulen, &entry) && entry == VMM_USER_VADDR);
            assert(ramfs_read("/bin/aiclient.elf", ubin, sizeof(ubin), &ulen) && ulen > 256U);
            assert(elf64_load_into_arena((const uint8_t *)ubin, ulen, &entry) && entry == VMM_USER_VADDR);
            assert(ramfs_read("/bin/worker.elf", ubin, sizeof(ubin), &ulen) && ulen > 256U);
            assert(elf64_load_into_arena((const uint8_t *)ubin, ulen, &entry) && entry == VMM_USER_VADDR);
            assert(ramfs_read("/bin/spawndemo.elf", ubin, sizeof(ubin), &ulen) && ulen > 256U);
            assert(elf64_load_into_arena((const uint8_t *)ubin, ulen, &entry) && entry == VMM_USER_VADDR);
            assert(ramfs_read("/bin/ugrep.elf", ubin, sizeof(ubin), &ulen) && ulen > 256U);
            assert(elf64_load_into_arena((const uint8_t *)ubin, ulen, &entry) && entry == VMM_USER_VADDR);
            assert(ramfs_read("/bin/uwc.elf", ubin, sizeof(ubin), &ulen) && ulen > 256U);
            assert(elf64_load_into_arena((const uint8_t *)ubin, ulen, &entry) && entry == VMM_USER_VADDR);
            assert(ramfs_read("/bin/uls.elf", ubin, sizeof(ubin), &ulen) && ulen > 256U);
            assert(elf64_load_into_arena((const uint8_t *)ubin, ulen, &entry) && entry == VMM_USER_VADDR);
            assert(ramfs_read("/bin/ucat.elf", ubin, sizeof(ubin), &ulen) && ulen > 256U);
            assert(elf64_load_into_arena((const uint8_t *)ubin, ulen, &entry) && entry == VMM_USER_VADDR);
        }

        /* 9. Ring-3 stdin (fd=0) buffer & fd_dup2 positive + negative tests */
        {
            int32_t pfds[2] = { -1, -1 };
            char dbuf[32];

            fd_reset_table();
            assert(fd_read(0, dbuf, 8U) == -1); /* inactive stdin fails */
            fd_set_stdin_buf("STDIN_PIPE_OK", 13U);
            kmemset(dbuf, 0, sizeof(dbuf));
            assert(fd_read(0, dbuf, sizeof(dbuf) - 1U) == 13 && kstrcmp(dbuf, "STDIN_PIPE_OK") == 0);
            assert(fd_read(0, dbuf, 8U) == 0); /* EOF */
            fd_clear_stdin();
            assert(fd_read(0, dbuf, 8U) == -1);

            /* fd_dup2 redirecting pipe -> fd 0 and fd 1 */
            assert(fd_dup2(-1, 0) == -1);
            assert(fd_dup2(10, 0) == -1);
            assert(fd_pipe(pfds) == 0);
            assert(fd_dup2(pfds[0], 0) == 0);
            assert(fd_dup2(pfds[1], 1) == 1);
            assert(fd_write(1, "DUP2_OK", 7U) == 7);
            kmemset(dbuf, 0, sizeof(dbuf));
            assert(fd_read(0, dbuf, sizeof(dbuf) - 1U) == 7 && kstrcmp(dbuf, "DUP2_OK") == 0);
            assert(fd_close(0) == 0 && fd_close(1) == 0);
            assert(fd_close(pfds[0]) == 0 && fd_close(pfds[1]) == 0);
            assert(fd_pipe_active_count() == 0U);

            /* 10. Per-process FD table isolation across PIDs + HTTP /ps & /ls */
            {
                int64_t f1, f2;
                char pbuf1[32], pbuf2[32];
                char hresp2[1280];
                size_t hl2;

                ramfs_init();
                fd_set_test_pid(10U);
                fd_reset_table();
                f1 = fd_open("/tmp/p10.txt", FD_O_WRONLY | FD_O_CREAT | FD_O_TRUNC);
                assert(f1 == 3 && fd_write((int)f1, "PID10_OK", 8U) == 8);

                fd_set_test_pid(20U);
                fd_reset_table();
                assert(fd_open_count() == 0U);
                f2 = fd_open("/tmp/p20.txt", FD_O_WRONLY | FD_O_CREAT | FD_O_TRUNC);
                assert(f2 == 3 && fd_write((int)f2, "PID20_OK", 8U) == 8);
                fd_cleanup_pid(20U);
                assert(fd_open_count() == 0U);

                /* PID 10's fd=3 must still be open & intact after PID 20 cleanup! */
                fd_set_test_pid(10U);
                assert(fd_open_count() == 1U);
                assert(fd_close((int)f1) == 0 && fd_open_count() == 0U);
                f1 = fd_open("/tmp/p10.txt", FD_O_RDONLY);
                kmemset(pbuf1, 0, sizeof(pbuf1));
                assert(fd_read((int)f1, pbuf1, sizeof(pbuf1) - 1U) == 8 && kstrcmp(pbuf1, "PID10_OK") == 0);
                fd_cleanup_pid(10U);

                fd_set_test_pid(0U);
                f2 = fd_open("/tmp/p20.txt", FD_O_RDONLY);
                kmemset(pbuf2, 0, sizeof(pbuf2));
                assert(fd_read((int)f2, pbuf2, sizeof(pbuf2) - 1U) == 8 && kstrcmp(pbuf2, "PID20_OK") == 0);
                fd_reset_table();

                hl2 = net_http_handle_request("GET /ps HTTP/1.0\r\n\r\n", hresp2, sizeof(hresp2));
                assert(hl2 > 0U && strstr(hresp2, "200 OK") != NULL && strstr(hresp2, "kernel_shell") != NULL);
                hl2 = net_http_handle_request("GET /ls HTTP/1.0\r\n\r\n", hresp2, sizeof(hresp2));
                assert(hl2 > 0U && strstr(hresp2, "200 OK") != NULL && strstr(hresp2, "/bin/shmdemo.elf") != NULL);

                /* 11. Hardware Shared Memory IPC (cross-CR3 refcount + 0 PMM leaks) & HTTP POST /exec */
                {
                    pmm_stats_t sh0, sh1;
                    void *pa[VMM_MAX_BASE_PAGES], *pb[VMM_MAX_BASE_PAGES];
                    vmm_space_t spa, spb;
                    uint64_t va_a, va_b, phys_a = 0U, phys_b = 0U;
                    size_t si;

                    pmm_get_stats(&sh0);
                    assert(vmm_shm_active_count() == 0U);
                    for (si = 0U; si < VMM_MAX_BASE_PAGES; si++) {
                        pa[si] = pmm_alloc_page();
                        pb[si] = pmm_alloc_page();
                        assert(pa[si] != NULL && pb[si] != NULL);
                    }
                    assert(vmm_create_user_space_pages(pa, VMM_MAX_BASE_PAGES, true, &spa));
                    assert(vmm_create_user_space_pages(pb, VMM_MAX_BASE_PAGES, true, &spb));

                    /* Negative: key=0 rejected; unmapped SHM vaddr rejected */
                    assert(vmm_shm_map(&spa, 0U) == 0U);
                    assert(!vmm_is_user_range_space(&spa, VMM_USER_SHM_VADDR, 16U, true));

                    /* Positive: two isolated CR3 spaces map same physical frame at VMM_USER_SHM_VADDR */
                    va_a = vmm_shm_map(&spa, 777U);
                    va_b = vmm_shm_map(&spb, 777U);
                    assert(va_a == VMM_USER_SHM_VADDR && va_b == VMM_USER_SHM_VADDR);
                    assert(vmm_shm_active_count() == 1U);
                    assert(vmm_translate(&spa, VMM_USER_SHM_VADDR, &phys_a));
                    assert(vmm_translate(&spb, VMM_USER_SHM_VADDR, &phys_b));
                    assert(phys_a != 0U && phys_a == phys_b);
                    assert(vmm_is_user_range_space(&spa, VMM_USER_SHM_VADDR, 64U, true));

                    /* Destroy space A: refcount drops 2->1, slot stays alive for space B */
                    vmm_destroy_user_space(&spa);
                    assert(vmm_shm_active_count() == 1U);
                    /* Destroy space B: refcount drops 1->0, PMM frame freed with 0 leaks */
                    vmm_destroy_user_space(&spb);
                    assert(vmm_shm_active_count() == 0U);
                    pmm_get_stats(&sh1);
                    assert(sh1.used_pages == sh0.used_pages);

                    /* HTTP POST /exec: 200 OK, 403 Forbidden (halt/reboot), 400 Bad Request (empty) */
                    hl2 = net_http_handle_request("POST /exec HTTP/1.0\r\nContent-Length: 5\r\n\r\nuname", hresp2, sizeof(hresp2));
                    assert(hl2 > 0U && strstr(hresp2, "200 OK") != NULL && strstr(hresp2, "host_exec:uname") != NULL);
                    hl2 = net_http_handle_request("POST /exec HTTP/1.0\r\nContent-Length: 4\r\n\r\nhalt", hresp2, sizeof(hresp2));
                    assert(hl2 > 0U && strstr(hresp2, "403 Forbidden") != NULL);
                    hl2 = net_http_handle_request("POST /exec HTTP/1.0\r\nContent-Length: 0\r\n\r\n", hresp2, sizeof(hresp2));
                    assert(hl2 > 0U && strstr(hresp2, "400 Bad Request") != NULL);

                    /* 12. Anonymous Ring-3 vmm_mmap / vmm_munmap (positive + negative + 0 PMM leaks) */
                    {
                        pmm_stats_t m0, m1;
                        void *mp[VMM_MAX_BASE_PAGES];
                        vmm_space_t msp2;
                        uint64_t ma0, ma1, phys_m = 0U;
                        size_t mi;

                        pmm_get_stats(&m0);
                        for (mi = 0U; mi < VMM_MAX_BASE_PAGES; mi++) {
                            mp[mi] = pmm_alloc_page();
                            assert(mp[mi] != NULL);
                        }
                        assert(vmm_create_user_space_pages(mp, VMM_MAX_BASE_PAGES, true, &msp2));
                        assert(vmm_mmap(&msp2, 0U) == 0U);
                        assert(vmm_mmap(&msp2, 32768U) == 0U);
                        ma0 = vmm_mmap(&msp2, 8192U);
                        assert(ma0 == VMM_USER_MMAP_BASE);
                        assert(vmm_translate(&msp2, ma0, &phys_m) && phys_m != 0U);
                        assert(vmm_translate(&msp2, ma0 + 4096ULL, &phys_m) && phys_m != 0U);
                        assert(vmm_is_user_range_space(&msp2, ma0, 8192U, true));
                        assert(!vmm_is_user_range_space(&msp2, ma0 + 8192ULL, 16U, true));
                        ma1 = vmm_mmap(&msp2, 4096U);
                        assert(ma1 == VMM_USER_MMAP_BASE + 8192ULL);
                        assert(vmm_munmap(&msp2, ma0, 8192U));
                        assert(!vmm_munmap(&msp2, ma0, 8192U));
                        assert(!vmm_is_user_range_space(&msp2, ma0, 16U, true));
                        /* Leave ma1 mapped to verify vmm_destroy_user_space auto-reclaims with 0 PMM leaks */
                        vmm_destroy_user_space(&msp2);
                        pmm_get_stats(&m1);
                        assert(m1.used_pages == m0.used_pages);
                    }
                }
            }
        }
    }
}

#define VDISK2_SECTORS 4096U /* 2 MiB (>= 1 MiB base + 1 MiB NCFS v2 region) */
static uint8_t g_vdisk2[VDISK2_SECTORS][512];

static bool vdisk2_read(uint32_t lba, void *buf) {
    if (lba >= VDISK2_SECTORS || !buf) {
        return false;
    }
    memcpy(buf, g_vdisk2[lba], 512U);
    return true;
}

static bool vdisk2_write(uint32_t lba, const void *buf) {
    if (lba >= VDISK2_SECTORS || !buf) {
        return false;
    }
    memcpy(g_vdisk2[lba], buf, 512U);
    return true;
}

static void test_ncfs2(void) {
    ncfs2_blk_ops_t ops;
    ncfs2_stats_t s0, s1;
    static uint8_t payload[12000];
    static uint8_t readback[12000];
    uint32_t rlen = 0U;
    uint32_t i;

    memset(g_vdisk2, 0, sizeof(g_vdisk2));
    ops.read_sector = vdisk2_read;
    ops.write_sector = vdisk2_write;
    ncfs2_bind_ops(ops);

    assert(ncfs2_format(VDISK2_SECTORS));
    assert(ncfs2_is_mounted());
    ncfs2_get_stats(&s0);
    assert(s0.mounted && s0.free_blocks > 100U && s0.free_inodes > 100U);

    /* Nested directories */
    assert(ncfs2_mkdir("/etc"));
    assert(ncfs2_mkdir("/etc/nc"));
    assert(!ncfs2_mkdir("/etc/nc")); /* duplicate rejected */
    assert(!ncfs2_mkdir("/etc/../bad")); /* traversal rejected */

    /* Multi-block 12 KiB file (3 x 4 KiB blocks) + CRC32 verify */
    for (i = 0U; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)((i * 37U + 13U) & 0xFFU);
    }
    assert(ncfs2_write_file("/etc/nc/model.bin", payload, sizeof(payload)));
    assert(ncfs2_read_file("/etc/nc/model.bin", readback, sizeof(readback), &rlen));
    assert(rlen == sizeof(payload));
    assert(memcmp(payload, readback, sizeof(payload)) == 0);

    assert(ncfs2_check());
    assert(ncfs2_write_file("/etc/nc/model.bin", "replacement", 11U));
    assert(ncfs2_check());
    assert(ncfs2_write_file("/etc/nc/model.bin", payload, sizeof(payload)));
    assert(ncfs2_check());
    g_vdisk2[NCFS2_BASE_SECTOR + NCFS2_SECTORS_PER_BLK][0] ^= 1U;
    assert(!ncfs2_check());
    g_vdisk2[NCFS2_BASE_SECTOR + NCFS2_SECTORS_PER_BLK][0] ^= 1U;
    assert(ncfs2_check());

    /* Remount from backup superblock after corrupting primary SB */
    g_vdisk2[NCFS2_BASE_SECTOR][0] ^= 0xFFU;
    assert(ncfs2_mount());
    assert(!ncfs2_check());
    assert(ncfs2_read_file("/etc/nc/model.bin", readback, sizeof(readback), &rlen));
    assert(rlen == sizeof(payload));

    /* Unlink reclaims all 3 data blocks + 1 inode */
    assert(ncfs2_unlink("/etc/nc/model.bin"));
    assert(ncfs2_check());
    assert(!ncfs2_read_file("/etc/nc/model.bin", readback, sizeof(readback), &rlen));
    ncfs2_get_stats(&s1);
    assert(s1.free_inodes == s0.free_inodes - 2U); /* /etc + /etc/nc remain */
}

/* Back just the metadata pages and the distant last superblock of an 8 GiB volume. */
#define LARGE_TEST_LBAS (8U * 1024U * 1024U * 2U)
static uint8_t distant_backup[8][512];
static bool large_read(uint32_t lba, void *out) {
    if (lba >= LARGE_TEST_LBAS) return false;
    if (lba >= LARGE_TEST_LBAS - 8U) {
        memcpy(out, distant_backup[lba % 8U], 512);
        return true;
    }
    return vdisk2_read(lba, out);
}

static bool large_write(uint32_t lba, const void *in) {
    if (lba >= LARGE_TEST_LBAS) return false;
    if (lba >= LARGE_TEST_LBAS - 8U) {
        memcpy(distant_backup[lba % 8U], in, 512);
        return true;
    }
    return vdisk2_write(lba, in);
}

static void test_large_volume(void) {
    ncfs2_blk_ops_t ops = {large_read, large_write};
    ncfs2_stats_t stats;
    ncfs2_bind_ops(ops);
    assert(ncfs2_format(LARGE_TEST_LBAS));
    assert(ncfs2_mkdir("/home"));
    assert(ncfs2_write_file("/home/large", "ok", 2));
    assert(ncfs2_mount());
    ncfs2_get_stats(&stats);
    assert(stats.total_blocks == (LARGE_TEST_LBAS - NCFS2_BASE_SECTOR) / NCFS2_SECTORS_PER_BLK);
    assert(ncfs2_check());
    g_vdisk2[NCFS2_BASE_SECTOR + 23U * 8U][0] ^= 1U;
    assert(!ncfs2_check());
    g_vdisk2[NCFS2_BASE_SECTOR + 23U * 8U][0] ^= 1U;
    assert(ncfs2_check());
    assert(!ncfs2_mount_sized(stats.total_blocks - 1U));
    assert(ncfs2_mount_sized(stats.total_blocks));
}

int main(void) {
    test_kstring_and_crc32();
    test_pmm();
    test_kheap();
    test_ipc();
    test_ramfs();
    test_q16_ai_and_persistence();
    test_ncfs_and_vec_mem();
    test_ncfs2();
    test_large_volume();
    test_elf64_and_net();
    test_wx_and_posix_fd();
    printf("HOST ASAN+UBSAN TESTS PASSED (PMM, KHeap, IPC, RamFS, NCFS, NCFS2, CRC32, Q16 MLP, Self-Attention, RAG, ELF64, W^X+NX VMM, POSIX FD, ARP/ICMP/UDP/TCP/HTTP)\n");
    return 0;
}
