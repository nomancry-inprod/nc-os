"""Exercise only temporary raw files. Never boot a user's installed disk here."""
import hashlib
from pathlib import Path
import shutil
import runpy
import subprocess
import tempfile

from qemu_e2e import read_until, send_cmd, stop_qemu


def boot(path, iso=False, entry=0, readonly=False):
    nvram = path.with_suffix(".vars")
    if not nvram.exists():
        shutil.copyfile("/usr/share/OVMF/OVMF_VARS_4M.fd", nvram)
    args = [
        "qemu-system-x86_64", "-m", "256M", "-display", "none", "-monitor", "none",
        "-serial", "stdio", "-no-reboot", "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04",
        "-drive", "if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd",
        "-drive", f"if=pflash,format=raw,file={nvram}",
        "-drive", f"file={path},if=virtio,format=raw",
    ]
    if iso:
        args.extend(["-boot", "order=d", "-cdrom", "build/installer.iso"])
    proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, bufsize=0)
    try:
        if iso:
            log = read_until(proc, "Target (vda or cancel): ", timeout=40)
            assert "262144" in log, log
        else:
            if entry:
                read_until(proc, "NC-OS recovery", timeout=30)
                proc.stdin.write(b"\x1b[B" * entry + b"\r")
            log = read_until(proc, "nc-os:/> ", timeout=60)
            print([line for line in log.splitlines() if "[root]" in line], flush=True)
            assert ("[root] NCFS2 read-only" if entry == 2 or readonly else "[root] NCFS2 mounted rw") in log, log
            if entry == 1:
                assert "[boot] previous kernel" in log
        return proc
    except BaseException:
        stop_qemu(proc)
        raise


def install(path, cancel=False, nonblank=False):
    proc = boot(path, iso=True)
    try:
        send_cmd(proc, "vda", wait_prompt=False)
        read_until(proc, "to erase and install: ")
        send_cmd(proc, "cancel" if cancel else "INSTALL vda", wait_prompt=False)
        log = read_until(proc, "[nc-os] halting", timeout=240)
        assert ("[install] stopped" if cancel or nonblank else "[install] verified") in log, log
        if nonblank:
            assert "refusing nonempty" in log, log
        print(log[-200:], flush=True)
        assert proc.wait(timeout=5) == (3 if cancel or nonblank else 1)
    finally:
        stop_qemu(proc)


def protected(path):
    with path.open("rb") as f:
        start = f.read(133120 * 512)
        f.seek(-33 * 512, 2)
        return hashlib.sha256(start + f.read()).digest()


def session(path, entry, commands, readonly=False):
    proc = boot(path, entry=entry, readonly=readonly)
    try:
        for command, marker in commands:
            out = send_cmd(proc, command)
            assert marker in out, out
        send_cmd(proc, "halt", wait_prompt=False)
        assert proc.wait(timeout=5) == 1
    finally:
        stop_qemu(proc)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "target.img"
        with path.open("xb") as disk:
            disk.truncate(128 << 20)
        before = hashlib.sha256(path.read_bytes()).digest()
        install(path, cancel=True)
        assert hashlib.sha256(path.read_bytes()).digest() == before
        install(path)
        validation = subprocess.check_output(["sgdisk", "-v", path], text=True)
        assert "No problems found" in validation, validation
        # A confirmed install must still refuse nonblank media before any write.
        digest = hashlib.sha256(path.read_bytes()).digest()
        install(path, nonblank=True)
        assert hashlib.sha256(path.read_bytes()).digest() == digest
        sentinel = protected(path)
        session(path, 0, [("fsck", "NCFS2 OK"), ("echo stable > /home/test", ""),
                          ("echo laptop > /etc/hostname", ""), ("echo volatile > /tmp/test", ""),
                          ("ncfs write marker persisted", ""), ("disk write 2048 blocked", "failed"), ("fsck", "NCFS2 OK")])
        assert protected(path) == sentinel
        # With the primary superblock erased, even its backup LBA is lost.
        # Use the verified volume size and disallow all writes on degraded boot.
        damaged = Path(tmp) / "damaged.img"
        shutil.copyfile(path, damaged)
        with damaged.open("r+b") as f:
            f.seek((133120 + 2048) * 512)
            f.write(bytes(4096))
        digest = hashlib.sha256(damaged.read_bytes()).digest()
        session(damaged, 0, [("fsck", "failed"), ("cat /home/test", "stable"),
                              ("echo lost > /home/test", ""), ("cat /home/test", "stable")],
                readonly=True)
        assert hashlib.sha256(damaged.read_bytes()).digest() == digest
        # The offline updater must keep the old kernel, preserve NCFS2
        # and reject a damaged GPT before publishing its staged copy.
        updater = runpy.run_path("tools/system_image.py")
        update = updater["update"]
        work = Path(tmp) / "stage"
        work.mkdir()
        root_hash = hashlib.sha256(path.read_bytes()[133120 * 512:]).digest()
        update(work, path)
        assert hashlib.sha256(path.read_bytes()[133120 * 512:]).digest() == root_hash
        session(path, 0, [("cat /home/test", "stable"), ("ucat /etc/hostname", "laptop"),
                          ("cat /tmp/test", "not found"), ("ucat /mnt/ncfs/marker", "persisted"), ("cat /mnt/ncfs/marker", "persisted")])
        backup = Path(tmp) / "fallback.img"
        shutil.copyfile(path, backup)
        subprocess.run(["mdel", "-i", f"{backup}@@1048576", "::/ncos.elf"], check=True)
        session(backup, 1, [("cat /home/test", "stable")])
        before = hashlib.sha256(path.read_bytes()).digest()
        session(path, 2, [("echo bad > /home/test", ""), ("ncfs write marker bad", ""),
                          ("cat /home/test", "stable"), ("fsck", "NCFS2 OK")])
        assert hashlib.sha256(path.read_bytes()).digest() == before
        with path.open("r+b") as damaged_gpt:
            damaged_gpt.seek(512 + 16)
            damaged_gpt.write(bytes(4))
        digest = hashlib.sha256(path.read_bytes()).digest()
        try:
            update(work, path)
        except subprocess.CalledProcessError:
            pass
        else:
            raise AssertionError("damaged GPT accepted")
        assert hashlib.sha256(path.read_bytes()).digest() == digest
        print("Installed disk, update, reboot, previous kernel and read-only recovery passed")


if __name__ == "__main__":
    main()
