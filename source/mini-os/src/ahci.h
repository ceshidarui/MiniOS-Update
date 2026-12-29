#ifndef MINIOS_AHCI_H
#define MINIOS_AHCI_H

#include <stdint.h>

/*
 * Polled AHCI (SATA) disk driver used when the legacy IDE ports (0x1F0)
 * do not exist, e.g. QEMU q35's ICH9 AHCI or a real UEFI machine whose
 * SATA controller stays in AHCI mode after ExitBootServices.
 *
 * ahci_init() looks for a PCI AHCI controller on bus 0, takes over the
 * first ATA port whose disk has a 0x55AA boot sector at probe_lba, and
 * returns 1 when that port is ready.  Sector numbers passed to
 * ahci_read/write_sectors are absolute disk LBAs (same as ata_*).
 */
int ahci_init(uint32_t probe_lba);

int ahci_read_sectors(uint32_t lba, void *buffer, uint8_t count);
int ahci_write_sectors(uint32_t lba, const void *buffer, uint8_t count);

#endif