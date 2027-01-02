#include "diskio.h"
#include "ata.h"
#include "ahci.h"
#include "biosdisk.h"
#include "string.h"

static int use_bios;
static int use_ahci;
static int partition_mode;
static uint32_t lba_base;

#define BOOT_PART_BASE_ADDR   0x7E00u
#define BOOT_PART_MAGIC_ADDR  0x7E04u
#define BOOT_PART_MAGIC       0x54524150u  /* "PART" */

void disk_init(void)
{
    uint8_t probe[512];

    use_bios = 0;
    use_ahci = 0;
    partition_mode = 0;
    lba_base = 0;
    if (*(volatile uint32_t *)BOOT_PART_MAGIC_ADDR == BOOT_PART_MAGIC) {
        uint32_t base = *(volatile uint32_t *)BOOT_PART_BASE_ADDR;
        if (base != 0) {
            partition_mode = 1;
            lba_base = base;
        }
    }
    bios_disk_init();
    if (bios_disk_ready() &&
        bios_disk_read_sector(lba_base, probe) == 0 &&
        probe[510] == 0x55 && probe[511] == 0xAA) {
        use_bios = 1;
    }
    if (!use_bios && ahci_init(lba_base)) {
        use_ahci = 1;
    }
}

int disk_using_bios(void)
{
    return use_bios;
}

int disk_using_ahci(void)
{
    return use_ahci;
}

int disk_is_partition_mode(void)
{
    return partition_mode;
}

int disk_read_sectors(uint32_t lba, void *buffer, uint8_t count)
{
    uint32_t phys = lba_base + lba;

    if (!use_bios) {
        if (use_ahci) {
            return ahci_read_sectors(phys, buffer, count);
        }
        return ata_read_sectors(phys, buffer, count);
    }
    for (uint8_t i = 0; i < count; i++) {
        if (bios_disk_read_sector(phys + i,
                                  (uint8_t *)buffer + (uint32_t)i * 512u) != 0) {
            return -1;
        }
    }
    return 0;
}

int disk_write_sectors(uint32_t lba, const void *buffer, uint8_t count)
{
    uint32_t phys = lba_base + lba;

    if (!use_bios) {
        if (use_ahci) {
            return ahci_write_sectors(phys, buffer, count);
        }
        return ata_write_sectors(phys, buffer, count);
    }
    for (uint8_t i = 0; i < count; i++) {
        if (bios_disk_write_sector(phys + i,
                                   (const uint8_t *)buffer + (uint32_t)i * 512u) != 0) {
            return -1;
        }
    }
    return 0;
}
