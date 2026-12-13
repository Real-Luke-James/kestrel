/* PCI configuration space scan (mechanism #1, ports 0xCF8/0xCFC). */
#include "kernel.h"

static uint32_t cfg_read(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    outl(0xCF8, 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)dev << 11) | ((uint32_t)fn << 8) | (off & 0xFC));
    return inl(0xCFC);
}

static const char *class_name(uint8_t cls, uint8_t sub)
{
    switch ((cls << 8) | sub) {
    case 0x0000: return "Unclassified";
    case 0x0100: return "SCSI controller";       case 0x0101: return "IDE controller";
    case 0x0106: return "SATA controller";       case 0x0108: return "NVMe controller";
    case 0x0200: return "Ethernet controller";   case 0x0280: return "Network controller";
    case 0x0300: return "VGA controller";        case 0x0380: return "Display controller";
    case 0x0401: return "Audio (multimedia)";    case 0x0403: return "HD Audio";
    case 0x0600: return "Host bridge";           case 0x0601: return "ISA bridge";
    case 0x0604: return "PCI bridge";            case 0x0680: return "Other bridge";
    case 0x0c03: return "USB controller";        case 0x0c05: return "SMBus";
    default: break;
    }
    switch (cls) {
    case 0x01: return "Storage controller";  case 0x02: return "Network controller";
    case 0x03: return "Display controller";  case 0x04: return "Multimedia";
    case 0x05: return "Memory controller";   case 0x06: return "Bridge";
    case 0x07: return "Communication";       case 0x08: return "System peripheral";
    case 0x0c: return "Serial bus";          default: return "Device";
    }
}

static const char *vendor_name(uint16_t v)
{
    switch (v) {
    case 0x8086: return "Intel";   case 0x1022: return "AMD";      case 0x10DE: return "NVIDIA";
    case 0x1002: return "AMD/ATI"; case 0x1234: return "QEMU/Bochs"; case 0x1AF4: return "Red Hat (virtio)";
    case 0x1B36: return "Red Hat (QEMU)"; case 0x10EC: return "Realtek"; case 0x15AD: return "VMware";
    case 0x80EE: return "VirtualBox"; case 0x1414: return "Microsoft";  default: return "";
    }
}

void pci_dump(void)
{
    int found = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int dev = 0; dev < 32; dev++) {
            uint32_t id0 = cfg_read((uint8_t)bus, (uint8_t)dev, 0, 0);
            if ((id0 & 0xFFFF) == 0xFFFF) continue;
            uint8_t hdr = (uint8_t)(cfg_read((uint8_t)bus, (uint8_t)dev, 0, 0x0C) >> 16);
            int nfn = (hdr & 0x80) ? 8 : 1;
            for (int fn = 0; fn < nfn; fn++) {
                uint32_t id = cfg_read((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) continue;
                uint32_t cc = cfg_read((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x08);
                kprintf("%02x:%02x.%x  %04x:%04x  %-20s %s\n", bus, dev, fn, id & 0xFFFF, id >> 16,
                        class_name((uint8_t)(cc >> 24), (uint8_t)(cc >> 16)), vendor_name((uint16_t)(id & 0xFFFF)));
                found++;
            }
        }
    }
    kprintf("%d PCI function(s)\n", found);
}
