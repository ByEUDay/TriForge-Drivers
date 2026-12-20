#pragma once
#include <stdint.h>
#include <stddef.h>

/* Last boot snapshot, saved alongside the existing N1PciProbe record.
 * Bit 0 identifies N1ST v1, bits 1 and 2 mark control and Alpha samples. */
struct n1_boot_stages {
    uint32_t version, flags, control, alpha;
};
struct n1_port_routes {
    uint32_t version, read_mask, slots[16];
};

struct n1_pci_info {
    uint64_t bar0;
    uint16_t device;
    uint8_t revision;
    uint8_t msi_offset;
    uint8_t msi_64;
    struct n1_boot_stages stages;
    struct n1_port_routes routes;
};

enum n1_pci_result {
    N1_PCI_OK, N1_PCI_SHORT, N1_PCI_WRONG_DEVICE, N1_PCI_BAD_BAR,
    N1_PCI_BAD_CAPABILITIES
};

enum n1_pci_result n1_read_config(const uint8_t *cfg, size_t size, struct n1_pci_info *info);
