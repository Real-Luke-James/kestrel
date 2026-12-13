# Kestrel OS

A small x86-64 operating system that boots through **UEFI**. It has its own UEFI loader, a
position-independent kernel, a framebuffer console, a preemptive multitasking scheduler, and an
interactive shell. About 4,000 lines of C and assembly, no third-party code except a public-domain
8x8 bitmap font.

## Quick start

```sh
make image                 # builds build/kestrel.img  (GPT disk, FAT32 EFI System Partition)
tools/run-qemu.sh          # boots it in QEMU + OVMF   (or: make run)
make test                  # boots it headless in QEMU and runs 30+ automated checks
```

Build needs: `gcc`, `binutils`, `x86_64-w64-mingw32-gcc` (for the PE/COFF loader), `mtools`,
`dosfstools`, `gdisk`. Running needs `qemu-system-x86_64` and OVMF
(`apt install qemu-system-x86 ovmf`). On Debian/Ubuntu:

```sh
apt install build-essential gcc-mingw-w64-x86-64 mtools dosfstools gdisk qemu-system-x86 ovmf
```

### On real hardware

Write the image to a USB stick (**this erases it**): `dd if=build/kestrel.img of=/dev/sdX bs=1M`,
disable Secure Boot (the binaries are unsigned), and boot the stick in UEFI mode. You need a **PS/2
keyboard or a serial console** (see Limitations). I could only test in QEMU/OVMF, not on physical
machines, so treat real-hardware boots as untested.

## What you get

* **UEFI loader** (`boot/`, `BOOTX64.EFI`): reads `KERNEL.ELF` from the boot volume, relocates it
  (static PIE, `R_X86_64_RELATIVE`), picks a GOP framebuffer, finds the ACPI RSDP, fetches the memory
  map, exits boot services (with the retry loop the spec requires) and jumps to the kernel.
* **Kernel** (`kernel/`): own GDT/TSS/IDT with an IST stack for double faults, page tables (identity
  map, NULL page unmapped, MMIO uncached, framebuffer write-combining via PAT), bitmap physical
  memory manager, kernel heap, 8259 PIC + PIT timer, PS/2 keyboard, COM1 serial console, RTC, ACPI
  table walker, PCI scan, CPUID, preemptive round-robin kernel threads with stack-overflow canaries,
  and reboot/power-off through **UEFI runtime services**.
* **Console**: scaled 8x8 font, shadow buffer (scrolling never reads video memory), ANSI colours,
  pinned status bar, blinking cursor. Everything is mirrored to the serial port.
* **Panic screen**: vector, decoded page-fault cause, all registers, control registers, and a
  backtrace you can feed to `addr2line -e build/KERNEL.ELF`.

## Shell commands

`help` `clear` `echo` `version` `uptime` `date` `mem` `memmap [-a]` `cpuinfo` `lspci` `acpi` `fb`
`uefi` `ps` `demo [n]` `sleep s` `hexdump addr [len]` `heaptest` `dmesg` `history`
`crash <div0|ud|gp|pf|df|panic>` `reboot` `shutdown` `halt`.
Line editing: arrows, Home/End, Delete, Tab completion, Up/Down history, Ctrl-A/E/U/K/W/L/C.

## Layout

```
boot/      UEFI loader (PE/COFF, MS ABI) + minimal hand-written UEFI headers
kernel/    kernel (ELF PIE, System V ABI): entry.S, isr.S, interrupts.c, console.c, pmm.c, vmm.c,
           heap.c, sched.c, kbd.c, serial.c, acpi.c, pci.c, cpu.c, power.c, shell.c, cmds*.c ...
include/   bootinfo.h - the loader/kernel boot protocol
tools/     mkimage.sh (disk image, no root needed), run-qemu.sh, vm.py + selftest.py (QEMU harness)
```

## Limitations (please read)

* **Keyboard**: PS/2 only (plus serial). After the firmware exits, a USB keyboard works only if the
  firmware provides legacy PS/2 emulation; there is no USB stack. Use a serial console if in doubt.
* Serial output is dropped (not blocked on) if the host side stops reading for a long time.
* Single CPU (other cores are detected via ACPI but not started). Legacy 8259/PIT interrupts, no APIC.
* No disk/network drivers and no user mode: threads are kernel threads, there is no filesystem.
* Boot-services memory is never reclaimed (safe, slightly wasteful). 64-bit UEFI only; unsigned.
* Verified in QEMU/OVMF only: q35 and i440fx, up to 3 GiB RAM (including RAM above 4 GiB), 4 vCPUs with
  `-cpu max`, serial-only (no display), framebuffers from 640x480 to 1920x1080, 50 consecutive clean
  boots. Not verified on physical hardware. The loader keeps the firmware's video mode.
