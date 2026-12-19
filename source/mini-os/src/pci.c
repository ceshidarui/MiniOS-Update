#include "pci.h"
#include "ports.h"

#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA    0xCFC

uint32_t pci_read32(uint8_t bus, uint8_t device, uint8_t function, uint8_t reg)
{
    uint32_t address = 0x80000000u
                     | ((uint32_t)bus << 16)
                     | ((uint32_t)device << 11)
                     | ((uint32_t)function << 8)
                     | (reg & 0xFCu);
    outl(PCI_CONFIG_ADDRESS, address);
    return inl(PCI_CONFIG_DATA);
}

void pci_write32(uint8_t bus, uint8_t device, uint8_t function,
                 uint8_t reg, uint32_t value)
{
    uint32_t address = 0x80000000u
                     | ((uint32_t)bus << 16)
                     | ((uint32_t)device << 11)
                     | ((uint32_t)function << 8)
                     | (reg & 0xFCu);
    outl(PCI_CONFIG_ADDRESS, address);
    outl(PCI_CONFIG_DATA, value);
}

int pci_find_device(uint16_t vendor, uint16_t device,
                    uint8_t *out_bus, uint8_t *out_dev, uint8_t *out_func)
{
    /*
     * QEMU's pc machine and the Hyper-V Gen1 legacy NIC both live on
     * PCI bus 0, so scanning bus 0 is enough and keeps boot fast.
     */
    for (uint8_t dev = 0; dev < 32; dev++) {
        for (uint8_t func = 0; func < 8; func++) {
            uint32_t id = pci_read32(0, dev, func, 0x00);
            if ((uint16_t)id == PCI_VENDOR_INVALID) {
                continue;
            }
            if ((uint16_t)(id & 0xFFFFu) == vendor &&
                (uint16_t)(id >> 16) == device) {
                if (out_bus)  *out_bus = 0;
                if (out_dev)  *out_dev = dev;
                if (out_func) *out_func = func;
                return 0;
            }
        }
    }
    return -1;
}

uint32_t pci_read_bar(uint8_t bus, uint8_t dev, uint8_t func, int bar)
{
    if (bar < 0 || bar > 5) {
        return 0;
    }

    uint8_t reg = (uint8_t)(0x10 + bar * 4);
    uint32_t value = pci_read32(bus, dev, func, reg);
    if (value == 0) {
        return 0;
    }

    if (value & 0x1u) {
        /* I/O space BAR: low 2 bits are flags. */
        return value & ~0x3u;
    }

    /* Memory space BAR: low 4 bits are flags (type/prefetch). */
    return value & ~0xFu;
}

void pci_enable_device(uint8_t bus, uint8_t dev, uint8_t func)
{
    uint32_t command = pci_read32(bus, dev, func, 0x04);
    command |= 0x7u; /* bit0 I/O decode, bit1 memory decode, bit2 bus master */
    pci_write32(bus, dev, func, 0x04, command);
}
