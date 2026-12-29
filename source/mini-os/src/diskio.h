#ifndef MINIOS_DISKIO_H
#define MINIOS_DISKIO_H

#include <stdint.h>

void disk_init(void);
int  disk_using_bios(void);
int  disk_using_ahci(void);
int  disk_is_partition_mode(void);
int  disk_read_sectors(uint32_t lba, void *buffer, uint8_t count);
int  disk_write_sectors(uint32_t lba, const void *buffer, uint8_t count);

#endif
