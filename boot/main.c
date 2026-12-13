/*
 * Kestrel UEFI loader (BOOTX64.EFI)
 *
 * 1. loads \KERNEL.ELF (a static PIE) from the volume it was started from
 * 2. relocates it to wherever the firmware gave us memory
 * 3. picks a GOP framebuffer, finds the ACPI RSDP, grabs the memory map
 * 4. exits boot services and jumps to the kernel with a BootInfo pointer
 */
#include "efi.h"
#include "elf.h"
#include "../include/bootinfo.h"

static EFI_SYSTEM_TABLE  *ST;
static EFI_BOOT_SERVICES *BS;
static BootInfo           g_bootinfo; /* lives in the loader image: survives ExitBootServices */

static EFI_GUID GOP_GUID          = {0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};
static EFI_GUID LOADED_IMAGE_GUID = {0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static EFI_GUID SFS_GUID          = {0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static EFI_GUID FILE_INFO_GUID    = {0x09576e92, 0x6d3f, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static EFI_GUID ACPI20_GUID       = {0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
static EFI_GUID ACPI10_GUID       = {0xeb9d2d30, 0x2d88, 0x11d3, {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};

/* ---- freestanding helpers (the compiler may emit calls to these) ---- */
void *memcpy(void *d, const void *s, size_t n)
{
    void *r = d;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    return r;
}

void *memset(void *d, int c, size_t n)
{
    void *r = d;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return r;
}

void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *dp = d;
    const uint8_t *sp = s;
    if (dp == sp || n == 0) return d;
    if (dp < sp || dp >= sp + n) {
        for (size_t i = 0; i < n; i++) dp[i] = sp[i];
    } else {
        for (size_t i = n; i > 0; i--) dp[i - 1] = sp[i - 1];
    }
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

/* ---- console output (ASCII -> UCS-2, '\n' -> "\r\n") ---- */
static void out(const char *s)
{
    if (!ST->ConOut) return;
    CHAR16 buf[96];
    size_t n = 0;
    for (; *s; s++) {
        if (n + 2 >= sizeof(buf) / sizeof(buf[0])) {
            buf[n] = 0;
            ST->ConOut->OutputString(ST->ConOut, buf);
            n = 0;
        }
        if (*s == '\n') buf[n++] = '\r';
        buf[n++] = (CHAR16)(unsigned char)*s;
    }
    if (n) {
        buf[n] = 0;
        ST->ConOut->OutputString(ST->ConOut, buf);
    }
}

static void out_hex(uint64_t v)
{
    char b[19];
    b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 16; i++) b[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15];
    b[18] = 0;
    out(b);
}

static void out_dec(uint64_t v)
{
    char b[21];
    int i = 20;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    out(&b[i]);
}

static EFI_STATUS fail(const char *what, EFI_STATUS st)
{
    out("\n[loader] ERROR: ");
    out(what);
    out(" (status ");
    out_hex(st);
    out(")\nPress any key to return to the firmware...\n");
    if (ST->ConIn) {
        UINTN idx;
        EFI_INPUT_KEY key;
        BS->WaitForEvent(1, &ST->ConIn->WaitForKey, &idx);
        ST->ConIn->ReadKeyStroke(ST->ConIn, &key);
    }
    return st ? st : EFI_LOAD_ERROR;
}

static int guid_eq(const EFI_GUID *a, const EFI_GUID *b)
{
    return memcmp(a, b, sizeof(EFI_GUID)) == 0;
}

/* ---- file loading ---- */
static uint64_t g_info_buf[64]; /* 512 bytes, 8-byte aligned, for EFI_FILE_INFO */

static EFI_STATUS read_file(EFI_FILE_PROTOCOL *root, CHAR16 *path, uint8_t **data, UINTN *size)
{
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS s = root->Open(root, &f, path, EFI_FILE_MODE_READ, 0);
    if (s) return s;

    UINTN isz = sizeof(g_info_buf);
    s = f->GetInfo(f, &FILE_INFO_GUID, &isz, g_info_buf);
    if (s) { f->Close(f); return s; }

    UINTN fsize = (UINTN)((EFI_FILE_INFO *)g_info_buf)->FileSize;
    uint8_t *buf = NULL;
    s = BS->AllocatePool(EfiLoaderData, fsize ? fsize : 1, (void **)&buf);
    if (s) { f->Close(f); return s; }

    UINTN rd = fsize;
    s = f->Read(f, &rd, buf);
    f->Close(f);
    if (s) return s;
    if (rd != fsize) return EFI_LOAD_ERROR;
    *data = buf;
    *size = fsize;
    return EFI_SUCCESS;
}

static EFI_STATUS open_boot_volume(EFI_HANDLE image, EFI_FILE_PROTOCOL **root)
{
    EFI_LOADED_IMAGE_PROTOCOL *li = NULL;
    EFI_STATUS s = BS->HandleProtocol(image, &LOADED_IMAGE_GUID, (void **)&li);
    if (s) return s;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    s = BS->HandleProtocol(li->DeviceHandle, &SFS_GUID, (void **)&fs);
    if (s) return s;
    return fs->OpenVolume(fs, root);
}

/* ---- ELF: allocate, copy segments, apply R_X86_64_RELATIVE relocations ---- */
static EFI_STATUS load_elf(const uint8_t *img, UINTN size, BootInfo *bi, uint64_t *entry)
{
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)img;
    if (size < sizeof(*eh)) return EFI_LOAD_ERROR;
    if (eh->e_ident[0] != 0x7f || eh->e_ident[1] != 'E' || eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F')
        return EFI_LOAD_ERROR;
    if (eh->e_ident[4] != 2 || eh->e_ident[5] != 1) return EFI_LOAD_ERROR; /* ELF64, little endian */
    if (eh->e_type != ET_DYN || eh->e_machine != EM_X86_64) return EFI_LOAD_ERROR;
    if (eh->e_phentsize != sizeof(Elf64_Phdr) || eh->e_phnum == 0) return EFI_LOAD_ERROR;
    if (eh->e_phoff > size || (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr) > size - eh->e_phoff)
        return EFI_LOAD_ERROR;

    const Elf64_Phdr *ph = (const Elf64_Phdr *)(img + eh->e_phoff);
    uint64_t lo = ~0ULL, hi = 0, align = 4096;
    int nload = 0;

    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        if (ph[i].p_filesz > ph[i].p_memsz) return EFI_LOAD_ERROR;
        if (ph[i].p_offset > size || ph[i].p_filesz > size - ph[i].p_offset) return EFI_LOAD_ERROR;
        uint64_t start = ph[i].p_vaddr & ~0xFFFULL;
        uint64_t end = (ph[i].p_vaddr + ph[i].p_memsz + 0xFFF) & ~0xFFFULL;
        if (end < start) return EFI_LOAD_ERROR;
        if (start < lo) lo = start;
        if (end > hi) hi = end;
        if (ph[i].p_align > align) align = ph[i].p_align;
        nload++;
    }
    if (!nload || hi - lo > (1ULL << 30)) return EFI_LOAD_ERROR; /* sanity: image < 1 GiB */
    if (align & (align - 1)) return EFI_LOAD_ERROR;

    uint64_t span = hi - lo;
    uint64_t pages = (span + align - 1) / 4096 + align / 4096; /* slack for alignment */
    EFI_PHYSICAL_ADDRESS addr = 0xFFFFFFFFULL; /* prefer memory below 4 GiB */
    EFI_STATUS s = BS->AllocatePages(AllocateMaxAddress, EfiLoaderCode, pages, &addr);
    if (s) {
        addr = 0;
        s = BS->AllocatePages(AllocateAnyPages, EfiLoaderCode, pages, &addr);
        if (s) return s;
    }
    uint64_t placed = (addr + align - 1) & ~(align - 1);
    uint64_t base = placed - lo; /* runtime address = base + link-time vaddr */

    memset((void *)(placed), 0, span);
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        memcpy((void *)(base + ph[i].p_vaddr), img + ph[i].p_offset, ph[i].p_filesz);
    }

    /* relocations, found through PT_DYNAMIC */
    const Elf64_Dyn *dyn = NULL;
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_DYNAMIC) dyn = (const Elf64_Dyn *)(base + ph[i].p_vaddr);
    if (!dyn) return EFI_LOAD_ERROR;

    const Elf64_Rela *rela = NULL;
    uint64_t relasz = 0, relaent = sizeof(Elf64_Rela);
    for (; dyn->d_tag != DT_NULL; dyn++) {
        if (dyn->d_tag == DT_RELA) rela = (const Elf64_Rela *)(base + dyn->d_val);
        else if (dyn->d_tag == DT_RELASZ) relasz = dyn->d_val;
        else if (dyn->d_tag == DT_RELAENT) relaent = dyn->d_val;
    }
    if (relaent != sizeof(Elf64_Rela)) return EFI_LOAD_ERROR;
    uint64_t nrel = rela ? relasz / relaent : 0;
    for (uint64_t i = 0; i < nrel; i++) {
        uint32_t type = (uint32_t)(rela[i].r_info & 0xFFFFFFFFu);
        if (type == R_X86_64_RELATIVE)
            *(uint64_t *)(base + rela[i].r_offset) = base + (uint64_t)rela[i].r_addend;
        else if (type != R_X86_64_NONE)
            return EFI_UNSUPPORTED;
    }

    bi->kernel_base = placed;
    bi->kernel_size = span;
    *entry = base + eh->e_entry;
    return EFI_SUCCESS;
}

/* ---- graphics ---- */
static void setup_framebuffer(BootInfo *bi)
{
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
    EFI_STATUS s = BS->LocateProtocol(&GOP_GUID, NULL, (void **)&gop);
    if (s || !gop || !gop->Mode || !gop->Mode->Info) {
        out("[loader] no graphics output; kernel will use serial only\n");
        return;
    }

    /* Keep the firmware's mode if usable (usually the panel's native mode). */
    const EFI_GOP_MODE_INFO *cur = gop->Mode->Info;
    int ok = cur->PixelFormat < PIXEL_BLT_ONLY && cur->HorizontalResolution >= 640 && cur->VerticalResolution >= 400;
    if (!ok) {
        uint32_t best = 0xFFFFFFFFu;
        uint64_t best_area = 0;
        for (uint32_t m = 0; m < gop->Mode->MaxMode; m++) {
            EFI_GOP_MODE_INFO *mi = NULL;
            UINTN sz = 0;
            if (gop->QueryMode(gop, m, &sz, &mi) || !mi) continue;
            uint32_t w = mi->HorizontalResolution, h = mi->VerticalResolution, f = mi->PixelFormat;
            BS->FreePool(mi);
            if (f >= PIXEL_BLT_ONLY || w < 640 || h < 400 || w > 1920 || h > 1200) continue;
            if ((uint64_t)w * h > best_area) { best_area = (uint64_t)w * h; best = m; }
        }
        if (best != 0xFFFFFFFFu) gop->SetMode(gop, best);
    }

    cur = gop->Mode->Info;
    if (!cur || cur->PixelFormat >= PIXEL_BLT_ONLY || !gop->Mode->FrameBufferBase) {
        out("[loader] no linear framebuffer; kernel will use serial only\n");
        return;
    }

    bi->fb_base   = gop->Mode->FrameBufferBase;
    bi->fb_size   = gop->Mode->FrameBufferSize;
    bi->fb_width  = cur->HorizontalResolution;
    bi->fb_height = cur->VerticalResolution;
    bi->fb_stride = cur->PixelsPerScanLine;
    if (cur->PixelFormat == PIXEL_RGBX) {
        bi->fb_red_mask = 0x000000FF; bi->fb_green_mask = 0x0000FF00; bi->fb_blue_mask = 0x00FF0000;
    } else if (cur->PixelFormat == PIXEL_BGRX) {
        bi->fb_red_mask = 0x00FF0000; bi->fb_green_mask = 0x0000FF00; bi->fb_blue_mask = 0x000000FF;
    } else {
        bi->fb_red_mask = cur->PixelInformation.RedMask;
        bi->fb_green_mask = cur->PixelInformation.GreenMask;
        bi->fb_blue_mask = cur->PixelInformation.BlueMask;
    }
    bi->fb_reserved_mask = cur->PixelInformation.ReservedMask;

    out("[loader] framebuffer ");
    out_dec(bi->fb_width); out("x"); out_dec(bi->fb_height);
    out(" @ "); out_hex(bi->fb_base); out("\n");
}

static uint64_t find_rsdp(void)
{
    uint64_t v1 = 0;
    for (UINTN i = 0; i < ST->NumberOfTableEntries; i++) {
        EFI_CONFIGURATION_TABLE *t = &ST->ConfigurationTable[i];
        if (guid_eq(&t->VendorGuid, &ACPI20_GUID)) return (uint64_t)t->VendorTable;
        if (guid_eq(&t->VendorGuid, &ACPI10_GUID)) v1 = (uint64_t)t->VendorTable;
    }
    return v1;
}

/* ---- memory map + ExitBootServices. No console output between the final
 * GetMemoryMap and a successful ExitBootServices (printing changes the map). ---- */
static EFI_STATUS exit_boot(EFI_HANDLE image, BootInfo *bi)
{
    UINTN sz = 0, key = 0, dsz = 0;
    UINT32 dver = 0;
    EFI_STATUS s = BS->GetMemoryMap(&sz, NULL, &key, &dsz, &dver);
    if (s != EFI_BUFFER_TOO_SMALL) return s ? s : EFI_LOAD_ERROR;

    UINTN cap = sz + 16 * dsz; /* slack: the allocation below adds descriptors */
    uint8_t *buf = NULL;
    s = BS->AllocatePool(EfiLoaderData, cap, (void **)&buf);
    if (s) return s;

    for (int attempt = 0; attempt < 8; attempt++) {
        sz = cap;
        s = BS->GetMemoryMap(&sz, (EFI_MEMORY_DESCRIPTOR *)buf, &key, &dsz, &dver);
        if (s == EFI_BUFFER_TOO_SMALL) {
            cap = sz + 16 * dsz;
            s = BS->AllocatePool(EfiLoaderData, cap, (void **)&buf);
            if (s) return s;
            continue;
        }
        if (s) return s;
        s = BS->ExitBootServices(image, key);
        if (s == EFI_SUCCESS) {
            bi->mmap = (uint64_t)buf;
            bi->mmap_size = sz;
            bi->mmap_desc_size = dsz;
            bi->mmap_desc_ver = dver;
            return EFI_SUCCESS;
        }
        /* stale key: the map changed under us. Fetch it again and retry. */
    }
    return s;
}

typedef void (__attribute__((sysv_abi)) *kernel_entry_t)(BootInfo *);

EFI_STATUS EFIAPI efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    ST = st;
    BS = st->BootServices;
    BootInfo *bi = &g_bootinfo;
    memset(bi, 0, sizeof(*bi));

    BS->SetWatchdogTimer(0, 0, 0, NULL);
    if (ST->ConOut) ST->ConOut->ClearScreen(ST->ConOut);
    out("Kestrel UEFI loader\n");

    EFI_FILE_PROTOCOL *root = NULL;
    EFI_STATUS s = open_boot_volume(image, &root);
    if (s) return fail("cannot open the boot volume", s);

    uint8_t *elf = NULL;
    UINTN elf_size = 0;
    s = read_file(root, L"\\KERNEL.ELF", &elf, &elf_size);
    if (s) return fail("cannot read \\KERNEL.ELF", s);
    out("[loader] KERNEL.ELF: "); out_dec(elf_size); out(" bytes\n");

    uint64_t entry = 0;
    s = load_elf(elf, elf_size, bi, &entry);
    if (s) return fail("KERNEL.ELF is not a loadable x86-64 PIE", s);
    out("[loader] kernel at "); out_hex(bi->kernel_base);
    out(", entry "); out_hex(entry); out("\n");

    setup_framebuffer(bi);

    bi->magic            = BOOTINFO_MAGIC;
    bi->rsdp             = find_rsdp();
    bi->runtime_services = (uint64_t)ST->RuntimeServices;
    bi->system_table     = (uint64_t)ST;
    bi->fw_revision      = ST->FirmwareRevision;
    bi->uefi_revision    = ST->Hdr.Revision;
    if (ST->FirmwareVendor) {
        int i = 0;
        for (; i < (int)sizeof(bi->fw_vendor) - 1 && ST->FirmwareVendor[i]; i++)
            bi->fw_vendor[i] = ST->FirmwareVendor[i] < 128 ? (char)ST->FirmwareVendor[i] : '?';
        bi->fw_vendor[i] = 0;
    }
    out("[loader] exiting boot services...\n");

    s = exit_boot(image, bi);
    if (s) return fail("ExitBootServices failed", s);

    /* From here on: no firmware boot services, no console. */
    __asm__ volatile("cli");
    ((kernel_entry_t)entry)(bi);
    for (;;) __asm__ volatile("cli; hlt");
}
