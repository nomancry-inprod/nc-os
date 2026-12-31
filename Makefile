CC      := gcc
AS      := gcc
LD      := ld
OBJCOPY := objcopy

CFLAGS  := -std=c99 -ffreestanding -O2 -g \
           -Wall -Wextra -Wpedantic -Werror \
           -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wundef \
           -march=x86-64 -mgeneral-regs-only -mno-red-zone \
           -mno-mmx -mno-sse -mno-sse2 -mno-avx -mno-80387 \
           -fcf-protection=none -fno-builtin -fno-strict-aliasing \
           -fno-pic -fno-pie -fno-stack-protector -mcmodel=small \
           -Iinclude -Ibuild/user

ASFLAGS := -c -Iinclude -fno-pic -fno-pie
LDFLAGS := -T linker.ld -nostdlib -z max-page-size=0x1000 --no-warn-rwx-segments

BUILD   := build
ISO_DIR := $(BUILD)/isodir

ASM_SRCS := \
	arch/x86_64/boot.S \
	arch/x86_64/isr.S \
	arch/x86_64/switch.S \
	arch/x86_64/usermode.S

C_SRCS := \
	kernel/kstring.c \
	kernel/serial.c \
	kernel/vga.c \
	kernel/console.c \
	kernel/ipc.c \
	kernel/fd.c \
	kernel/syscall.c \
	kernel/cap.c \
	kernel/multiboot2.c \
	kernel/elf_loader.c \
	arch/x86_64/gdt_tss.c \
	arch/x86_64/idt.c \
	arch/x86_64/pit.c \
	arch/x86_64/kbd.c \
	arch/x86_64/rtc.c \
	drivers/pci.c \
	drivers/virtio_blk.c \
	drivers/virtio_net.c \
	drivers/fb.c \
	net/net.c \
	mm/pmm.c \
	mm/vmm.c \
	mm/kheap.c \
	sched/sched.c \
	fs/ramfs.c \
	fs/ncfs.c \
	fs/ncfs2.c \
	ai/neuro_core.c \
	ai/tiny_attn.c \
	ai/vec_mem.c \
	ai/llm_bridge.c \
	ai/watchdog_heal.c \
	shell/shell.c \
	kernel/selftest.c \
	kernel/kernel_main.c

OBJS := $(patsubst %.S,$(BUILD)/%.o,$(ASM_SRCS)) \
        $(patsubst %.c,$(BUILD)/%.o,$(C_SRCS))

KERNEL_ELF := $(BUILD)/ncos.elf
KERNEL_ISO := $(BUILD)/ncos.iso
DISK_IMG   := $(BUILD)/disk.img

HOST_TEST_BIN := $(BUILD)/host_tests
HOST_CFLAGS := -std=c99 -O1 -g -Wall -Wextra -Wpedantic -Werror \
               -Wshadow -Wstrict-prototypes -Wmissing-prototypes \
               -fsanitize=address,undefined -fno-sanitize-recover=all \
               -fno-omit-frame-pointer -Iinclude -Ibuild/user -DNCOS_HOST_TEST=1

.PHONY: all iso run run-disk test-host clean


USER_DIR     := $(BUILD)/user
USER_CFLAGS  := -std=c99 -ffreestanding -Os -Wall -Wextra -Wpedantic -Werror \
                -Wshadow -Wstrict-prototypes -Wmissing-prototypes \
                -march=x86-64 -mgeneral-regs-only -mno-red-zone \
                -mno-mmx -mno-sse -mno-sse2 -mno-avx -mno-80387 \
                -fcf-protection=none -fno-builtin -fno-strict-aliasing \
                -fno-pic -fno-pie -fno-stack-protector -mcmodel=small -Iuserland
USER_LDFLAGS := -T userland/user.ld -nostdlib --nmagic -s --no-warn-rwx-segments
USER_BINS_H  := $(USER_DIR)/user_bins_gen.h

$(USER_DIR)/crt0.o: userland/crt0.S
	@mkdir -p $(USER_DIR)
	$(AS) -c -fno-pic -fno-pie $< -o $@

$(USER_DIR)/%.o: userland/%.c userland/ncos_user.h
	@mkdir -p $(USER_DIR)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(USER_DIR)/%.elf: $(USER_DIR)/crt0.o $(USER_DIR)/%.o userland/user.ld
	$(LD) $(USER_LDFLAGS) -o $@ $(USER_DIR)/crt0.o $(USER_DIR)/$*.o

$(USER_BINS_H): $(USER_DIR)/sysinfo.elf $(USER_DIR)/heapdemo.elf $(USER_DIR)/aiclient.elf $(USER_DIR)/worker.elf $(USER_DIR)/spawndemo.elf $(USER_DIR)/ugrep.elf $(USER_DIR)/uwc.elf $(USER_DIR)/uls.elf $(USER_DIR)/ucat.elf $(USER_DIR)/shmdemo.elf $(USER_DIR)/usig.elf $(USER_DIR)/ufsmgr.elf $(USER_DIR)/ummap.elf $(USER_DIR)/udate.elf $(USER_DIR)/umv.elf $(USER_DIR)/ups.elf $(USER_DIR)/uhead.elf $(USER_DIR)/ucp.elf $(USER_DIR)/utail.elf $(USER_DIR)/usort.elf $(USER_DIR)/uuniq.elf tools/gen_user_bins.py
	python3 tools/gen_user_bins.py $@ sysinfo=$(USER_DIR)/sysinfo.elf heapdemo=$(USER_DIR)/heapdemo.elf aiclient=$(USER_DIR)/aiclient.elf worker=$(USER_DIR)/worker.elf spawndemo=$(USER_DIR)/spawndemo.elf ugrep=$(USER_DIR)/ugrep.elf uwc=$(USER_DIR)/uwc.elf uls=$(USER_DIR)/uls.elf ucat=$(USER_DIR)/ucat.elf shmdemo=$(USER_DIR)/shmdemo.elf usig=$(USER_DIR)/usig.elf ufsmgr=$(USER_DIR)/ufsmgr.elf ummap=$(USER_DIR)/ummap.elf udate=$(USER_DIR)/udate.elf umv=$(USER_DIR)/umv.elf ups=$(USER_DIR)/ups.elf uhead=$(USER_DIR)/uhead.elf ucp=$(USER_DIR)/ucp.elf utail=$(USER_DIR)/utail.elf usort=$(USER_DIR)/usort.elf uuniq=$(USER_DIR)/uuniq.elf

$(BUILD)/fs/ramfs.o: $(USER_BINS_H)

all: $(USER_BINS_H) $(KERNEL_ELF) $(KERNEL_ISO)

$(BUILD)/%.o: %.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) $< -o $@

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(KERNEL_ELF): $(OBJS) linker.ld
	@mkdir -p $(BUILD)
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

iso: $(KERNEL_ISO)

$(KERNEL_ISO): $(KERNEL_ELF)
	@mkdir -p $(ISO_DIR)/boot/grub
	cp $(KERNEL_ELF) $(ISO_DIR)/boot/ncos.elf
	printf 'serial --unit=0 --speed=115200\nterminal_input serial console\nterminal_output serial console\nset timeout=0\nset default=0\nmenuentry "NC-OS x86_64 AI Kernel" {\n    multiboot2 /boot/ncos.elf\n    boot\n}\n' > $(ISO_DIR)/boot/grub/grub.cfg
	grub-mkrescue -o $@ $(ISO_DIR) 2>/dev/null

$(DISK_IMG):
	@mkdir -p $(BUILD)
	dd if=/dev/zero of=$(DISK_IMG) bs=1M count=1 status=none

run: $(KERNEL_ISO)
	qemu-system-x86_64 -cdrom $(KERNEL_ISO) -m 128M -nographic -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04

run-disk: $(KERNEL_ISO) $(DISK_IMG)
	qemu-system-x86_64 -cdrom $(KERNEL_ISO) -drive file=$(DISK_IMG),if=virtio,format=raw -netdev user,id=n0 -device virtio-net-pci,netdev=n0 -m 128M -nographic -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04

test-host: $(USER_BINS_H)
	@mkdir -p $(BUILD)
	$(CC) $(HOST_CFLAGS) \
		tests/host_tests.c \
		kernel/kstring.c \
		kernel/ipc.c \
		mm/pmm.c \
	mm/vmm.c \
		mm/kheap.c \
		fs/ramfs.c \
		fs/ncfs.c \
		fs/ncfs2.c \
		ai/neuro_core.c \
		ai/tiny_attn.c \
		ai/vec_mem.c \
		kernel/fd.c \
		kernel/cap.c \
		kernel/elf_loader.c \
		net/net.c \
		-o $(HOST_TEST_BIN)
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
	UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	./$(HOST_TEST_BIN)

clean:
	rm -rf $(BUILD)
