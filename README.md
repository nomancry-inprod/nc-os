# NC-OS v0.1.0 — Bare-Metal x86_64 AI Operating System Kernel

NC-OS is a zero-dependency, bare-metal **x86_64 AI OS kernel** built completely from scratch in **Strict ISO C99** (`-std=c99 -ffreestanding -Wall -Wextra -Wpedantic -Werror -mno-sse -mno-sse2`) and **x86_64 GAS Assembly**.

## Architecture

| Subsystem | Files | Description |
|---|---|---|
| **Bootloader & Long Mode** | `arch/x86_64/boot.S`, `linker.ld` | Multiboot1 header -> 32-bit protected mode -> 4-level paging (1 GiB 2 MiB huge pages) -> 64-bit GDT -> Long Mode -> `kernel_main()` |
| **Interrupts, Timer & I/O** | `arch/x86_64/idt.c`, `isr.S`, `pit.c`, `kbd.c`, `kernel/serial.c`, `vga.c`, `console.c` | 256-entry 64-bit IDT, 8259A PIC remapping, 100 Hz 8254 PIT timer, PS/2 Keyboard IRQ1, 16550 UART COM1 + 80x25 VGA dual console |
| **Memory Manager** | `mm/kheap.c` | 2 MiB free-list kernel heap with 16-byte alignment, coalescing, magic canaries (`0xAE74E205`), double-free / foreign-pointer / OOM rejection |
| **Task Scheduler** | `sched/sched.c`, `arch/x86_64/switch.S` | Cooperative x86_64 context switcher saving/restoring System V callee-saved registers (`rbp, rbx, r12-r15, rsp`) with dedicated 8 KiB stacks and PID 0 protection |
| **Virtual Filesystem** | `fs/ramfs.c` | In-memory RamFS with `/etc/motd`, `/etc/model.info`, CRUD operations, readonly guards, and `..` path-traversal rejection |
| **Bare-Metal AI Core** | `include/q16.h`, `ai/neuro_core.c` | Pure integer **Q16.16 fixed-point** 2-layer MLP (`64 -> 16 ReLU -> 6` intents) with live in-kernel backprop (`ai train`), zero FPU/SSE instructions, plus deterministic EWMA system reflex controller (`ai reflex`) |
| **Interactive AI Shell** | `shell/shell.c`, `kernel/selftest.c` | Interactive shell over Serial + PS/2/VGA with full OS commands, live AI query/training, and in-kernel positive+negative self-test suite |

## Build & Run

### Prerequisites (Debian/Ubuntu)
```bash
sudo apt-get install gcc binutils make qemu-system-x86 grub-pc-bin xorriso mtools
```

### Build Kernel ELF + Bootable ISO
```bash
make all
```
Outputs:
- `build/ncos.elf` (64-bit ELF kernel)
- `build/ncos.iso` (bootable GRUB2 ISO)

### Boot in QEMU
```bash
make run
```
Or directly:
```bash
qemu-system-x86_64 -cdrom build/ncos.iso -m 128M -nographic -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04
```

### Run Host-Side ASan + UBSan Verification
```bash
make test-host
```
