"""USB keyboard input only. Serial is output-only. Use disposable QEMU raw media."""
import hashlib
import argparse
import json
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time

from qemu_e2e import read_until, stop_qemu

USB = Path("build/nc-os-usb.img")
OVMF = Path("/usr/share/OVMF")
SIZE = 256 << 20


class Guest:
    def __init__(self, folder, disk, install=False, entry=0, acpi=False, other=None):
        # Always reset NVRAM. No previous USB boot entry can help the disk.
        nvram = folder / "vars.fd"
        shutil.copyfile(OVMF / "OVMF_VARS_4M.fd", nvram)
        args = [
            "qemu-system-x86_64", "-machine", "q35", "-m", "512M", "-display", "none",
            "-serial", "stdio", "-monitor", "none", "-no-reboot",
            "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04",
            "-drive", f"if=pflash,format=raw,readonly=on,file={OVMF}/OVMF_CODE_4M.fd",
            "-drive", f"if=pflash,format=raw,file={nvram}",
            "-device", "qemu-xhci,id=usb", "-device", "usb-kbd,bus=usb.0",
        ]
        # Both SSDs have identical capacities and models. Only the serial
        # distinguishes the protected disk from the intended target.
        if other:
            args += ["-drive", f"if=none,id=control,file={other},format=raw",
                     "-device", "nvme,drive=control,serial=KEEP0001,bootindex=3"]
        args += ["-drive", f"if=none,id=ssd,file={disk},format=raw",
                 "-device", "nvme,drive=ssd,serial=NCVERIFY01,bootindex=2"]
        if acpi:
            pos = args.index("isa-debug-exit,iobase=0xf4,iosize=0x04")
            del args[pos-1:pos+1]
        if install:
            args += ["-drive", f"if=none,id=stick,file={USB},format=raw,readonly=on",
                     "-device", "usb-storage,id=source,bus=usb.0,drive=stick,removable=on,bootindex=1"]
        print("Starting", "USB + NVMe" if install else "NVMe only", flush=True)
        self.monitor, remote = socket.socketpair()
        args += ["-chardev", f"socket,id=qa,fd={remote.fileno()}",
                                                 "-mon", "chardev=qa,mode=control"]
        self.proc = subprocess.Popen(args, pass_fds=(remote.fileno(),), stdin=subprocess.DEVNULL,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
        remote.close()
        self.monitor.settimeout(10)
        self.stream = self.monitor.makefile("rb")
        try:
            assert "QMP" in json.loads(self.stream.readline())
            self.qmp("qmp_capabilities")
            if entry:
                read_until(self.proc, "NC-OS recovery", timeout=40)
                for _ in range(entry):
                    self.press("down")
                self.press("ret")
            marker = "disk name or cancel: " if install else "nc-os:/> "
            log = read_until(self.proc, marker, timeout=65)
            print("\n".join(x for x in log.splitlines() if any(
                s in x for s in ("[usb]", "[nvme]", "[root]", "[boot]", "LFB", "ACPI", "[video]"))), flush=True)
            assert "NCVERIFY01" in log and "xHCI" in log and "LFB ready" in log, log[-450:]
            assert "FADT + S5 ready" in log, log[-550:]
            if install:
                self.menu = log
                assert "Model: QEMU NVMe Ctrl" in log, log[-800:]
                if other:
                    assert "KEEP0001" in log and "nvme1 " in log, log[-750:]
                frame = folder / "screen.ppm"
                self.qmp("screendump", filename=str(frame))
                pixels = frame.read_bytes().split(b"\n", 3)[-1]
                assert pixels.count(bytes.fromhex("e2f3ff")) > 450, "no framebuffer console"
                print("UEFI framebuffer rendered console text", flush=True)
            if not install:
                assert ("read-only" if entry == 2 else "mounted rw") in log, log[-500:]
            if entry == 1:
                assert "[boot] previous kernel" in log
        except BaseException:
            self.close()
            raise

    def qmp(self, command, **args):
        self.monitor.sendall(json.dumps({"execute": command, "arguments": args}).encode() + b"\n")
        while True:
            reply = json.loads(self.stream.readline())
            if "event" not in reply:
                assert "return" in reply, reply
                return reply["return"]

    def press(self, key, shift=False):
        codes = (["shift"] if shift else []) + [key]
        self.qmp("send-key", keys=[{"type": "qcode", "data": c} for c in codes], **{"hold-time": 45})
        time.sleep(0.125)

    def type(self, line):
        for ch in line:
            code = {" ": "spc", "/": "slash", ">": "dot", ".": "dot", "-": "minus"}.get(ch, ch.lower())
            self.press(code, ch.isupper() or ch == ">")
        self.press("ret")

    def cmd(self, line, expected):
        self.type(line)
        out = read_until(self.proc)
        assert expected in out, out
        print(out.strip()[:128], flush=True)

    def close(self):
        stop_qemu(self.proc)
        self.stream.close()
        self.monitor.close()


def install(folder, disk, other, outcome="success"):
    guest = Guest(folder, disk, install=True, other=other)
    try:
        guest.type("nvme1")
        picked = read_until(guest.proc, "exact Model: ")
        assert "nvme1 " in picked and "NCVERIFY01" in picked and "KEEP0001" not in picked, picked
        guest.type("Wrong Model" if outcome == "model" else "QEMU NVMe Ctrl")
        if outcome != "model":
            read_until(guest.proc, "exact Serial: ")
            guest.type("KEEP0001" if outcome == "serial" else "NCVERIFY01")
            if outcome != "serial":
                read_until(guest.proc, "ERASE nvme1 or cancel: ")
                guest.type("cancel" if outcome == "cancel" else "ERASE nvme1")
        log = read_until(guest.proc, "Enter to power off.", timeout=300)
        print(outcome, log[-550:], flush=True)
        if outcome == "success":
            assert "[erase] all logical sectors verified zero" in log and "[install] verified" in log
            guest.qmp("device_del", id="source")
        else:
            assert "[install] stopped" in log and "[erase]" not in log, log
        guest.press("ret")
        assert guest.proc.wait(timeout=8) == (1 if outcome == "success" else 3)
    finally:
        guest.close()


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").digest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save-installed", type=Path, help="export the pristine verified disk")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        disk = folder / "ssd.raw"
        with disk.open("xb") as image:
            image.truncate(SIZE)
        usb_digest = digest(USB)
        assert "No problems found" in subprocess.check_output(["sgdisk", "-v", USB], text=True)
        # An old partition map and data far beyond both GPTs must be erased.
        subprocess.run(["sgdisk", "-o", "-n1:2048:131071", "-t1:0700", disk], check=True)
        marker = b"preexisting filesystem contents" * 16
        with disk.open("r+b") as stream:
            for pos in (4096 * 512, SIZE // 2, SIZE - 65536):
                stream.seek(pos)
                stream.write(marker)
        other = folder / "do-not-touch.raw"
        with other.open("xb") as guard:
            guard.write(b"NEVER ERASE ME")
            guard.truncate(SIZE)
        control_hash = digest(other)
        old_hash = digest(disk)
        for outcome in ("model", "serial", "cancel"):
            install(folder, disk, other, outcome)
            assert digest(disk) == old_hash and digest(other) == control_hash, outcome
            print("Both SSDs unchanged:", outcome, flush=True)
        install(folder, disk, other)
        assert digest(other) == control_hash
        with disk.open("rb") as stream:
            data = stream.read()
            assert marker not in data and data[SIZE//2:SIZE//2+4096] == bytes(4096)
            del data
        assert usb_digest == digest(USB)
        validation = subprocess.check_output(["sgdisk", "-v", disk], text=True)
        assert "No problems found" in validation, validation
        with disk.open("rb") as f:
            f.seek(133120 * 512 + 1048576 + 12)
            blocks = int.from_bytes(f.read(4), "little")
            assert blocks == (SIZE // 512 - 133120 - 33 - 2048) // 8 and blocks > 32768
        if args.save_installed:
            with args.save_installed.open("xb") as exported, disk.open("rb") as installed:
                shutil.copyfileobj(installed, exported)
        guest = Guest(folder, disk, acpi=True)
        try:
            guest.cmd("fsck", "NCFS2 OK")
            guest.cmd("echo nvmeproof > /home/test", "")
            guest.cmd("cat /home/test", "nvmeproof")
            guest.type("halt")
            read_until(guest.proc, "[ACPI] S5 request", timeout=8)
            assert guest.proc.wait(timeout=8) == 0
        finally:
            guest.close()
        # Exercise the offline updater on a non-template capacity, preserving data.
        subprocess.run(["python3", "tools/system_image.py", "update", "--image", disk], check=True)
        for entry in [0, 1, 2]:
            before = digest(disk)
            guest = Guest(folder, disk, entry=entry)
            try:
                if entry == 2:
                    guest.cmd("echo lost > /home/test", "")
                guest.cmd("cat /home/test", "nvmeproof")
                guest.cmd("fsck", "NCFS2 OK")
                guest.type("reboot" if entry == 0 else "halt")
                if entry == 0:
                    read_until(guest.proc, "[ACPI] reset", timeout=8)
                    assert guest.proc.wait(timeout=8) == 0
                else:
                    assert guest.proc.wait(timeout=8) == 1
            finally:
                guest.close()
            if entry == 2:
                assert before == digest(disk)
        # Boot the chosen SSD with both drives connected, using the partition GUID.
        guest = Guest(folder, disk, other=other)
        try:
            guest.cmd("cat /home/test", "nvmeproof")
            guest.type("halt")
            assert guest.proc.wait(timeout=8) == 1
        finally:
            guest.close()
        assert digest(other) == control_hash
        print("Unselected NVMe unchanged; GUID boot with two drives passed")
        print("USB install, NVMe-only cold boots, persistence, fallback, recovery and erase safeguards passed")


if __name__ == "__main__":
    main()
