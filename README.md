# NC-OS

Bare-metal **x86_64 AI Operating System Kernel** built from scratch in **Strict ISO C99 + x86_64 GAS Assembly**, with zero external libraries (`-ffreestanding -nostdlib`, zero libc, zero FPU/SSE in kernel mode) and verified end-to-end on QEMU x86_64.

## Architecture (`v0.26.0`)

- **Boot & CPU (`arch/x86_64/`)**: Multiboot1 bootstrap → 4-level paging → 64-bit Long Mode, 64-bit GDT (Ring-0 + Ring-3 segments) + 16-byte TSS, 64-bit IDT + remapped 8259A PIC, 100 Hz 8254 PIT timer, PS/2 Keyboard (IRQ1), CMOS RTC UTC clock, and `int 0x80` software-interrupt syscall gate (DPL=3).
- **Memory (`mm/`)**:
  - 4 KiB bitmap Physical Memory Manager (`pmm.c`, 1024 frames = 4 MiB) with double-free and alignment guards.
  - 2 MiB Kernel Heap (`kheap.c`) with `0x4E434F53` magic canary verification.
  - Per-process 4-level x86_64 Virtual Memory Manager (`vmm.c`) with isolated `CR3` page tables, `IA32_EFER.NXE` + `CR0.WP`, supervisor-only kernel 1 GiB mapping, and hardware **W^X + NX** enforcement (Page 0 `R+X`, Pages 1..3 `R+W+NX`), per-process independent PMM pages, and **lazy Demand Paging** via `SYS_BRK` (`0x40004000..0x40010000` mapped on-demand on `#PF` with `invlpg`) plus **Hardware Shared Memory IPC** (`SYS_SHM_MAP`/`SYS_SHM_UNMAP`/`SYS_SIGSEND`/`SYS_SIGPOLL`/`SYS_CHDIR`/`SYS_GETCWD`/`SYS_MKDIR`/`SYS_UNLINK`/`SYS_MMAP`/`SYS_MUNMAP`/`SYS_TIME`/`SYS_RENAME`/`SYS_GETPPID`/`SYS_PS` at `0x40020000`, refcounted PMM frames shared across isolated `CR3` address spaces with zero leaked frames on teardown).
- **Preemptive Scheduler & IPC (`sched/`, `kernel/ipc.c`)**:
  - True hardware PIT IRQ0 preemptive context switching across **both Ring-0 and concurrent Ring-3 processes** (`ctx_switch` preserving callee-saved GPRs + `RFLAGS`, per-task `CR3` and dedicated `TSS.rsp0` IRQ stacks, verified via `ring3 mp`), priority task table, `sched_sleep_ms`, and kernel IPC mailbox bus.
- **Ring-3 Userland & ELF64 Loader (`kernel/elf_loader.c`, `arch/x86_64/usermode.S`)**:
  - Strict ELF64 validator/loader supporting `0x40000000` isolated `CR3` execution in hardware `CPL=3` via `iretq`, hardware `#PF`/`#GP`/`#UD`/`#DE` Ring-3 fault containment (`ring3 fault` kills offending user process safely without panicking the kernel), and `int 0x80` syscalls with user-pointer bounds validation (`SYS_UPTIME`, `SYS_GETPID`, `SYS_ACTIVE_TASKS`, `SYS_AI_REMEMBER`, `SYS_PRINT`, `SYS_EXIT`, plus POSIX-like `SYS_OPEN`, `SYS_READ`, `SYS_WRITE`, `SYS_CLOSE` backed by PID-isolated per-process FD tables in `kernel/fd.c` across RamFS/NCFS/stdin/stdout, `SYS_BRK` demand-paged heap via `ring3 brk`, `SYS_PIPE` kernel anonymous pipes via `ring3 pipe`, `SYS_SLEEP`/`SYS_WAIT` via `ring3 sleep`, `SYS_IPC_SEND`/`SYS_IPC_RECV`, `SYS_AI_ASK`/`SYS_AI_RECALL`, `SYS_SPAWN`/`SYS_KILL`/`SYS_DUP2`/`SYS_STAT`/`SYS_LISTDIR`/`SYS_SHM_MAP`/`SYS_SHM_UNMAP`/`SYS_SIGSEND`/`SYS_SIGPOLL`/`SYS_CHDIR`/`SYS_GETCWD`/`SYS_MKDIR`/`SYS_UNLINK`/`SYS_MMAP`/`SYS_MUNMAP`/`SYS_TIME`/`SYS_RENAME`/`SYS_GETPPID`/`SYS_PS`, and x86_64 SysV `argc`/`argv` user-stack ABI via `ring3 args` / `exec <bin> [args...]`).
  - Real freestanding **Userland C SDK** (`userland/ncos_user.h`, `userland/crt0.S`, `userland/user.ld`) compiling C99 programs (`sysinfo.c`, `heapdemo.c`, `aiclient.c`, `worker.c`, `spawndemo.c`, `ugrep.c`, `uwc.c`, `uls.c`, `ucat.c`, `shmdemo.c`, `usig.c`, `ufsmgr.c`, `ummap.c`, `udate.c`, `umv.c`, `ups.c`, `uhead.c`, `ucp.c`) with GCC into W^X-compliant Ring-3 ELF64 binaries embedded in `/bin/` and directly executable via `$PATH` resolution (`sysinfo`, `heapdemo`, `aiclient`, `spawndemo`, `cat /etc/motd | ugrep Strict`, plus `exec <path>`, Ring-3 `stdin (fd=0)` pipes, and zero-leak `kill <pid>`).
- **Storage & Filesystems (`drivers/pci.c`, `drivers/virtio_blk.c`, `fs/`)**:
  - PCI Bus 0 enumerator + Legacy VirtIO-Blk driver (`0x1AF4:0x1001`).
  - Hierarchical in-memory `RamFS` with directories (`/etc`, `/tmp`, `/bin`, `/home`, `mkdir`, `cd`, `pwd`, `cwd`-scoped `ls [path|-a]`, `grep`, `wc`), `..` traversal protection, and read-only guards.
  - Persistent CRC32-verified `NCFS` block filesystem (auto-mounts on boot, unified under `/mnt/ncfs` VFS mount point for standard `ls`/`cat`/`cp`/`mv`/`rm`/`grep`/`wc`/`>`/`>>`, survives cold reboots).
- **Networking, UDP AI-RPC & TCP HTTP/1.0 JSON Server (`drivers/virtio_net.c`, `net/net.c`)**:
  - Legacy VirtIO-Net PCI NIC driver (`0x1AF4:0x1000`, dual RX/TX virtqueues).
  - Ethernet + ARP client/responder + IPv4 + ICMP Echo (`net ping` → `10.0.2.2`) + RFC 768 UDP + RFC 793 TCP stack.
  - Background daemon listening on `UDP 10.0.2.15:9000` (`PING`, `ASK`, `RECALL`, `REMEMBER`, `ATTN`, `XFORM`, `STATUS`) and `TCP 10.0.2.15:8080` HTTP/1.0 Server (`GET /ui` bare-metal HTML dashboard + live interactive Web Terminal, `GET /status`, `/ps`, `/ls`, `/ask?q=...`, `/recall?q=...`, `/xform?q=...`, `POST /remember` with VirtIO-Blk RAG persistence, `POST /train` live online training, and `POST /exec` remote shell execution with `403` guard for `halt`/`reboot`, with multi-segment TCP POST reassembly).
- **Pure-Integer Q16.16 AI Core (`ai/`)**:
  - `NC-MLP-Q16` (`64 → 16 ReLU → 6` + residual linear skip layer) with live online training (`ai train`) and CRC32 VirtIO-Blk persistence (`ai save` / `ai load`).
  - Single-Head Self-Attention (`ai attn`) and **2-Head Quantized Tiny Transformer Block** (`ai xform`: 2-head MHA + residual + Q16 LayerNorm + ReLU FFN).
  - Persistent Q16.16 Associative Vector Memory / In-Kernel RAG (`ai remember` / `ai recall`, auto-persisted with CRC32 to sectors `32..36` and auto-loaded on boot).
  - Closed-loop EWMA reflex watchdog (`ai reflex`, `ai agent`, `ai agent audit`).
- **AI-Native Interactive Shell (`shell/shell.c`)**:
  - Dynamic `cwd`-aware prompt (`nc-os:/path> `), shell script runner (`sh <script>`) with automatic `/mnt/ncfs/rc.sh` boot script execution, environment variables (`env`, `export`, `unset`, `$VAR` expansion), background Ring-3 jobs (`&`, `jobs`, `wait <pid>`), Multi-stage Unix shell pipelines (`cmd1 | cmd2 | cmd3`), command chaining (`;`, `&&`, `||`), quote-aware parser (`'...'`/`"..."`), control flow (`if ...; then ...; else ...; fi`, `for VAR in ...; do ...; done`), `sleep`, `test` (`-f`, `-d`, `=`, `!=`), and `$?` exit status and output redirection (`>`, `>>`) via kernel console capture, `cp`/`mv`/`echo`/`grep`/`wc`, automatic natural-language query router (`? <query>` or direct multi-word sentences), command history (`history`, `!!`, `!N`, Up/Down arrows), `TAB` command completion, and built-in `selftest`.

## Disk Layout (VirtIO-Blk)

| Sectors | Contents |
| --- | --- |
| `8..23` | `NCAI` — CRC32-protected `NC-MLP-Q16` neural weights |
| `32..36` | `NCMM` — CRC32-protected Q16.16 Vector RAG memory (auto-loaded on boot) |
| `64..195` | `NCFS` — Persistent CRC32 block filesystem (superblock, directory, 16 × 4 KiB blocks) |

## Build & Verification

Requirements: `gcc`, `ld`, `grub-mkrescue`, `xorriso`, `mtools`, `qemu-system-x86_64`, `python3`.

```bash
# 1. Build kernel ELF + bootable ISO (strict ISO C99, 0 warnings)
make clean && make all

# 2. Run host-side unit tests with AddressSanitizer + UBSan
make test-host

# 3. Run 2-boot QEMU x86_64 E2E suite (VirtIO-Blk, VirtIO-Net, Ring-3 CR3, IRQ0 Preemption, Live UDP AI-RPC, Cold Reboot)
python3 tests/qemu_e2e.py

# 4. Boot interactively in QEMU with persistent disk & UDP AI-RPC port forward
make run-disk
```

## Ask a host model from QEMU

Run Ollama on the same host as QEMU (inside the same Linux distribution if
using WSL). Start `ollama serve` if needed, then run `ollama pull qwen2.5:0.5b`.
For a cold start, preload with `ollama run qwen2.5:0.5b ""`.
Boot with `make run-disk` and type `ai llm What is 12 plus 5?` in NC-OS.

Each prompt is a separate non-streaming POST to `10.0.2.2:11434/api/generate`
via QEMU user networking. The shell waits up to 30 seconds for TCP, accepts
HTTP replies below 32 KiB and decoded answers below 16 KiB. Other network
services pause while this synchronous request owns the receive queue.

After `make iso`, run `python3 tests/qemu_llm.py --live` with Ollama running.
For the standalone mock test, use `python3 tests/qemu_llm.py` with port 11434
free on loopback. It checks request contents, multi-packet replies, HTTP
failure, timeout and recovery.

## USB installation to NVMe (UEFI x86_64)

The NVMe profile is tested on QEMU q35 with OVMF. The legacy VirtIO ISO
instructions below use a different installer. On Linux or WSL Ubuntu 24.04
use the packages below, then run `make usb-image`. The output
`build/nc-os-usb.img` is a raw removable drive with GPT, FAT32 and
`EFI/BOOT/BOOTX64.EFI`. The firmware and GRUB load the kernel and payload
into RAM. No USB storage driver is needed after that handoff.

### Reproduce without physical media

- `make test-nvme` runs `tests/qemu_nvme.py` on a disposable 256 MiB raw
  file. It attaches the installer as read-only USB mass storage, injects
  xHCI keyboard events over QMP with serial input disconnected, checks
  the framebuffer and installer output, and detaches USB at the power-off
  prompt. It starts new QEMU processes with freshly initialized OVMF variables,
  the NVMe controller and a keyboard. There is no ISO, USB storage, VirtIO
  disk or host drive in those cold boots. The test checks GPT, volume size,
  power off/reset, persistent data, the updater, both alternate GRUB entries,
  recovery disk hashes, and refusal of a second install.
- To export the result before test files are created, run `make usb-image` then
  `python3 tests/qemu_nvme.py --save-installed build/nc-os-nvme.img`.
  The exporter requires a new file. `make run-nvme` boots this file directly.
  `halt` uses ACPI S5 when supported. `reboot` uses the FADT reset register
  and falls back to the keyboard controller.
- Offline updates of a powered-off raw **file** use `make update-nvme-image`.
  This requires space for a staged copy. The updater checks GPT and NCFS2,
  verifies the kernel rotation, then publishes the copy. It rejects block devices.
  Build with `make usb-image PREVIOUS=/path/to/tested-nvme.elf` to ship a
  known-good fallback. Otherwise the first install uses two copies of the
  same kernel until an update. Recovery mounts NCFS2 read-only and skips
  automatic shell scripts. Use `fsck` for checks without repair.

### First hardware profile (physical systems unverified)

Use x86_64 UEFI with Secure Boot disabled and a 32-bit RGB framebuffer.
The bootloader and modules must fit below the kernel's initial 1 GiB mapping.
The drivers use firmware-configured PCI BARs on segment 0, identity DMA
without IOMMU translation and the legacy PIC/PIT. This profile requires
one directly visible NVMe controller with one active namespace, 512-byte
logical sectors without metadata, 128 MiB through 2 TiB. SATA, 4Kn, RAID/VMD,
multiple NVMe controllers and dual boot are unsupported. Use a directly
attached USB HID boot keyboard on xHCI, US layout. Hubs, Bluetooth, hot-plug
and arbitrary laptop keyboards are outside this profile. Serial 115200 is
optional. ACPI supports fixed System I/O power registers, a static S5 package
and an I/O reset register. Manual power-off may be required on other firmware.

1. Write the **USB image** to a spare flash drive as a raw image (DD mode).
   Imaging replaces its contents. Use the UEFI removable-media boot menu.
2. Connect only one disposable, zero-filled NVMe target. Check the printed
   model, serial, MiB and sector count. Choose `nvme0`, then type `INSTALL nvme0`
   with that capitalization. A different answer cancels. The entire namespace
   is checked for zero bytes before writing. A disk with no partitions can
   still contain nonzero data. Unreadable or nonzero media are refused.
3. GPT uses a 64 MiB FAT32 ESP and a second partition extending to the last
   usable LBA. NCFS2 reserves its first MiB for legacy data. Installation
   verifies ESP writes, both GPT copies, NCFS2 and NVMe flushes. At the
   verified prompt remove the flash drive, press Enter, then start the PC and
   select the SSD's UEFI entry. The ESP contains the standard fallback loader.
   GRUB passes the root partition GUID to the kernel, which checks it on mount.
4. At the shell, use `disk info` and `fsck`. Try `echo saved > /home/test`,
   power off, boot again and run `cat /home/test`. The new multi-page allocation
   map covers the selected volume, but NCFS2 still has 1,024 inodes and
   12 direct 4 KiB blocks per file. The existing shell and FD buffers impose
   smaller limits. This remains a development OS.

## Legacy VirtIO installation in QEMU

Use Linux or WSL Ubuntu 24.04 with the compiler and QEMU tools above plus
`ovmf grub-efi-amd64-bin grub-pc-bin grub-common xorriso mtools dosfstools gdisk`.
This profile targets UEFI x86_64, Secure Boot off, one legacy PCI VirtIO disk,
128 MiB, 512-byte sectors. Use the serial console at 115200 baud. The live ISO
and its 1 MiB NCFS v1 regression disk are separate.

### Fresh installation

1. `make run-installer` builds `build/installer.iso`, attaches a blank
   `build/installed.img` if missing and boots the ISO. Select `vda` and confirm
   with `INSTALL vda`. Any other line cancels. Nonzero media are refused.
2. Wait for `[install] verified`. The guest scans the disk, deploys a sparse
   preformatted image, reads back written sectors and checks GPT and NCFS2.
   If interrupted, retry on a fresh blank image.
3. `make run-installed` boots the disk alone. Alternatively, on a fresh build
   use `make disk-image` to create a populated image directly. Both this target
   and `make clean` preserve existing installations. Cancellation leaves an
   empty image available for retrying the installer. QEMU's isa-debug-exit
reports guest halt as host status 1, so Make may print Error 1 after a clean
halt. The guest prints its installation result before exiting.

When launching manually, attach the raw image as VirtIO with OVMF and a
separate writable copy of `/usr/share/OVMF/OVMF_VARS_4M.fd`. Keep the ISO
detached for disk boots. The first partition is a 64 MiB FAT32 ESP with
GRUB, the menu and two kernel slots. The second contains NCFS2 after a 1 MiB
reserved prefix for sector commands and AI persistence. Both GPT copies and
the exact supported layout are checked before allowing writes.

### Persistence and recovery

- `/home`, new files in `/etc`, `/etc/hostname` and `/mnt/ncfs` persist.
  Read-only `/bin` programs, `/etc/motd` and `/etc/model.info` are embedded
  in the kernel. `/tmp` is RAM-backed. Try `echo stable > /home/test`,
  `halt`, start again and run `ucat /home/test`.
- With QEMU stopped, `make update-installed` stages a disk copy, checks the
  filesystem, rotates the current kernel into the previous slot, verifies
  both kernel files and replaces the raw image atomically. A fresh install
  duplicates the initial kernel unless you pass `PREVIOUS=/path/to/compatible.elf`
  when creating the image or ISO.
- In GRUB select *previous* for the older kernel or *recovery* to disable
  persistent writes and skip the startup script. `fsck` checks both GPT
  copies, NCFS2 superblocks, bitmaps, inode checksums, file data and directory
  references. It diagnoses without repairing. A failed check on a mountable
  volume forces read-only mode. An invalid GPT or loss of both superblocks
  leaves the shell in RAM-only mode. No journal or v1 migration is included.

`make test-installed` runs the ISO, reboot, update, corruption, fallback and
recovery tests on temporary raw files. Allow several minutes under emulation.

## License

MIT — see [LICENSE](LICENSE).
