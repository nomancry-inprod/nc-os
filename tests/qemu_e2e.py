#!/usr/bin/env python3
"""Real QEMU x86_64 E2E boot & interactive shell verifier for NC-OS."""
import os
import select
import subprocess
import sys
import time


def read_until(proc, marker, timeout=15.0):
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
            if marker.encode("ascii") in buf:
                return buf.decode("ascii", errors="replace")
        elif proc.poll() is not None:
            break
    raise TimeoutError(
        f"Timed out waiting for {marker!r}. Collected output:\n"
        + buf.decode("ascii", errors="replace")
    )


def send_cmd(proc, cmd, wait_prompt=True, timeout=10.0):
    proc.stdin.write((cmd + "\n").encode("ascii"))
    proc.stdin.flush()
    if wait_prompt:
        return read_until(proc, "nc-os> ", timeout=timeout)
    return ""


def main():
    iso_path = os.path.abspath("build/ncos.iso")
    if not os.path.exists(iso_path):
        print(f"ERROR: ISO not found at {iso_path}", file=sys.stderr)
        sys.exit(1)

    cmd = [
        "qemu-system-x86_64",
        "-cdrom", iso_path,
        "-m", "128M",
        "-nographic",
        "-no-reboot",
        "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04",
    ]
    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        bufsize=0,
    )

    try:
        boot_out = read_until(proc, "nc-os> ", timeout=20.0)
        assert "NC-OS v0.1.0 (x86_64 Bare-Metal AI Kernel)" in boot_out, boot_out
        assert "[init] 64-bit IDT + 8259A PIC remapped" in boot_out, boot_out
        assert "[init] Hardware interrupts enabled (STI)" in boot_out, boot_out
        print("[E2E] Booted NC-OS ISO cleanly in QEMU x86_64!")

        out = send_cmd(proc, "uname")
        assert "NC-OS 0.1.0 x86_64 bare-metal strict-c99" in out, out
        print("[E2E] uname OK")

        out = send_cmd(proc, "selftest")
        assert "[selftest] ALL PASSED" in out, out
        assert "[FAIL]" not in out, out
        print("[E2E] in-kernel selftest ALL PASSED (positive + negative)")

        out = send_cmd(proc, "uptime")
        assert "[uptime] ticks=" in out, out
        print("[E2E] PIT 100Hz timer IRQ0 OK:", out.strip().splitlines()[-2])

        out = send_cmd(proc, "mem")
        assert "canary=OK" in out, out
        print("[E2E] KHeap canary OK")

        out = send_cmd(proc, "spawn neural_agent")
        assert "spawned task 'neural_agent'" in out, out
        out = send_cmd(proc, "yield")
        assert "context switch completed" in out, out
        out = send_cmd(proc, "ps")
        assert "neural_agent" in out and "ai_watchdog" in out, out
        out = send_cmd(proc, "kill 0")
        assert "cannot kill pid 0" in out, out
        print("[E2E] Scheduler spawn/yield/ps + NEG kill PID 0 OK")

        out = send_cmd(proc, "write /demo/hello.txt HelloBareMetal")
        assert "wrote 14 bytes to /demo/hello.txt" in out, out
        out = send_cmd(proc, "cat /demo/hello.txt")
        assert "HelloBareMetal" in out, out
        out = send_cmd(proc, "rm /demo/hello.txt")
        assert "deleted /demo/hello.txt" in out, out
        out = send_cmd(proc, "rm /etc/motd")
        assert "cannot delete file" in out, out
        out = send_cmd(proc, "write /../escape bad")
        assert "failed to write file" in out, out
        print("[E2E] RamFS CRUD + NEG readonly & traversal guards OK")

        out = send_cmd(proc, "ai ask check memory heap usage")
        assert "intent=MEM_DIAG" in out, out
        out = send_cmd(proc, "ai train SECURITY_CHECK zero_day_shield")
        assert "trained intent=SECURITY_CHECK" in out, out
        out = send_cmd(proc, "ai ask zero_day_shield")
        assert "intent=SECURITY_CHECK" in out, out
        out = send_cmd(proc, "ai reflex")
        assert "[ai-reflex] level=NOMINAL" in out, out
        print("[E2E] Bare-metal Q16.16 AI classify + live online train + reflex OK")

        out = send_cmd(proc, "nonexistent_cmd_404")
        assert "unknown command: nonexistent_cmd_404" in out, out
        print("[E2E] NEG unknown command handling OK")

        send_cmd(proc, "halt", wait_prompt=False)
        rc = proc.wait(timeout=10.0)
        # isa-debug-exit exits with (val << 1) | 1 -> (0 << 1) | 1 == 1
        assert rc == 1, f"Unexpected QEMU exit code: {rc}"
        print(f"[E2E] Clean QEMU isa-debug-exit halt OK (exit_code={rc})")
        print("=== ALL QEMU x86_64 E2E CHECKS PASSED ===")
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                proc.kill()


if __name__ == "__main__":
    main()
