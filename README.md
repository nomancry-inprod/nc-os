# NC-OS

Bare-metal **x86_64 AI Operating System Kernel** built from scratch in **Strict ISO C99 + x86_64 GAS Assembly**, with zero external libraries (`-ffreestanding -nostdlib`, zero libc, zero FPU/SSE in kernel mode) and verified end-to-end on QEMU x86_64.

## Architecture (`v0.27.0`)

- **Boot & CPU (`arch/x86_64/`)**: Multiboot1 bootstrap → 4-level paging → 64-bit Long Mode, 64-bit GDT (Ring-0 + Ring-3 segments) + 16-byte TSS, 64-bit IDT + remapped 8259A PIC, 100 Hz 8254 PIT timer, PS/2 Keyboard (IRQ1), CMOS RTC UTC clock, and `int 0x80` software-interrupt syscall gate (DPL=3).
- **Memory (`mm/`)**:
  - 4 KiB bitmap Physical Memory Manager (`pmm.c`, 1024 frames = 4 MiB) with double-free and alignment guards.
  - 2 MiB Kernel Heap (`kheap.c`) with `0x4E434F53` magic canary verification.
  - Per-process 4-level x86_64 Virtual Memory Manager (`vmm.c`) with isolated `CR3` page tables, `IA32_EFER.NXE` + `CR0.WP`, supervisor-only kernel 1 GiB mapping, and hardware **W^X + NX** enforcement (Page 0 `R+X`, Pages 1..3 `R+W+NX`), per-process independent PMM pages, and **lazy Demand Paging** via `SYS_BRK` (`0x40004000..0x40010000` mapped on-demand on `#PF` with `invlpg`) plus **Hardware Shared Memory IPC** (`SYS_SHM_MAP`/`SYS_SHM_UNMAP`/`SYS_SIGSEND`/`SYS_SIGPOLL`/`SYS_CHDIR`/`SYS_GETCWD`/`SYS_MKDIR`/`SYS_UNLINK`/`SYS_MMAP`/`SYS_MUNMAP`/`SYS_TIME`/`SYS_RENAME`/`SYS_GETPPID`/`SYS_PS` at `0x40020000`, refcounted PMM frames shared across isolated `CR3` address spaces with zero leaked frames on teardown).
- **Preemptive Scheduler & IPC (`sched/`, `kernel/ipc.c`)**:
  - True hardware PIT IRQ0 preemptive context switching across **both Ring-0 and concurrent Ring-3 processes** (`ctx_switch` preserving callee-saved GPRs + `RFLAGS`, per-task `CR3` and dedicated `TSS.rsp0` IRQ stacks, verified via `ring3 mp`), priority task table, `sched_sleep_ms`, and kernel IPC mailbox bus.
- **Ring-3 Userland & ELF64 Loader (`kernel/elf_loader.c`, `arch/x86_64/usermode.S`)**:
  - Strict ELF64 validator/loader supporting `0x40000000` isolated `CR3` execution in hardware `CPL=3` via `iretq`, hardware `#PF`/`#GP`/`#UD`/`#DE` Ring-3 fault containment (`ring3 fault` kills offending user process safely without panicking the kernel), and `int 0x80` syscalls with user-pointer bounds validation (`SYS_UPTIME`, `SYS_GETPID`, `SYS_ACTIVE_TASKS`, `SYS_AI_REMEMBER`, `SYS_PRINT`, `SYS_EXIT`, plus POSIX-like `SYS_OPEN`, `SYS_READ`, `SYS_WRITE`, `SYS_CLOSE` backed by PID-isolated per-process FD tables in `kernel/fd.c` across RamFS/NCFS/stdin/stdout, `SYS_BRK` demand-paged heap via `ring3 brk`, `SYS_PIPE` kernel anonymous pipes via `ring3 pipe`, `SYS_SLEEP`/`SYS_WAIT` via `ring3 sleep`, `SYS_IPC_SEND`/`SYS_IPC_RECV`, `SYS_AI_ASK`/`SYS_AI_RECALL`, `SYS_SPAWN`/`SYS_KILL`/`SYS_DUP2`/`SYS_STAT`/`SYS_LISTDIR`/`SYS_SHM_MAP`/`SYS_SHM_UNMAP`/`SYS_SIGSEND`/`SYS_SIGPOLL`/`SYS_CHDIR`/`SYS_GETCWD`/`SYS_MKDIR`/`SYS_UNLINK`/`SYS_MMAP`/`SYS_MUNMAP`/`SYS_TIME`/`SYS_RENAME`/`SYS_GETPPID`/`SYS_PS`, and x86_64 SysV `argc`/`argv` user-stack ABI via `ring3 args` / `exec <bin> [args...]`).
  - Real freestanding **Userland C SDK** (`userland/ncos_user.h`, `userland/crt0.S`, `userland/user.ld`) compiling C99 programs (`sysinfo.c`, `heapdemo.c`, `aiclient.c`, `worker.c`, `spawndemo.c`, `ugrep.c`, `uwc.c`, `uls.c`, `ucat.c`, `shmdemo.c`, `usig.c`, `ufsmgr.c`, `ummap.c`, `udate.c`, `umv.c`, `ups.c`, `uhead.c`, `ucp.c`, `utail.c`, `usort.c`) with GCC into W^X-compliant Ring-3 ELF64 binaries embedded in `/bin/` and directly executable via `$PATH` resolution (`sysinfo`, `heapdemo`, `aiclient`, `spawndemo`, `cat /etc/motd | ugrep Strict`, plus `exec <path>`, Ring-3 `stdin (fd=0)` pipes, and zero-leak `kill <pid>`).
- **Storage & Filesystems (`drivers/pci.c`, `drivers/virtio_blk.c`, `fs/`)**:
  - PCI Bus 0 enumerator + Legacy VirtIO-Blk driver (`0x1AF4:0x1001`).
  - Hierarchical in-memory `RamFS` with directories (`/etc`, `/tmp`, `/bin`, `/home`, `mkdir`, `cd`, `pwd`, `cwd`-scoped `ls [path|-a]`, `grep`, `wc`), `..` traversal protection, and read-only guards.
  - Persistent CRC32-verified `NCFS` block filesystem (auto-mounts on boot, unified under `/mnt/ncfs` VFS mount point for standard `ls`/`cat`/`cp`/`mv`/`rm`/`grep`/`wc`/`>`/`>>`, survives cold reboots).
- **Networking, UDP AI-RPC & TCP HTTP/1.0 JSON Server (`drivers/virtio_net.c`, `net/net.c`)**:
  - Legacy VirtIO-Net PCI NIC driver (`0x1AF4:0x1000`, dual RX/TX virtqueues).
  - Ethernet + ARP client/responder + IPv4 + ICMP Echo (`net ping` → `10.0.2.2`) + RFC 768 UDP + RFC 793 TCP stack.
  - Background daemon listening on `UDP 10.0.2.15:9000` (`PING`, `ASK`, `RECALL`, `REMEMBER`, `ATTN`, `XFORM`, `STATUS`) and `TCP 10.0.2.15:8080` HTTP/1.0 Server (`GET /ui` bare-metal HTML dashboard + live interactive Web Terminal, `GET /status`, `/ps`, `/ls`, `/ask?q=...`, `/recall?q=...`, `/xform?q=...`, `POST /remember` with VirtIO-Blk RAG persistence, `POST /train` live online training, and `POST /exec` remote shell execution with `403` guard for `halt`/`reboot`, and `GET`/`POST /file?p=...` file API, with multi-segment TCP POST reassembly).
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

## License

MIT — see [LICENSE](LICENSE).
