# Kestrel OS build. Needs: gcc, binutils, x86_64-w64-mingw32-gcc, mtools, dosfstools, gdisk.
CC      := gcc
LD      := ld
PECC    := x86_64-w64-mingw32-gcc
BUILD   := build

KSRCS   ?= $(wildcard kernel/*.c)
KASM    := $(wildcard kernel/*.S)
KOBJS   := $(patsubst kernel/%.c,$(BUILD)/k_%.o,$(KSRCS)) $(patsubst kernel/%.S,$(BUILD)/k_%.o,$(KASM))

KCFLAGS := -std=gnu11 -O2 -g -ffreestanding -fPIE -fno-stack-protector -fno-stack-clash-protection \
           -fcf-protection=none -mno-red-zone -mgeneral-regs-only -fno-asynchronous-unwind-tables \
           -fno-unwind-tables -fno-omit-frame-pointer -fno-tree-loop-distribute-patterns -fno-common \
           -Wall -Wextra -Wno-unused-parameter -Iinclude
KLDFLAGS := -pie --no-dynamic-linker -nostdlib -z max-page-size=0x1000 -z norelro -z noexecstack \
            --no-warn-rwx-segments -e _start
LIBGCC  := $(shell $(CC) -print-libgcc-file-name)

PECFLAGS := -std=gnu11 -O2 -Wall -Wextra -ffreestanding -fno-stack-protector -fno-stack-check \
            -fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns -mno-red-zone \
            -mgeneral-regs-only -Iinclude

all: $(BUILD)/BOOTX64.EFI $(BUILD)/KERNEL.ELF

$(BUILD)/boot_main.o: boot/main.c boot/efi.h boot/efi_proto.h boot/elf.h include/bootinfo.h | $(BUILD)
	$(PECC) $(PECFLAGS) -c $< -o $@

$(BUILD)/BOOTX64.EFI: $(BUILD)/boot_main.o
	$(PECC) -nostdlib -Wl,-dll -shared -Wl,--subsystem,10 -Wl,--entry,efi_main -Wl,--image-base,0x140000000 -Wl,--no-insert-timestamp -o $@ $<

$(BUILD)/k_%.o: kernel/%.c kernel/kernel.h include/bootinfo.h | $(BUILD)
	$(CC) $(KCFLAGS) -c $< -o $@

$(BUILD)/k_%.o: kernel/%.S | $(BUILD)
	$(CC) $(KCFLAGS) -c $< -o $@

$(BUILD)/KERNEL.ELF: $(KOBJS)
	$(LD) $(KLDFLAGS) -o $@ $(KOBJS) $(LIBGCC)

$(BUILD):
	mkdir -p $(BUILD)

image: all
	tools/mkimage.sh $(BUILD)/BOOTX64.EFI $(BUILD)/KERNEL.ELF $(BUILD)/kestrel.img

run: image
	tools/run-qemu.sh $(BUILD)/kestrel.img

test: image
	tools/selftest.py $(BUILD)/kestrel.img

clean:
	rm -rf $(BUILD)

.PHONY: all image run test clean
