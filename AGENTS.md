# AGENTS.md — `nomancry-inprod/nc-os`

Bare-metal **x86_64 AI Operating System Kernel** (`v0.26.0`) built from scratch in **Strict ISO C99 + x86_64 GAS Assembly** (`-ffreestanding -nostdlib`, zero libc, zero FPU/SSE in kernel mode).

## Build & Test Commands
- `make clean && make all` — build kernel ELF, 18 Ring-3 GCC ELF64 coreutils in `/bin/`, and bootable ISO (`0 warnings / 0 errors`).
- `make test-host` — run host-side unit tests under AddressSanitizer + UBSan (`tests/host_tests.c`).
- `python3 tests/qemu_e2e.py` — run 2-boot QEMU x86_64 E2E suite (VirtIO-Blk, VirtIO-Net, Ring-3 `CR3`, IRQ0 preemption, live UDP AI-RPC, HTTP `/exec`, cold reboot persistence).
- `make run-disk` — boot interactively in QEMU with persistent `build/live_disk.img` and port forwards (`UDP :9000`, `TCP :8080`).

## Architecture Boundaries
- `arch/x86_64/`: Multiboot1 boot, 4-level paging, 64-bit GDT/TSS/IDT, 8259A PIC, 100 Hz PIT, PS/2 keyboard, CMOS RTC, `int 0x80` syscall gate, `iretq` usermode entry.
- `mm/`: 4 KiB bitmap PMM (`pmm.c`), canary-checked 2 MiB kernel heap (`kheap.c`), per-process `CR3` VMM (`vmm.c`) with hardware W^X + NX, lazy `SYS_BRK` demand paging, `SYS_MMAP`/`MUNMAP`, and refcounted shared memory IPC (`SYS_SHM_MAP`/`UNMAP`).
- `kernel/` & `sched/`: Preemptive PIT IRQ0 scheduler (`sched.c`, Ring-0 + Ring-3), ELF64 loader (`elf_loader.c`), per-PID FD tables (`fd.c`), IPC mailbox (`ipc.c`), syscall dispatcher (`syscall.c`), self-tests (`selftest.c`).
- `drivers/` & `fs/` & `net/`: PCI + Legacy VirtIO-Blk & VirtIO-Net, `RamFS`, persistent CRC32 `NCFS` mounted at `/mnt/ncfs`, Ethernet/ARP/IPv4/ICMP/UDP/TCP stack with UDP AI-RPC (`:9000`) and HTTP/1.0 server (`:8080`, `/ui`, `/exec`, `/status`, `/ps`, `/ls`).
- `ai/`: Pure-integer Q16.16 `NC-MLP-Q16`, 2-head quantized Tiny Transformer (`tiny_attn.c`), persistent vector RAG (`vec_mem.c`), EWMA reflex watchdog.
- `userland/`: Freestanding Userland C SDK (`ncos_user.h`, `crt0.S`, `user.ld`) + 18 GCC-compiled Ring-3 ELF64 binaries (`ups`, `uhead`, `ucp`, `ugrep`, `uwc`, `uls`, `ucat`, `umv`, `udate`, `ummap`, `usig`, `ufsmgr`, `shmdemo`, `spawndemo`, `aiclient`, `sysinfo`, `heapdemo`, `worker`).
- `shell/`: Interactive AI-native shell with pipelines, redirection, `sh` scripting, `/mnt/ncfs/rc.sh` boot autorun, quote-aware parsing, `if`/`for` control flow, and natural-language query routing.

## Guardrails
- Keep kernel code strictly freestanding ISO C99 (`-std=c99 -ffreestanding -nostdlib`) with zero FPU/SSE instructions in Ring-0.
- Validate every userland pointer range with `vmm_is_user_range_space` before dereferencing in `kernel/syscall.c`.
- Verify zero leaked PMM frames on Ring-3 process exit/kill and keep `make test-host` + `python3 tests/qemu_e2e.py` passing before pushing.
