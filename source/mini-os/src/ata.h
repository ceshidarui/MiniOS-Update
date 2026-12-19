#ifndef MINIOS_ATA_H
#define MINIOS_ATA_H

#include <stdint.h>

int ata_read_sectors(uint32_t lba, void *buffer, uint8_t count);
int ata_write_sectors(uint32_t lba, const void *buffer, uint8_t count);

#endif
