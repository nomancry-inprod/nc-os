# NC-OS v0.2.0 — Bare-Metal x86_64 AI Operating System Kernel

`nc-os` is a zero-dependency, bare-metal **x86_64 AI OS kernel** built from scratch in **Strict ISO C99** (`-std=c99 -ffreestanding -Wall -Wextra -Wpedantic -Werror -mno-sse -mno-sse2`) and **x86_64 GAS Assembly**.

## Architecture

| Subsystem | Files | Description |
|---|---|---|
| **Bootloader & Long Mode** | `arch/x86_64/boot.S`, `linker.ld` | Multiboot1 header -> 32-bit protected mode -> 4-level paging (1 GiB 2 MiB huge pages) -> 64-bit GDT -> Long Mode -> `kernel_main()` |
| **Interrupts, Timer, RTC & I/O** | `arch/x86_64/idt.c`, `isr.S`, `pit.c`, `kbd.c`, `rtc.c`, `kernel/serial.c`, `vga.c`, `console.c` | 256-entry 64-bit IDT, 8259A PIC remapping, 100 Hz 8254 PIT timer, CMOS RTC UTC clock (`date`), PS/2 Keyboard IRQ1, 16550 UART COM1 + 80x25 VGA dual console |
| **Memory Management** | `mm/pmm.c`, `mm/kheap.c` | 4 KiB bitmap Physical Page Frame Allocator (4 MiB pool) + 2 MiB free-list kernel heap with 16-byte alignment, coalescing, magic canaries (`0x4E434F53`), and double-free/OOM guards |
| **Scheduler & IPC** | `sched/sched.c`, `arch/x86_64/switch.S`, `kernel/ipc.c` | x86_64 context switcher (`rbp, rbx, r12-r15, rsp`) with 8 KiB stacks, PIT tick accounting, `TASK_SLEEPING` wakeups, PID 0 protection, and kernel IPC mailbox bus |
| **PCI & VirtIO-Blk Storage** | `drivers/pci.c`, `drivers/virtio_blk.c`, `fs/ramfs.c` | PCI Bus 0 enumerator + Legacy VirtIO-Blk 512B sector I/O (`disk info/read/write`) + in-memory RamFS with readonly and `..` traversal guards |
| **Bare-Metal Q16.16 AI Core** | `include/q16.h`, `ai/neuro_core.c`, `ai/tiny_attn.c` | Pure integer **Q16.16** 2-layer residual MLP (`64 -> 16 ReLU -> 6` intents) with live online training (`ai train`), **CRC32-verified VirtIO disk persistence** (`ai save`/`ai load`), **Single-Head Scaled Dot-Product Self-Attention** (`ai attn`), and EWMA system reflex controller (`ai reflex`) |
| **Interactive Shell & Tests** | `shell/shell.c`, `kernel/selftest.c`, `tests/` | Dual VGA+Serial shell, in-kernel self-tests, host ASan+UBSan test suite, and automated 2-boot QEMU x86_64 E2E persistence verifier |

## Build & Run

### Prerequisites (Debian/Ubuntu)
```bash
sudo apt-get install gcc binutils make qemu-system-x86 grub-pc-bin grub-common xorriso mtools
```

### Build Kernel ELF + Bootable ISO
```bash
make all
```

### Boot in QEMU (with Persistent VirtIO-Blk Disk)
```bash
make run-disk
```
Or RAM-only without a disk:
```bash
make run
```

### Verify (Host ASan/UBSan + 2-Boot QEMU E2E Persistence)
```bash
make test-host
python3 tests/qemu_e2e.py
```
