# NC-OS v0.4.0 — Bare-Metal x86_64 AI Operating System Kernel

`nc-os` is a zero-dependency, bare-metal **x86_64 AI OS kernel** built from scratch in **Strict ISO C99** (`-std=c99 -ffreestanding -Wall -Wextra -Wpedantic -Werror -mno-sse -mno-sse2`) and **x86_64 GAS Assembly**.

## Architecture

| Subsystem | Files | Description |
|---|---|---|
| **Bootloader & Long Mode** | `arch/x86_64/boot.S`, `linker.ld` | Multiboot1 header -> 32-bit protected mode -> 4-level paging (1 GiB 2 MiB huge pages) -> 64-bit GDT -> Long Mode -> `kernel_main()` |
| **Interrupts, Timer, RTC & I/O** | `arch/x86_64/idt.c`, `isr.S`, `pit.c`, `kbd.c`, `rtc.c`, `kernel/serial.c`, `vga.c`, `console.c` | 256-entry 64-bit IDT, 8259A PIC remapping, 100 Hz 8254 PIT timer, CMOS RTC UTC clock (`date`), PS/2 Keyboard IRQ1, 16550 UART COM1 + 80x25 VGA dual console |
| **Memory Management** | `mm/pmm.c`, `mm/kheap.c` | 4 KiB bitmap Physical Page Frame Allocator (4 MiB pool) + 2 MiB free-list kernel heap with 16-byte alignment, coalescing, magic canaries (`0x4E434F53`), and double-free/OOM guards |
| **Scheduler, IPC & Syscalls** | `sched/sched.c`, `arch/x86_64/switch.S`, `kernel/ipc.c`, `kernel/syscall.c` | x86_64 context switcher (`rbp, rbx, r12-r15, rsp`), PIT tick accounting, `TASK_SLEEPING` wakeups, kernel IPC mailbox bus, and real `int 0x80` software-interrupt syscall gate |
| **PCI, VirtIO-Blk & NCFS** | `drivers/pci.c`, `drivers/virtio_blk.c`, `fs/ncfs.c`, `fs/ramfs.c` | PCI Bus 0 enumerator + Legacy VirtIO-Blk 512B sector I/O + **NCFS** CRC32-verified persistent disk filesystem (`ncfs format/ls/write/cat/rm`, auto-mounted on boot) + RamFS |
| **Bare-Metal Q16.16 AI Core** | `include/q16.h`, `ai/neuro_core.c`, `ai/tiny_attn.c`, `ai/vec_mem.c` | Pure integer **Q16.16** residual MLP (`64 -> 16 ReLU -> 6`), live online training (`ai train`), **CRC32 VirtIO persistence** (`ai save`/`ai load`), **Scaled Dot-Product Self-Attention** (`ai attn`), **Vector RAG Memory** (`ai remember`/`ai recall`), and EWMA reflex controller (`ai reflex`) |
| **Ring-3 User-Mode & ELF64** | `arch/x86_64/gdt_tss.c`, `usermode.S`, `kernel/elf_loader.c` | Full 64-bit GDT (Ring-0 + Ring-3) + 64-bit TSS, validated ELF64 loader, `iretq` Ring-3 (`CPL=3`) execution with `int 0x80` syscalls (`ring3`) |
| **VirtIO-Net & TCP/IP Stack** | `drivers/virtio_net.c`, `net/net.c` | Legacy VirtIO-Net PCI NIC driver (`0x1AF4:0x1000`) + Ethernet, ARP, IPv4, and ICMP Echo (`net info`, `net ping` to `10.0.2.2`) |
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
