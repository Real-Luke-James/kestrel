/*
 * Kestrel OS - boot protocol shared by the UEFI loader and the kernel.
 *
 * Only fixed-width integers are used, so the layout is identical whether
 * compiled with the Microsoft ABI (loader, PE/COFF) or the System V ABI
 * (kernel, ELF).
 */
#ifndef KESTREL_BOOTINFO_H
#define KESTREL_BOOTINFO_H

#include <stdint.h>

#define BOOTINFO_MAGIC 0x4B45535452454C31ULL /* "KESTREL1" */

/* Identical to EFI_MEMORY_DESCRIPTOR. Always step by mmap_desc_size, never sizeof(MemDesc). */
typedef struct {
    uint32_t type;
    uint32_t pad;
    uint64_t phys_start;
    uint64_t virt_start;
    uint64_t pages; /* 4 KiB pages */
    uint64_t attr;
} MemDesc;

enum {
    MEM_RESERVED = 0,
    MEM_LOADER_CODE,
    MEM_LOADER_DATA,
    MEM_BOOT_CODE,
    MEM_BOOT_DATA,
    MEM_RUNTIME_CODE,
    MEM_RUNTIME_DATA,
    MEM_CONVENTIONAL,
    MEM_UNUSABLE,
    MEM_ACPI_RECLAIM,
    MEM_ACPI_NVS,
    MEM_MMIO,
    MEM_MMIO_PORT,
    MEM_PAL,
    MEM_PERSISTENT,
    MEM_UNACCEPTED,
    MEM_TYPE_COUNT
};

typedef struct {
    uint64_t magic;

    /* Linear 32-bit framebuffer; fb_base == 0 means none (serial-only boot). */
    uint64_t fb_base;
    uint64_t fb_size;
    uint32_t fb_width;
    uint32_t fb_height;
    uint32_t fb_stride; /* pixels per scanline */
    uint32_t fb_reserved0;
    uint32_t fb_red_mask;
    uint32_t fb_green_mask;
    uint32_t fb_blue_mask;
    uint32_t fb_reserved_mask;

    /* UEFI memory map, valid after ExitBootServices. */
    uint64_t mmap;           /* physical address of first descriptor */
    uint64_t mmap_size;      /* total size in bytes */
    uint64_t mmap_desc_size; /* stride between descriptors */
    uint32_t mmap_desc_ver;
    uint32_t mmap_reserved0;

    uint64_t rsdp;             /* ACPI RSDP physical address, or 0 */
    uint64_t runtime_services; /* EFI_RUNTIME_SERVICES*, usable in physical mode */
    uint64_t system_table;
    uint64_t kernel_base;      /* where the kernel image was loaded */
    uint64_t kernel_size;

    uint32_t fw_revision;
    uint32_t uefi_revision;
    char     fw_vendor[64];
} BootInfo;

#endif
