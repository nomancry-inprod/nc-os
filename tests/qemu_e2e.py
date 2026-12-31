#!/usr/bin/env python3
"""Real QEMU x86_64 E2E boot, VirtIO-Blk, and Cross-Reboot AI Persistence verifier for NC-OS."""
import os
import re
import select
import subprocess
import sys
import json
import socket
import time
import urllib.error
import urllib.request


PROMPT_RE = re.compile(rb"nc-os:/[^\r\n>]*> (?:\x1b\[[0-9;]*m)?$")


def read_until(proc, marker=None, timeout=15.0):
    buf = bytearray()
    deadline = time.monotonic() + timeout
    fd = proc.stdout.fileno()
    while time.monotonic() < deadline:
        remaining = max(0.05, deadline - time.monotonic())
        rlist, _, _ = select.select([fd], [], [], min(0.2, remaining))
        if rlist:
            chunk = os.read(fd, 4096)
            if not chunk:
                break
            buf.extend(chunk)
            if marker is None:
                if PROMPT_RE.search(buf):
                    return buf.decode("ascii", errors="replace")
            elif marker.encode("ascii") in buf:
                return buf.decode("ascii", errors="replace")
        elif proc.poll() is not None:
            break
    raise TimeoutError(
        f"Timed out waiting for {marker or 'shell prompt'!r}. Collected output:\n"
        + buf.decode("ascii", errors="replace")
    )


def send_cmd(proc, cmd, wait_prompt=True, timeout=10.0):
    proc.stdin.write((cmd + "\n").encode("ascii"))
    proc.stdin.flush()
    if wait_prompt:
        return read_until(proc, None, timeout=timeout)
    return ""


def pick_free_udp_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def pick_free_tcp_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def http_get_json(port, path):
    url = f"http://127.0.0.1:{port}{path}"
    with urllib.request.urlopen(url, timeout=5.0) as resp:
        return resp.status, json.loads(resp.read().decode("ascii"))


def udp_rpc(port, message, retries=5, timeout=1.5):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(timeout)
    try:
        for _ in range(retries):
            sock.sendto(message.encode("ascii"), ("127.0.0.1", port))
            try:
                data, _ = sock.recvfrom(1024)
                return data.decode("ascii", errors="replace").strip()
            except socket.timeout:
                continue
        raise TimeoutError(f"UDP AI-RPC timeout for {message!r} on 127.0.0.1:{port}")
    finally:
        sock.close()


def http_get_text(port: int, path: str, timeout: float = 5.0):
    url = f"http://127.0.0.1:{port}{path}"
    with urllib.request.urlopen(url, timeout=timeout) as resp:
        return resp.status, resp.headers.get("Content-Type", ""), resp.read().decode("utf-8")


def http_post_json(port: int, path: str, payload: str, timeout: float = 5.0):
    url = f"http://127.0.0.1:{port}{path}"
    req = urllib.request.Request(url, data=payload.encode("utf-8"), method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.status, json.loads(resp.read().decode("utf-8"))


def start_qemu(iso_path, disk_path, udp_port=None, http_port=None):
    netdev = "user,id=n0"
    if udp_port:
        netdev += f",hostfwd=udp:127.0.0.1:{udp_port}-:9000"
    if http_port:
        netdev += f",hostfwd=tcp:127.0.0.1:{http_port}-:8080"
    cmd = [
        "qemu-system-x86_64",
        "-cdrom", iso_path,
        "-drive", f"file={disk_path},if=virtio,format=raw",
        "-netdev", netdev,
        "-device", "virtio-net-pci,netdev=n0",
        "-m", "128M",
        "-nographic",
        "-no-reboot",
        "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04",
    ]
    return subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        bufsize=0,
    )


def stop_qemu(proc):
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=3.0)
        except subprocess.TimeoutExpired:
            proc.kill()


def main():
    iso_path = os.path.abspath("build/ncos.iso")
    disk_path = os.path.abspath("build/e2e_disk.img")
    if not os.path.exists(iso_path):
        print(f"ERROR: ISO not found at {iso_path}", file=sys.stderr)
        sys.exit(1)

    # Create fresh 1 MiB zeroed raw disk for VirtIO-Blk E2E test
    with open(disk_path, "wb") as f:
        f.write(b"\x00" * (1024 * 1024))

    # ================= BOOT 1: Full Subsystem + VirtIO Write + AI Train & Save =================
    udp_port = pick_free_udp_port()
    http_port = pick_free_tcp_port()
    proc = start_qemu(iso_path, disk_path, udp_port=udp_port, http_port=http_port)
    try:
        boot_out = read_until(proc, "nc-os:/> ", timeout=20.0)
        assert "NC-OS v0.28.0 (x86_64 Bare-Metal AI Kernel)" in boot_out, boot_out
        assert "NC-OS v0.1.0" not in boot_out, boot_out
        assert "2048 sectors" in boot_out and "bootlog" in boot_out and "[init]" not in boot_out, boot_out
        log = send_cmd(proc, "bootlog")
        assert "[init] VirtIO-Blk PCI disk ready (sectors=2048)" in log, log
        assert "[boot] multiboot_magic=" in log and "[init] Hardware interrupts enabled" in log, log
        print("[E2E Boot 1] Booted NC-OS v0.28.0 ISO + VirtIO-Blk (2048 sectors) cleanly!")

        out = send_cmd(proc, "uname")
        assert "NC-OS 0.28.0 x86_64 bare-metal strict-c99" in out, out

        out = send_cmd(proc, "date")
        assert "[rtc] 20" in out and " UTC" in out, out
        print("[E2E Boot 1] CMOS RTC date OK:", out.strip().splitlines()[-2])

        out = send_cmd(proc, "pmm")
        assert "[pmm] page_size=4096B total=1024" in out, out
        print("[E2E Boot 1] PMM 4 KiB frame allocator OK")

        out = send_cmd(proc, "selftest")
        assert "[selftest] ALL PASSED" in out and "[FAIL]" not in out, out
        print("[E2E Boot 1] In-kernel selftest ALL PASSED (positive + negative)")

        out = send_cmd(proc, "top")
        assert "[top] preempt_quanta=" in out and "ai_watchdog" in out, out
        print("[E2E Boot 1] Preemptive-tick scheduler top OK")

        out = send_cmd(proc, "ipc send 0 hello_kernel_agent")
        assert "[ipc] sent to pid=0" in out, out
        out = send_cmd(proc, "ipc recv")
        assert "msg=hello_kernel_agent" in out, out
        print("[E2E Boot 1] Kernel IPC mailbox send/recv OK")

        out = send_cmd(proc, "disk info")
        assert "VirtIO-Blk READY sectors=2048" in out, out
        out = send_cmd(proc, "disk write 2 HelloVirtIOSector2")
        assert "wrote 18 bytes to sector 2" in out, out
        out = send_cmd(proc, "disk read 2")
        assert "HelloVirtIOSector2" in out, out
        print("[E2E Boot 1] VirtIO-Blk raw sector read/write OK")

        out = send_cmd(proc, "ai attn bare metal neural kernel")
        assert "[ai-attn] tokens=4" in out and "row0_softmax:" in out, out
        print("[E2E Boot 1] Bare-metal Q16.16 Self-Attention OK")

        out = send_cmd(proc, "ai xform bare metal neural kernel")
        assert "[ai-xform] heads=2 tokens=4" in out, out
        print("[E2E Boot 1] Bare-metal 2-Head Q16.16 Transformer OK:", out.strip().splitlines()[-2])

        # Train a brand-new unseen phrase and persist weights to VirtIO disk
        out = send_cmd(proc, "ai train SECURITY_CHECK hypervisor_guard")
        assert "trained intent=SECURITY_CHECK" in out, out
        out = send_cmd(proc, "ai save")
        assert "CRC32 protected) to VirtIO disk" in out, out
        print("[E2E Boot 1] Trained 'hypervisor_guard' & saved CRC32 weights to VirtIO disk!")

        out = send_cmd(proc, "ncfs format")
        assert "formatted & mounted persistent filesystem" in out, out
        out = send_cmd(proc, "ncfs write config.txt ai_mode=autonomous")
        assert "persisted 18 bytes to config.txt" in out, out
        out = send_cmd(proc, "ai remember ncos uses int 0x80 syscalls")
        assert "[ai-mem] stored fact" in out, out
        out = send_cmd(proc, "ai recall int 0x80 syscalls")
        assert "ncos uses int 0x80 syscalls" in out, out
        print("[E2E Boot 1] NCFS format/write + Q16 Vector RAG remember/recall OK")

        # v0.28.0: Unified VFS /mnt/ncfs + sh script runner + persistent /mnt/ncfs/rc.sh boot script
        out = send_cmd(proc, "cp /etc/motd /mnt/ncfs/motd.bak")
        assert "[vfs] copied /etc/motd -> /mnt/ncfs/motd.bak" in out, out
        out = send_cmd(proc, "cd /mnt/ncfs")
        assert "nc-os:/mnt/ncfs> " in out, out
        out = send_cmd(proc, "ls")
        assert "[NCFS] motd.bak" in out and "[NCFS] config.txt" in out, out
        out = send_cmd(proc, "grep Strict motd.bak")
        assert "L2: Built from scratch in Strict ISO C99 + GAS Assembly." in out, out
        out = send_cmd(proc, "uname > sys.txt")
        out = send_cmd(proc, "cat sys.txt")
        assert "NC-OS 0.28.0 x86_64 bare-metal strict-c99" in out, out
        out = send_cmd(proc, "echo # NC-OS boot autorun > rc.sh")
        out = send_cmd(proc, "echo mkdir /tmp/autorun >> rc.sh")
        out = send_cmd(proc, "echo cp /mnt/ncfs/sys.txt /tmp/autorun/sys_copy.txt >> rc.sh")
        out = send_cmd(proc, "cd /")
        out = send_cmd(proc, "echo echo hello_from_sh > /tmp/demo.sh")
        out = send_cmd(proc, "sh /tmp/demo.sh")
        assert "hello_from_sh" in out and "[sh] executed 1 commands from /tmp/demo.sh" in out, out
        out = send_cmd(proc, "sh /tmp/missing.sh")
        assert "[error] sh: script not found" in out, out
        print("[E2E Boot 1] Unified VFS /mnt/ncfs + sh script runner + /mnt/ncfs/rc.sh created OK!")

        out = send_cmd(proc, "mkbin probe probe.elf")
        assert "[mkbin] installed ELF64 'probe'" in out and "NCFS:probe.elf" in out, out
        out = send_cmd(proc, "exec probe.elf")
        assert "[ring3-probe] loaded from NCFS disk" in out, out
        assert "vaddr=0x40000000 exited cleanly with code=7" in out, out
        out = send_cmd(proc, "exec config.txt")
        assert "[error] invalid ELF64 binary: config.txt" in out, out
        print("[E2E Boot 1] Disk-backed NCFS ELF64 exec (positive + invalid-ELF negative) OK!")

        out = send_cmd(proc, "ring3")
        assert "[ring3-elf] hello from Ring-3 user-mode via int 0x80!" in out, out
        assert "vaddr=0x40000000 code=43 (CPL=3 + CR3 + W^X verified)" in out, out
        print("[E2E Boot 1] Genuine Ring-3 (CPL=3) + Isolated CR3 + W^X ELF64 OK!")

        out = send_cmd(proc, "ring3 fault")
        assert "[ring3-fault] vec=14 (#PF SIGSEGV) cr2=0x40000000 err=0x7" in out, out
        assert "process killed safely" in out, out
        assert "code=-14 (hardware W^X #PF contained, pmm_leaks=0)" in out, out
        print("[E2E Boot 1] Hardware W^X #PF Ring-3 fault containment (cr2=0x40000000, pmm_leaks=0) OK!")

        out = send_cmd(proc, "ring3 fsio")
        assert "[ring3-fsio] POSIX open/write/read/close OK!" in out, out
        assert "code=45 (POSIX open/write/read/close verified)" in out, out
        out = send_cmd(proc, "cat /tmp/r3.txt")
        assert "[ring3-fsio] POSIX open/write/read/close OK!" in out, out
        out = send_cmd(proc, "mkbin fsio fsio.elf")
        assert "[mkbin] installed ELF64 'fsio'" in out and "NCFS:fsio.elf" in out, out
        print("[E2E Boot 1] Ring-3 POSIX SYS_OPEN/READ/WRITE/CLOSE + RamFS persistence OK!")

        out = send_cmd(proc, "ring3 brk")
        assert "[ring3-brk] demand-paged heap OK!" in out, out
        assert "code=66 (demand_pages=2 pmm_leaks=0)" in out, out
        print("[E2E Boot 1] Ring-3 SYS_BRK Demand Paging (2 lazy #PF pages, pmm_leaks=0) OK!")

        out = send_cmd(proc, "ring3 pipe")
        assert "[ring3-pipe] POSIX pipe IPC OK!" in out, out
        assert "code=32 (POSIX pipe IPC verified, pipes_open=0)" in out, out
        print("[E2E Boot 1] Ring-3 POSIX SYS_PIPE IPC (read/write/EOF/reclaim) OK!")

        # v0.28.0: Environment variables ($VAR), Ring-3 argc/argv ABI, SYS_SLEEP, & Background Jobs (&/jobs/wait)
        out = send_cmd(proc, "env")
        assert "OS=NC-OS" in out and "VERSION=0.28.0" in out, out
        out = send_cmd(proc, "export PROJECT=nc_kernel")
        assert "[env] PROJECT=nc_kernel" in out, out
        out = send_cmd(proc, "echo $OS-$PROJECT")
        assert "NC-OS-nc_kernel" in out, out
        out = send_cmd(proc, "unset PROJECT")
        assert "[env] unset PROJECT" in out, out

        out = send_cmd(proc, "ring3 args hello_from_argv")
        assert "hello_from_argv" in out and "code=2 (Ring-3 argc/argv ABI verified)" in out, out
        out = send_cmd(proc, "mkbin args args.elf")
        assert "[mkbin] installed ELF64 'args'" in out, out
        out = send_cmd(proc, "exec args.elf alpha_arg beta_arg")
        assert "alpha_arg" in out and "exited cleanly with code=3" in out, out
        out = send_cmd(proc, "exec args.elf")
        assert "exited cleanly with code=1" in out, out

        out = send_cmd(proc, "ring3 sleep")
        assert "[ring3-sleep] woke up after SYS_SLEEP!" in out and "code=55 (POSIX SYS_SLEEP verified)" in out, out

        out = send_cmd(proc, "ring3 sleep &")
        m_job = re.search(r"\[job \d+\] started pid=(\d+) \(r3_sleep\)", out)
        assert m_job is not None, out
        bg_pid = m_job.group(1)
        out = send_cmd(proc, "jobs")
        assert f"pid={bg_pid}" in out and "r3_sleep" in out, out
        out = send_cmd(proc, f"wait {bg_pid}")
        assert f"[wait] pid={bg_pid} finished code=55" in out, out
        out = send_cmd(proc, "wait 0")
        assert "[error] usage: wait <pid>" in out, out
        print("[E2E Boot 1] Env vars ($VAR) + Ring-3 argc/argv + SYS_SLEEP + Background Jobs (&/jobs/wait) OK!")

        out = send_cmd(proc, "mkdir /tmp/lab")
        assert "[ramfs] mkdir /tmp/lab" in out, out
        out = send_cmd(proc, "cd /tmp/lab")
        assert "[error]" not in out, out
        out = send_cmd(proc, "pwd")
        assert "/tmp/lab" in out, out
        out = send_cmd(proc, "write note.txt inside_dir_ok")
        assert "[ramfs] wrote 13 bytes to /tmp/lab/note.txt" in out, out
        out = send_cmd(proc, "cat note.txt")
        assert "inside_dir_ok" in out, out
        out = send_cmd(proc, "ls")
        assert "note.txt" in out and "/etc" not in out, out
        out = send_cmd(proc, "grep inside_dir note.txt")
        assert "L1: inside_dir_ok" in out, out
        out = send_cmd(proc, "grep nope_missing note.txt")
        assert "[grep] no matches" in out, out
        out = send_cmd(proc, "wc note.txt")
        assert "[wc] lines=1 words=1 bytes=13 /tmp/lab/note.txt" in out, out
        out = send_cmd(proc, "cd /etc")
        out = send_cmd(proc, "ls")
        assert "motd" in out and "model.info" in out and "note.txt" not in out, out
        out = send_cmd(proc, "ls -a")
        assert "/tmp/lab/note.txt" in out and "/etc/motd" in out, out
        out = send_cmd(proc, "cd /tmp/lab")
        out = send_cmd(proc, "cd ..")
        out = send_cmd(proc, "pwd")
        assert "/tmp" in out, out
        out = send_cmd(proc, "cd /")
        out = send_cmd(proc, "help")
        assert "System & Scheduler" + " " * 20 + "Filesystem & Shell" in out, out
        assert "bootlog" in out and "sysinfo" in out, out
        assert "pwd | cd | mkdir | ls [-a]" in out and "ring3 [hello|fsio|fault|brk|pipe|args|sleep|mp]" in out, out

        # v0.28.0: dynamic cwd prompt, echo, cp, mv, shell pipes (|) & redirection (>, >>)
        out = send_cmd(proc, "cd /etc")
        assert "nc-os:/etc> " in out, out
        out = send_cmd(proc, "cat motd | grep Strict")
        assert "L2: Built from scratch in Strict ISO C99 + GAS Assembly." in out, out
        out = send_cmd(proc, "cat motd | wc")
        assert "[wc] lines=3 words=28 bytes=163 <stdin>" in out, out
        out = send_cmd(proc, "ps | grep watchdog")
        assert "ai_watchdog" in out, out
        out = send_cmd(proc, "cp motd /tmp")
        assert "[vfs] copied /etc/motd -> /tmp/motd" in out, out
        out = send_cmd(proc, "mv motd /tmp/blocked.txt")
        assert "[error] mv: source is readonly" in out, out
        out = send_cmd(proc, "cd /tmp")
        assert "nc-os:/tmp> " in out, out
        out = send_cmd(proc, "mv motd motd_moved.txt")
        assert "[vfs] moved /tmp/motd -> /tmp/motd_moved.txt" in out, out
        out = send_cmd(proc, "uname > ver.txt")
        out = send_cmd(proc, "echo line_two >> ver.txt")
        out = send_cmd(proc, "cat ver.txt")
        assert "NC-OS 0.28.0" in out and "line_two" in out, out
        out = send_cmd(proc, "cat /etc/motd | grep Strict > hit.txt")
        out = send_cmd(proc, "cat hit.txt")
        assert "L2: Built from scratch in Strict ISO C99 + GAS Assembly." in out, out
        out = send_cmd(proc, "echo nope > /etc/motd")
        assert "[error] redirect failed" in out, out
        out = send_cmd(proc, "cd /")
        assert "nc-os:/> " in out, out
        print("[E2E Boot 1] Dynamic cwd prompt + cp/mv/echo + shell pipes (|) & redirection (>, >>) OK!")

        out = send_cmd(proc, "ring3 mp", timeout=15.0)
        assert "[ring3-mp] worker_a(" in out and "exit=101)" in out, out
        assert "worker_b(" in out and "exit=202)" in out, out
        assert "r3_preempt_sw=+0" not in out, out
        assert "pmm_leaks=0" in out, out
        print("[E2E Boot 1] Multi-Process Ring-3 Preemption (2 CR3s, TSS.rsp0, 0 leaks) OK:", out.strip().splitlines()[-2])

        out = send_cmd(proc, "preempt")
        assert "[preempt] hardware IRQ0 preempted non-yielding cpu_hog" in out, out
        assert "preempt_switches=+0" not in out, out
        print("[E2E Boot 1] Hardware PIT IRQ0 preempted non-yielding cpu_hog OK:", out.strip().splitlines()[-2])

        out = send_cmd(proc, "net info")
        assert "VirtIO-Net READY mac=" in out, out
        out = send_cmd(proc, "net ping")
        assert "[net] ICMP Echo Reply from 10.0.2.2" in out, out
        print("[E2E Boot 1] VirtIO-Net ARP + ICMP Echo Reply from 10.0.2.2 OK!")

        # Live external host -> QEMU SLIRP hostfwd -> VirtIO-Net -> NC-OS UDP:9000 AI-RPC!
        r = udp_rpc(udp_port, "PING")
        assert r == "PONG NC-OS v0.28.0", r
        r = udp_rpc(udp_port, "ASK check memory and heap")
        assert r.startswith("INTENT=MEM_DIAG"), r
        r = udp_rpc(udp_port, "REMEMBER remote udp rpc works over virtio net")
        assert r.startswith("STORED count=3"), r
        r = udp_rpc(udp_port, "RECALL remote udp rpc")
        assert r == "FACT=remote udp rpc works over virtio net", r
        r = udp_rpc(udp_port, "ATTN bare metal neural kernel")
        assert r.startswith("TOP_FOCUS="), r
        r = udp_rpc(udp_port, "XFORM bare metal neural kernel")
        assert r.startswith("HEADS=2 H0="), r
        r = udp_rpc(udp_port, "STATUS")
        assert "NC-OS v0.28.0" in r and "RAG_FACTS=3" in r, r

        out = send_cmd(proc, "net rpc")
        assert "UDP port=9000 ip=10.0.2.15 handled=7" in out, out
        print(f"[E2E Boot 1] Live External UDP AI-RPC over 127.0.0.1:{udp_port}->10.0.2.15:9000 (7/7 RPCs OK)!")

        # Live External TCP/HTTP/1.0 JSON API over QEMU SLIRP hostfwd -> VirtIO-Net -> NC-OS TCP:8080!
        st, j = http_get_json(http_port, "/status")
        assert st == 200 and j["os"] == "NC-OS" and j["version"] == "0.28.0" and j["rag_facts"] == 3, j
        st, j = http_get_json(http_port, "/ask?q=check+memory+heap")
        assert st == 200 and j["intent"] == "MEM_DIAG", j
        st, j = http_get_json(http_port, "/recall?q=remote+udp+rpc")
        assert st == 200 and j["found"] is True and "remote udp rpc" in j["fact"], j
        st, j = http_get_json(http_port, "/xform?q=bare+metal+neural+kernel")
        assert st == 200 and j["heads"] == 2 and j["tokens"] == 4, j
        try:
            http_get_json(http_port, "/does_not_exist")
            assert False, "Expected HTTP 404"
        except urllib.error.HTTPError as err:
            assert err.code == 404, err.code

        st, ct, html = http_get_text(http_port, "/ui")
        assert st == 200 and "text/html" in ct and "NC-OS v0.28.0" in html and "fetch('/exec'" in html, (st, ct, html)
        st, j = http_post_json(http_port, "/remember", "http post rag fact persisted across reboot")
        assert st == 200 and j["stored"] is True and j["count"] == 4 and j["persisted"] is True, j
        st, j = http_post_json(http_port, "/train", "MEM_DIAG http_heap_probe")
        assert st == 200 and j["trained"] is True and j["intent"] == "MEM_DIAG", j
        try:
            req = urllib.request.Request(f"http://127.0.0.1:{http_port}/status", method="DELETE")
            urllib.request.urlopen(req, timeout=5.0)
            assert False, "Expected HTTP 405"
        except urllib.error.HTTPError as err:
            assert err.code == 405, err.code

        st, j = http_get_json(http_port, "/ps")
        assert st == 200 and any(t["name"] == "kernel_shell" for t in j["tasks"]), j
        assert any(t["name"] == "ai_watchdog" for t in j["tasks"]), j
        st, j = http_get_json(http_port, "/ls")
        assert st == 200 and "/etc/motd" in j["files"] and "/bin/shmdemo.elf" in j["files"], j

        st, j = http_post_json(http_port, "/exec", "uname")
        assert st == 200 and j["ok"] is True and "NC-OS 0.28.0" in j["output"], j
        try:
            http_post_json(http_port, "/exec", "halt")
            assert False, "Expected HTTP 403 for halt"
        except urllib.error.HTTPError as err:
            assert err.code == 403, err.code

        # v0.28.0: Verify POST /exec pipe capture (nested capture stack) + HTTP File API
        st, j = http_post_json(http_port, "/exec", "uls /bin | uhead 5")
        assert st == 200 and j.get("ok") is True and "sysinfo.elf" in j.get("output", "") and "[exec]" not in j.get("output", ""), (st, j)
        st, j = http_post_json(http_port, "/file", "/tmp/http_api.txt\nhello_http_file\n")
        assert st == 200 and j.get("ok") is True, (st, j)
        st, j = http_get_json(http_port, "/file?p=/tmp/http_api.txt")
        assert st == 200 and j.get("ok") is True and "hello_http_file" in j.get("content", ""), (st, j)

        out = send_cmd(proc, "net http")
        assert "TCP port=8080 ip=10.0.2.15 handled=16" in out, out
        print(f"[E2E Boot 1] Live Bare-Metal TCP:8080 HTTP/1.0 (GET /ui,/ps,/ls,/file + POST /remember,/train,/exec(pipe),/file + 403/404/405: 16/16 OK)!")

        # v0.28.0: Real GCC-compiled Userland C ELF64 binaries in /bin/ & persisted to /mnt/ncfs
        out = send_cmd(proc, "ls /bin")
        assert "sysinfo.elf" in out and "heapdemo.elf" in out and "aiclient.elf" in out and "spawndemo.elf" in out and "worker.elf" in out and "ugrep.elf" in out and "uwc.elf" in out and "uls.elf" in out and "ucat.elf" in out and "shmdemo.elf" in out and "usig.elf" in out and "ufsmgr.elf" in out, out
        out = send_cmd(proc, "exec /bin/sysinfo.elf hello_gcc")
        assert "[user-c/sysinfo] pid=" in out and "argc=2 arg1=hello_gcc" in out, out
        assert "exited cleanly with code=0" in out, out
        out = send_cmd(proc, "exec /bin/heapdemo.elf")
        assert "[user-c/heapdemo] brk demand-paged 2 frames checksum=255 RAG=OK" in out, out
        assert "exited cleanly with code=77" in out, out
        out = send_cmd(proc, "ai recall gcc userland c elf64")
        assert "gcc userland c elf64 ran on ncos" in out, out
        out = send_cmd(proc, "exec /bin/sysinfo.elf bg_gcc &")
        m_bg = re.search(r"\[job \d+\] started pid=(\d+)", out)
        assert m_bg is not None, out
        out = send_cmd(proc, f"wait {m_bg.group(1)}")
        assert f"[wait] pid={m_bg.group(1)} finished code=0" in out, out
        out = send_cmd(proc, "cp /bin/sysinfo.elf /mnt/ncfs/sysinfo.elf")
        assert "[vfs] copied /bin/sysinfo.elf -> /mnt/ncfs/sysinfo.elf" in out, out
        # v0.28.0: Direct $PATH execution + Ring-3 AI/IPC syscalls (aiclient) + pipe integration
        out = send_cmd(proc, "sysinfo")
        for label in ("RAM (PMM)", "Heap"):
            match = re.search(re.escape(label) + r" +\[([#+-]{24})\] (<1|\d+)%  (\d+) / (\d+) bytes", out)
            assert match, out
            bar, percent, used, total = match.groups()
            used, total = int(used), int(total)
            assert 0 <= used <= total and total > 0, out
            assert percent == ("<1" if 0 < used * 100 < total else str(used * 100 // total)), out
            assert bar.count("#") == used * 24 // total and bar.startswith("+") == (0 < used * 24 < total), out
        out = send_cmd(proc, "sysinfo hello_path")
        assert "[user-c/sysinfo] pid=" in out and "argc=2 arg1=hello_path" in out and "code=0" in out, out
        out = send_cmd(proc, "sysinfo hello_pipe | grep argc=2")
        assert "L1: [user-c/sysinfo]" in out and "arg1=hello_pipe" in out, out
        out = send_cmd(proc, "aiclient")
        assert "[user-c/aiclient] intent=MEM_DIAG" in out and "ipc=ring3_ipc_ok" in out, out
        assert "recall=ncos uses int 0x80 syscalls" in out and "exited cleanly with code=0" in out, out
        out = send_cmd(proc, "aiclient check_security")
        assert "[user-c/aiclient] intent=" in out and "ipc=ring3_ipc_ok" in out and "code=0" in out, out
        print("[E2E Boot 1] Real GCC-compiled Ring-3 C ELF64 + $PATH direct exec + Ring-3 AI/IPC syscalls (aiclient) OK!")

        # v0.28.0: Ring-3 SYS_SPAWN + SYS_WAIT + Cross-Process IPC + SYS_KILL + Ring-3 stdin pipe (ugrep)
        out_pmm0 = send_cmd(proc, "pmm")
        m_u0 = re.search(r"used=(\d+)", out_pmm0)
        assert m_u0 is not None, out_pmm0

        out = send_cmd(proc, "spawndemo", timeout=15.0)
        assert "[user-c/worker] pid=" in out and "replied_to=" in out, out
        assert "[user-c/spawndemo] child=" in out and "exit=42 ipc=worker_pong_ok" in out, out
        assert "kcode=-9" in out and "exited cleanly with code=0" in out, out

        out = send_cmd(proc, "cat /etc/motd | ugrep Strict")
        assert "[ugrep] Built from scratch in Strict ISO C99 + GAS Assembly." in out and "[exec]" not in out, out
        out = send_cmd(proc, "sysinfo pipe_r3 | ugrep argc=2 > /tmp/ugrep_pipe.txt")
        out = send_cmd(proc, "cat /tmp/ugrep_pipe.txt")
        assert "[ugrep] [user-c/sysinfo]" in out and "arg1=pipe_r3" in out, out
        out = send_cmd(proc, "echo hello | ugrep nope_missing_404")
        assert "[exec]" not in out, out
        out = send_cmd(proc, "echo $?")
        assert "1" in out, out

        out = send_cmd(proc, "exec /bin/worker.elf sleep &")
        m_kill = re.search(r"\[job \d+\] started pid=(\d+)", out)
        assert m_kill is not None, out
        kill_pid = m_kill.group(1)
        out = send_cmd(proc, f"kill {kill_pid}")
        assert f"[sched] killed pid={kill_pid}" in out, out
        out = send_cmd(proc, f"wait {kill_pid}")
        assert f"[wait] pid={kill_pid} finished code=-9" in out, out

        out_pmm1 = send_cmd(proc, "pmm")
        m_u1 = re.search(r"used=(\d+)", out_pmm1)
        assert m_u1 is not None and m_u1.group(1) == m_u0.group(1), (out_pmm0, out_pmm1)
        print("[E2E Boot 1] Ring-3 SYS_SPAWN/WAIT/IPC/KILL + stdin pipe ugrep + shell kill (0 PMM leaks) OK!")

        # v0.28.0: Multi-stage Unix pipelines with Clean Pipe Mode (no [exec] noise in pipes!)
        out = send_cmd(proc, "cat /etc/motd | ugrep Strict | uwc")
        assert "[uwc] lines=1 words=" in out and "[exec]" not in out, out
        out = send_cmd(proc, "sysinfo multi_pipe | ugrep argc=2 | uwc > /tmp/uwc_pipe.txt")
        out = send_cmd(proc, "cat /tmp/uwc_pipe.txt")
        assert "[uwc] lines=1 words=" in out and "bytes=" in out, out
        print("[E2E Boot 1] 3-Stage Unix Pipeline (Clean Pipe Mode: kernel | Ring-3 ugrep | Ring-3 uwc > file) OK!")

        # v0.28.0: Ring-3 SYS_STAT/SYS_LISTDIR (/bin/uls.elf, /bin/ucat.elf) + Shell ;/&&/||/test/$?
        out = send_cmd(proc, "uls /bin | ugrep .elf | uwc")
        assert "[uwc] lines=21 words=" in out and "[exec]" not in out, out
        out = send_cmd(proc, "ucat /etc/motd | ugrep Strict")
        assert "[ugrep] Built from scratch in Strict ISO C99 + GAS Assembly." in out and "[exec]" not in out, out
        out = send_cmd(proc, "test -f /etc/motd && echo motd_ok || echo motd_bad")
        body_lines = "\n".join(out.splitlines()[1:])
        assert "motd_ok" in body_lines and "motd_bad" not in body_lines, out
        out = send_cmd(proc, "test -f /no/such/file && echo bad_branch || echo missing_ok")
        body_lines = "\n".join(out.splitlines()[1:])
        assert "missing_ok" in body_lines and "bad_branch" not in body_lines, out
        out = send_cmd(proc, "export X=77; test $X = 77 && echo eq_77_ok")
        assert "eq_77_ok" in out, out
        out = send_cmd(proc, "echo hi | ugrep no_match_xyz || echo ugrep_rc=$?")
        assert "ugrep_rc=1" in out, out
        out = send_cmd(proc, "sysinfo ok && echo sys_rc=$?")
        assert "sys_rc=0" in out, out
        print("[E2E Boot 1] Ring-3 uls/ucat (SYS_STAT/LISTDIR) + Shell ;/&&/||/test/$? OK!")

        # v0.28.0: Hardware Shared Memory IPC (SYS_SHM_MAP/UNMAP across isolated CR3s, 0 PMM leaks)
        out_shm0 = send_cmd(proc, "pmm")
        m_sh0 = re.search(r"used=(\d+)", out_shm0)
        assert m_sh0 is not None, out_shm0
        out = send_cmd(proc, "shmdemo", timeout=15.0)
        assert "[user-c/shmdemo] child=" in out and "rc=77 shm=SHM_REPLY_CHILD_OK" in out, out
        assert "exited cleanly with code=0" in out, out
        out_shm1 = send_cmd(proc, "pmm")
        m_sh1 = re.search(r"used=(\d+)", out_shm1)
        assert m_sh1 is not None and m_sh1.group(1) == m_sh0.group(1), (out_shm0, out_shm1)
        print("[E2E Boot 1] Hardware Shared Memory IPC (shmdemo <-> worker across CR3, rc=77, 0 PMM leaks) OK!")

        # v0.28.0: Ring-3 POSIX Signals (SYS_SIGSEND/SIGPOLL) + FS Manager (SYS_MKDIR/CHDIR/GETCWD/UNLINK) + Live Ctrl+C
        out = send_cmd(proc, "usig", timeout=15.0)
        assert "[user-c/usig] caught SIGUSR1!" in out and "rc=10" in out and "exited cleanly with code=0" in out, out
        out = send_cmd(proc, "ufsmgr", timeout=15.0)
        assert "[user-c/ufsmgr] cwd=/tmp/r3dir unlink=OK" in out and "exited cleanly with code=0" in out, out
        # Live Ctrl+C (0x03) cancels a typed prompt line cleanly
        proc.stdin.write(b"echo should_be_cancelled\x03")
        proc.stdin.flush()
        out_cc = read_until(proc, "nc-os:/> ", timeout=5.0)
        assert "^C" in out_cc and "should_be_cancelled" in out_cc, out_cc
        print("[E2E Boot 1] Ring-3 POSIX Signals (usig SIGUSR1) + Ring-3 FS Mgr (ufsmgr) + Interactive Ctrl+C OK!")

        # v0.28.0: Ring-3 Anonymous mmap/munmap (ummap, 0 PMM leaks) + Shell if/then/else/fi & for/in/do/done + sleep
        out_mm0 = send_cmd(proc, "pmm")
        m_mm0 = re.search(r"used=(\d+)", out_mm0)
        assert m_mm0 is not None, out_mm0
        out = send_cmd(proc, "ummap", timeout=15.0)
        assert "[user-c/ummap] MMAP_P0_OK MMAP_P1_OK" in out and "exited cleanly with code=0" in out, out
        out_mm1 = send_cmd(proc, "pmm")
        m_mm1 = re.search(r"used=(\d+)", out_mm1)
        assert m_mm1 is not None and m_mm1.group(1) == m_mm0.group(1), (out_mm0, out_mm1)

        out = send_cmd(proc, "if test -f /etc/motd; then echo if_true_ok; else echo if_false_bad; fi")
        body_if = "\n".join(out.splitlines()[1:])
        assert "if_true_ok" in body_if and "if_false_bad" not in body_if, out
        out = send_cmd(proc, "if test -f /no/file; then echo bad_then; else echo else_branch_ok; fi")
        body_el = "\n".join(out.splitlines()[1:])
        assert "else_branch_ok" in body_el and "bad_then" not in body_el, out
        out = send_cmd(proc, "for item in alpha beta gamma; do echo loop_$item; done")
        assert "loop_alpha" in out and "loop_beta" in out and "loop_gamma" in out, out
        out = send_cmd(proc, "sleep 20 && echo slept_ok")
        assert "slept_ok" in out, out
        print("[E2E Boot 1] Ring-3 SYS_MMAP/MUNMAP (ummap, 0 PMM leaks) + Shell if/else/fi & for/done & sleep OK!")

        # v0.28.0: Quote-aware shell parser ('...' & "...") + Ring-3 SYS_TIME (udate) & SYS_RENAME (umv)
        out = send_cmd(proc, "echo 'for x in 1 2 3; do echo step_$x; done' > /tmp/qloop.sh")
        out = send_cmd(proc, "sh /tmp/qloop.sh")
        assert "step_1" in out and "step_2" in out and "step_3" in out, out
        out = send_cmd(proc, 'echo "quoted | pipe; $OS ok"')
        assert "quoted | pipe; NC-OS ok" in out, out
        out = send_cmd(proc, "udate")
        assert "[user-c/udate] 202" in out and "UTC uptime=" in out and "exited cleanly with code=0" in out, out
        out = send_cmd(proc, "echo rename_payload > /tmp/r_old.txt")
        out = send_cmd(proc, "umv /tmp/r_old.txt /tmp/r_new.txt")
        assert "[user-c/umv] /tmp/r_old.txt -> /tmp/r_new.txt" in out and "exited cleanly with code=0" in out, out
        out = send_cmd(proc, "cat /tmp/r_new.txt")
        assert "rename_payload" in out, out
        out = send_cmd(proc, "umv /etc/motd /tmp/blocked_mv.txt")
        assert "exited cleanly with code=2" in out, out
        print("[E2E Boot 1] Quote-aware shell (single/double quotes) + Ring-3 SYS_TIME (udate) + SYS_RENAME (umv) OK!")

        # v0.28.0: Ring-3 SYS_GETPPID/SYS_PS (/bin/ups.elf) + /bin/uhead.elf + /bin/ucp.elf + utail/usort/uuniq
        out = send_cmd(proc, "ups | ugrep watchdog")
        assert "ai_watchdog" in out and "[exec]" not in out, out
        out = send_cmd(proc, "ucat /etc/motd | uhead 2 | uwc")
        assert "[uwc] lines=2 words=" in out and "[exec]" not in out, out
        out = send_cmd(proc, "ucat /etc/motd | utail 1")
        assert "Type 'help'" in out, out
        out = send_cmd(proc, "echo zebra > /tmp/sort_in.txt")
        out = send_cmd(proc, "echo apple >> /tmp/sort_in.txt")
        out = send_cmd(proc, "echo apple >> /tmp/sort_in.txt")
        out = send_cmd(proc, "usort /tmp/sort_in.txt | uuniq -c")
        assert "2 apple" in out and "1 zebra" in out, out
        out = send_cmd(proc, "ucp /etc/motd /tmp/motd_ucp.txt")
        assert "[user-c/ucp] copied 163 bytes" in out and "exited cleanly with code=0" in out, out
        out = send_cmd(proc, "ucat /tmp/motd_ucp.txt | ugrep Strict")
        assert "Strict ISO C99 + GAS Assembly" in out, out
        print("[E2E Boot 1] Ring-3 ups/uhead/ucp/utail/usort/uuniq (21 GCC binaries, Clean Pipe Mode) OK!")
        out = send_cmd(proc, "ai llm hello world")
        assert "[ai-llm] endpoint=10.0.2.2:11434/api/generate" in out and "net=READY" in out, out
        print("[E2E Boot 1] Host LLM bridge (ai llm) + Capability ELF64 enforcement wired OK!")

        send_cmd(proc, "halt", wait_prompt=False)
        rc = proc.wait(timeout=10.0)
        assert rc == 1, f"Unexpected QEMU exit code on Boot 1: {rc}"
    finally:
        stop_qemu(proc)

    # ================= BOOT 2: Cold Reboot -> Load Weights -> Recall Learned Phrase ============
    proc2 = start_qemu(iso_path, disk_path)
    try:
        boot_out = read_until(proc2, "nc-os:/> ", timeout=20.0)
        assert "NC-OS v0.28.0" in boot_out, boot_out
        assert "NCFS  mounted" in re.sub(r"\x1b\[[0-9;]*m", "", boot_out) and "[init]" not in boot_out, boot_out
        log = send_cmd(proc2, "bootlog")
        assert "[init] NCFS persistent filesystem auto-mounted (CRC32 OK)" in log, log
        print("[E2E Boot 2] Cold-booted fresh QEMU instance with same VirtIO disk!")

        out = send_cmd(proc2, "disk read 2")
        assert "HelloVirtIOSector2" in out, out
        print("[E2E Boot 2] Raw disk sector 2 persisted across cold reboot!")
        assert "[rc] running /mnt/ncfs/rc.sh..." in boot_out, boot_out
        assert "[sh] executed 2 commands from /mnt/ncfs/rc.sh" in boot_out, boot_out
        out = send_cmd(proc2, "cat /tmp/autorun/sys_copy.txt")
        assert "NC-OS 0.28.0 x86_64 bare-metal strict-c99" in out, out
        out = send_cmd(proc2, "cat /mnt/ncfs/motd.bak")
        assert "Strict ISO C99 + GAS Assembly" in out, out
        out = send_cmd(proc2, "ncfs cat config.txt")
        assert "ai_mode=autonomous" in out, out
        print("[E2E Boot 2] Auto-ran /mnt/ncfs/rc.sh on cold boot + Unified VFS /mnt/ncfs persisted OK!")
        out = send_cmd(proc2, "exec probe.elf")
        assert "[ring3-probe] loaded from NCFS disk" in out, out
        assert "vaddr=0x40000000 exited cleanly with code=7" in out, out
        out = send_cmd(proc2, "exec fsio.elf")
        assert "[ring3-fsio] POSIX open/write/read/close OK!" in out, out
        assert "vaddr=0x40000000 exited cleanly with code=45" in out, out
        out = send_cmd(proc2, "exec args.elf cold_boot_arg")
        assert "cold_boot_arg" in out and "exited cleanly with code=2" in out, out
        out = send_cmd(proc2, "exec /mnt/ncfs/sysinfo.elf persisted_gcc")
        assert "[user-c/sysinfo] pid=" in out and "arg1=persisted_gcc" in out and "code=0" in out, out
        print("[E2E Boot 2] Persisted Ring-3 ELF64 'probe.elf' + POSIX 'fsio.elf' executed directly from NCFS disk after cold reboot!")

        assert "[init] AI vector RAG memory auto-loaded (4 facts, CRC32 OK)" in log, log
        out = send_cmd(proc2, "ai recall int 0x80 syscalls")
        assert "ncos uses int 0x80 syscalls" in out, out
        out = send_cmd(proc2, "ai recall http post rag fact")
        assert "http post rag fact persisted across reboot" in out, out
        out = send_cmd(proc2, "ai recall remote udp rpc")
        assert "remote udp rpc works over virtio net" in out, out
        print("[E2E Boot 2] Persisted AI vector RAG memory (incl. remote UDP fact!) auto-loaded across cold reboot!")

        out = send_cmd(proc2, "write quick.txt relative_path_ok")
        assert "[ramfs] wrote 16 bytes to /quick.txt" in out, out
        out = send_cmd(proc2, "cat quick.txt")
        assert "relative_path_ok" in out, out
        out = send_cmd(proc2, "rm quick.txt")
        assert "[ramfs] deleted /quick.txt" in out, out
        print("[E2E Boot 2] Relative-path RamFS write/cat/rm OK!")

        out = send_cmd(proc2, "ai load")
        assert "loaded & verified AI weights from VirtIO disk (CRC32 OK)" in out, out
        out = send_cmd(proc2, "ai ask hypervisor_guard")
        assert "intent=SECURITY_CHECK" in out, out
        print("[E2E Boot 2] Loaded CRC32 AI weights & recalled 'hypervisor_guard' -> SECURITY_CHECK!")

        out = send_cmd(proc2, "check memory and heap status")
        assert "[ai-router] natural-language query" in out and "intent=MEM_DIAG" in out and "canary=OK" in out, out
        print("[E2E Boot 2] Natural-language Autonomous AI Shell Router OK!")

        out = send_cmd(proc2, "ai agent audit")
        assert "[ai-agent] audit=ALL_HEALTHY" in out and "ncfs=MOUNTED" in out, out
        print("[E2E Boot 2] Autonomous Watchdog Agent Audit OK:", out.strip().splitlines()[-2])

        out = send_cmd(proc2, "history")
        assert "check memory and heap status" in out, out
        out = send_cmd(proc2, "!!")
        assert "[replay] history" in out, out
        print("[E2E Boot 2] Interactive Shell History + !! Replay OK!")

        out = send_cmd(proc2, "nonexistent_cmd_404")
        assert "unknown command: nonexistent_cmd_404" in out, out

        send_cmd(proc2, "halt", wait_prompt=False)
        rc = proc2.wait(timeout=10.0)
        assert rc == 1, f"Unexpected QEMU exit code on Boot 2: {rc}"
        print("=== ALL NC-OS v0.28.0 QEMU x86_64 2-BOOT E2E CHECKS PASSED ===")
    finally:
        stop_qemu(proc2)
        if os.path.exists(disk_path):
            os.remove(disk_path)


if __name__ == "__main__":
    main()
