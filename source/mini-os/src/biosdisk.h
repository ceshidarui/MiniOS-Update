#ifndef MINIOS_BIOSDISK_H
#define MINIOS_BIOSDISK_H

#include <stdint.h>

void bios_disk_init(void);
int  bios_disk_ready(void);
uint8_t bios_disk_drive(void);
int  bios_disk_read_sector(uint32_t lba, void *buffer);
int  bios_disk_write_sector(uint32_t lba, const void *buffer);

#endif
