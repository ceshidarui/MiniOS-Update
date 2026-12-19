#include "diskio.h"
#include "ata.h"
#include "biosdisk.h"
#include "string.h"

static int use_bios;

void disk_init(void)
{
    uint8_t probe[512];

    use_bios = 0;
    bios_disk_init();
    if (bios_disk_ready() &&
        bios_disk_read_sector(0, probe) == 0 &&
        probe[510] == 0x55 && probe[511] == 0xAA) {
        use_bios = 1;
    }
}

int disk_using_bios(void)
{
    return use_bios;
}

int disk_read_sectors(uint32_t lba, void *buffer, uint8_t count)
{
    if (!use_bios) {
        return ata_read_sectors(lba, buffer, count);
    }
    for (uint8_t i = 0; i < count; i++) {
        if (bios_disk_read_sector(lba + i,
                                  (uint8_t *)buffer + (uint32_t)i * 512u) != 0) {
            return -1;
        }
    }
    return 0;
}

int disk_write_sectors(uint32_t lba, const void *buffer, uint8_t count)
{
    if (!use_bios) {
        return ata_write_sectors(lba, buffer, count);
    }
    for (uint8_t i = 0; i < count; i++) {
        if (bios_disk_write_sector(lba + i,
                                   (const uint8_t *)buffer + (uint32_t)i * 512u) != 0) {
            return -1;
        }
    }
    return 0;
}
