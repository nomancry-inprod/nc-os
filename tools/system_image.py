"""Build the NC-OS UEFI disk and a sparse installer payload. Linux host only."""
import argparse
import fcntl
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import zlib

BUILD = Path("build")
IMAGE = BUILD / "installed.img"
ESP_OFFSET = 2048 * 512
SIZE = 128 * 1024 * 1024
ROOT_GUID = "4E434632-3412-4578-90AB-4E434F533032"
MENU = """if serial --unit=0 --speed=115200; then
    terminal_input serial console
    terminal_output serial console
fi
insmod all_video
set gfxpayload=1024x768x32,auto
set timeout=3
set default=0
menuentry 'NC-OS current' {
    multiboot2 /ncos.elf installed
    boot
}
menuentry 'NC-OS previous' {
    multiboot2 /prior.elf previous
    boot
}
menuentry 'NC-OS recovery (read-only)' {
    multiboot2 /prior.elf recovery
    boot
}
"""


def run(*args):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL)


def populate(folder, previous):
    disk = folder / "disk.img"
    esp = folder / "esp.img"
    with disk.open("xb") as f:
        f.truncate(SIZE)
    run("sgdisk", "-o", "-n1:2048:133119", "-t1:ef00", "-c1:EFI",
        "-n2:133120:262110", "-t2:" + ROOT_GUID, "-c2:NCFS2", disk)
    run("mkfs.fat", "-C", "-F", "32", "-n", "NCBOOT", esp, "65536")
    config = folder / "grub.cfg"
    with disk.open("rb") as source:
        source.seek(2 * 512 + 128 + 16)
        root_id = source.read(16).hex()
    config.write_text(MENU.replace(" installed\n", " installed " + root_id + "\n")
                      .replace(" previous\n", " previous " + root_id + "\n")
                      .replace(" recovery\n", " recovery " + root_id + "\n"))
    efi = folder / "BOOTX64.EFI"
    run("grub-mkstandalone", "-O", "x86_64-efi", "--locales=", "--fonts=",
        "--modules=part_gpt fat multiboot2 serial search_fs_file",
        "-o", efi, "boot/grub/grub.cfg=tools/uefi.cfg")
    run("mmd", "-i", esp, "::/EFI", "::/EFI/BOOT")
    run("mcopy", "-i", esp, efi, "::/EFI/BOOT/")
    run("mcopy", "-i", esp, config, "build/ncos.elf", "::/")
    run("mcopy", "-i", esp, previous, "::/prior.elf")
    with disk.open("r+b") as dst, esp.open("rb") as src:
        dst.seek(ESP_OFFSET)
        shutil.copyfileobj(src, dst)
    run("build/mkroot", disk)
    run("sgdisk", "-v", disk)
    return disk


def pack(disk, dest):
    # Strictly increasing sector numbers. The guest checks the count and CRC
    # before confirmation and reads back every written sector before success.
    records = bytearray()
    with disk.open("rb") as f:
        for lba in range(SIZE // 512):
            sector = f.read(512)
            if sector != bytes(512):
                records.extend(struct.pack("<I", lba))
                records.extend(sector)
    dest.write_bytes(struct.pack("<4sIII", b"NCIM", SIZE // 512,
                                 len(records) // 516, zlib.crc32(records)) + records)


def update(folder, image=IMAGE):
    # Work on a copy. Publish only after verifying both kernel files.
    if not image.is_file() or image.is_symlink() or not SIZE <= image.stat().st_size <= (1 << 41):
        raise ValueError("expected a powered-off NC-OS raw image")
    disk = folder / "candidate.img"
    run("grub-file", "--is-x86-multiboot2", "build/ncos.elf")
    shutil.copyfile(image, disk)
    run("build/mkroot", disk, "--check")
    esp = f"{disk}@@{ESP_OFFSET}"
    old = folder / "old.elf"
    run("mcopy", "-i", esp, "::/ncos.elf", old)
    run("grub-file", "--is-x86-multiboot2", old)
    run("mcopy", "-o", "-i", esp, old, "::/prior.elf")
    run("mcopy", "-o", "-i", esp, "build/ncos.elf", "::/ncos.elf")
    for name, original in [("ncos.elf", BUILD / "ncos.elf"), ("prior.elf", old)]:
        copy = folder / name
        run("mcopy", "-i", esp, "::/" + name, copy)
        if copy.read_bytes() != original.read_bytes():
            raise ValueError("kernel verification failed")
    run("build/mkroot", disk, "--check")
    shutil.copymode(image, disk)
    with disk.open("rb") as staged:
        os.fsync(staged.fileno())
    os.replace(disk, image)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=["disk", "installer", "update", "usb"])
    parser.add_argument("--image", type=Path, default=IMAGE, help="powered-off raw image for update only")
    parser.add_argument("--previous", type=Path, default=BUILD / "ncos.elf")
    args = parser.parse_args()
    if args.action != "update" and args.image != IMAGE:
        parser.error("--image is available only for offline update")
    if args.action == "update" and (not args.image.is_file() or args.image.is_symlink()):
        parser.error("only regular raw files are supported")
    location = args.image.parent if args.action == "update" else BUILD
    with tempfile.TemporaryDirectory(dir=location) as tmp:
        folder = Path(tmp)
        if args.action == "update":
            with args.image.open("r+b") as installed:
                fcntl.lockf(installed, fcntl.LOCK_EX | fcntl.LOCK_NB)
                if not os.path.samestat(os.fstat(installed.fileno()), args.image.stat()):
                    raise RuntimeError("disk changed during update")
                update(folder, args.image)
        else:
            run("grub-file", "--is-x86-multiboot2", args.previous)
            image = populate(folder, args.previous)
            if args.action == "disk":
                # Never replace an existing installation.
                os.link(image, IMAGE)
            else:
                pack(image, BUILD / "install.payload")
                if args.action == "usb":
                    usb = folder / "usb.img"
                    # A GPT removable drive with its own FAT32 system partition.
                    with usb.open("xb") as stream:
                        stream.truncate(68 << 20)
                    run("sgdisk", "-o", "-n1:2048:133119", "-t1:ef00", "-c1:NCUSB", usb)
                    esp = folder / "source.fat"
                    run("mkfs.fat", "-C", "-F", "32", "-n", "NCINSTALL", esp, "65536")
                    run("mmd", "-i", esp, "::/EFI", "::/EFI/BOOT")
                    boot = folder / "BOOTX64.EFI"
                    run("grub-mkstandalone", "-O", "x86_64-efi", "--locales=", "--fonts=",
                        "--modules=part_gpt fat multiboot2 serial search_fs_file",
                        "-o", boot, "boot/grub/grub.cfg=tools/usb.cfg")
                    run("mcopy", "-i", esp, boot, "::/EFI/BOOT/")
                    run("mcopy", "-i", esp, "build/ncos.elf", "build/install.payload", "::/")
                    with usb.open("r+b") as out, esp.open("rb") as source:
                        out.seek(ESP_OFFSET)
                        shutil.copyfileobj(source, out)
                    os.replace(usb, BUILD / "nc-os-usb.img")
