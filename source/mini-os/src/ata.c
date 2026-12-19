#include "ata.h"
#include "ports.h"

#define ATA_DATA        0x1F0
#define ATA_ERROR       0x1F1
#define ATA_SECTOR_COUNT 0x1F2
#define ATA_LBA_LOW     0x1F3
#define ATA_LBA_MID     0x1F4
#define ATA_LBA_HIGH    0x1F5
#define ATA_DRIVE_HEAD  0x1F6
#define ATA_STATUS      0x1F7
#define ATA_COMMAND     0x1F7

#define ATA_STATUS_BSY  0x80
#define ATA_STATUS_DRDY 0x40
#define ATA_STATUS_DRQ  0x08
#define ATA_STATUS_ERR  0x01

static int ata_wait_ready(void)
{
    for (int i = 0; i < 200000; i++) {
        uint8_t status = inb(ATA_STATUS);
        if ((status & ATA_STATUS_BSY) == 0) {
            if (status & ATA_STATUS_ERR) {
                return -1;
            }
            return 0;
        }
    }
    return -1;
}

static int ata_wait_drq(void)
{
    for (int i = 0; i < 200000; i++) {
        uint8_t status = inb(ATA_STATUS);
        if (status & ATA_STATUS_ERR) {
            return -1;
        }
        if ((status & ATA_STATUS_BSY) == 0 && (status & ATA_STATUS_DRQ)) {
            return 0;
        }
    }
    return -1;
}

int ata_read_sectors(uint32_t lba, void *buffer, uint8_t count)
{
    uint8_t *out = (uint8_t *)buffer;

    if (count == 0) {
        return 0;
    }
    if (ata_wait_ready() != 0) {
        return -1;
    }

    outb(ATA_DRIVE_HEAD, (uint8_t)(0xE0 | ((lba >> 24) & 0x0F)));
    outb(ATA_SECTOR_COUNT, count);
    outb(ATA_LBA_LOW, (uint8_t)(lba & 0xFF));
    outb(ATA_LBA_MID, (uint8_t)((lba >> 8) & 0xFF));
    outb(ATA_LBA_HIGH, (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_COMMAND, 0x20);

    for (uint8_t sector = 0; sector < count; sector++) {
        if (ata_wait_drq() != 0) {
            return -1;
        }
        insl(ATA_DATA, out, 128);
        out += 512;
    }

    return ata_wait_ready();
}

int ata_write_sectors(uint32_t lba, const void *buffer, uint8_t count)
{
    const uint8_t *in = (const uint8_t *)buffer;

    if (count == 0) {
        return 0;
    }
    if (ata_wait_ready() != 0) {
        return -1;
    }

    outb(ATA_DRIVE_HEAD, (uint8_t)(0xE0 | ((lba >> 24) & 0x0F)));
    outb(ATA_SECTOR_COUNT, count);
    outb(ATA_LBA_LOW, (uint8_t)(lba & 0xFF));
    outb(ATA_LBA_MID, (uint8_t)((lba >> 8) & 0xFF));
    outb(ATA_LBA_HIGH, (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_COMMAND, 0x30);

    for (uint8_t sector = 0; sector < count; sector++) {
        if (ata_wait_drq() != 0) {
            return -1;
        }
        outsl(ATA_DATA, in, 128);
        in += 512;
    }

    return ata_wait_ready();
}
