#include "n1-pci.h"

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | ((uint32_t)le16(p + 2) << 16);
}

enum n1_pci_result n1_read_config(const uint8_t *cfg, size_t size, struct n1_pci_info *info)
{
    *info = (struct n1_pci_info){0};
    if (size < 0x40)
        return N1_PCI_SHORT;
    info->device = le16(cfg + 2);
    info->revision = cfg[8];
    if (le16(cfg) != 0x106b || (info->device != 0x1900 && info->device != 0x1901) ||
        (cfg[0x0e] & 0x7f) != 0)
        return N1_PCI_WRONG_DEVICE;

    uint32_t bar = le32(cfg + 0x10);
    unsigned type = bar & 7;
    if (type != 0 && type != 4)
        return N1_PCI_BAD_BAR;
    info->bar0 = bar & ~UINT32_C(15);
    if (type == 4)
        info->bar0 |= (uint64_t)le32(cfg + 0x14) << 32;
    if (!info->bar0)
        return N1_PCI_BAD_BAR;

    if (!(cfg[6] & 0x10))
        return N1_PCI_OK;
    uint64_t visited = 0;
    for (unsigned offset = cfg[0x34]; offset; offset = cfg[offset + 1]) {
        if (offset < 0x40 || (offset & 3) || offset + 2 > size)
            return N1_PCI_BAD_CAPABILITIES;
        uint64_t bit = UINT64_C(1) << (offset / 4);
        if (visited & bit)
            return N1_PCI_BAD_CAPABILITIES;
        visited |= bit;
        if (cfg[offset] == 9) {
            if (offset + 3 > size || cfg[offset + 2] < 3 || offset + cfg[offset + 2] > size)
                return N1_PCI_BAD_CAPABILITIES;
            unsigned length = cfg[offset + 2];
            if (length >= 8 && cfg[offset + 3] == 1 && le32(cfg + offset + 4) == UINT32_C(0x5453314e)) {
                if (info->stages.version || (length != 16 && length != 24))
                    return N1_PCI_BAD_CAPABILITIES;
                uint32_t control = le32(cfg + offset + 8);
                uint32_t alpha = length == 24 ? le32(cfg + offset + 16) : 0;
                if (control > 1 || alpha > 1) return N1_PCI_BAD_CAPABILITIES;
                info->stages.version = 1;
                info->stages.flags = 1 | (control << 1) | (alpha << 2);
                if (control) info->stages.control = le32(cfg + offset + 12);
                if (alpha) info->stages.alpha = le32(cfg + offset + 20);
            }
            if (length >= 8 && cfg[offset + 3] == 1 && le32(cfg + offset + 4) == UINT32_C(0x4d52314e)) {
                if (info->routes.version || length != 76) return N1_PCI_BAD_CAPABILITIES;
                uint32_t mask = le32(cfg + offset + 8);
                if (mask > UINT16_MAX) return N1_PCI_BAD_CAPABILITIES;
                info->routes.version = 1;
                info->routes.read_mask = mask;
                for (unsigned i = 0; i < 16; i++) {
                    if (mask & (1U << i)) info->routes.slots[i] = le32(cfg + offset + 12 + i*4);
                }
            }
        }
        if (cfg[offset] != 5)
            continue;
        if (info->msi_offset || offset + 4 > size)
            return N1_PCI_BAD_CAPABILITIES;
        uint16_t control = le16(cfg + offset + 2);
        info->msi_64 = (control & 0x80) != 0;
        unsigned length = (control & 0x100 ? 20u : 10u) + (info->msi_64 ? 4u : 0u);
        if (offset + length > size)
            return N1_PCI_BAD_CAPABILITIES;
        info->msi_offset = (uint8_t)offset;
    }
    return N1_PCI_OK;
}
