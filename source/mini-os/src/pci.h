#ifndef MINIOS_PCI_H
#define MINIOS_PCI_H

#include <stdint.h>

#define PCI_VENDOR_INVALID 0xFFFFu

/* Read/write a 32-bit PCI configuration-space register. */
uint32_t pci_read32(uint8_t bus, uint8_t device, uint8_t function, uint8_t reg);
void pci_write32(uint8_t bus, uint8_t device, uint8_t function,
                 uint8_t reg, uint32_t value);

/*
 * Find the first device on bus 0 with the given vendor/device id.
 * Returns 0 on success and fills the location; -1 when not found.
 */
int pci_find_device(uint16_t vendor, uint16_t device,
                   uint8_t *out_bus, uint8_t *out_dev, uint8_t *out_func);

/*
 * Read a Base Address Register (bar 0..5).  The low flag bits are masked
 * off so the result is the physical base address (I/O or memory).
 */
uint32_t pci_read_bar(uint8_t bus, uint8_t dev, uint8_t func, int bar);

/* Enable I/O + memory space decoding and bus mastering for a device. */
void pci_enable_device(uint8_t bus, uint8_t dev, uint8_t func);

#endif
