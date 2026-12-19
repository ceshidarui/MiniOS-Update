#include "biosdisk.h"
#include "string.h"

/* The MBR saves the BIOS boot drive number here before entering protected
   mode (both src/mbr.asm and the USB v3 MBR use this fixed address). */
#define BOOT_DRIVE_ADDR 0x7d80u
#define DISK_REQ_ADDR   0x4400u
#define BOUNCE_ADDR     0x30000u

extern void bios_disk_call(void);

static int ready;
static uint8_t saved_drive = 0x80;

static volatile uint8_t *const req = (volatile uint8_t *)DISK_REQ_ADDR;
static uint8_t *const bounce = (uint8_t *)BOUNCE_ADDR;

void bios_disk_init(void)
{
    uint8_t drive = *(volatile uint8_t *)BOOT_DRIVE_ADDR;

    ready = 0;
    /* 0xFF is unprogrammed flash and never a BIOS drive number.  Accept 0x00
       (floppy) and 0x80..0xFE, but refuse obvious garbage. */
    if (drive == 0xFF || (drive != 0x00 && drive < 0x80)) {
        return;
    }
    saved_drive = drive;
    req[0] = drive;
    req[1] = 2;                 /* reset the drive first */
    bios_disk_call();
    ready = 1;
}

int bios_disk_ready(void)
{
    return ready;
}

uint8_t bios_disk_drive(void)
{
    return saved_drive;
}

static int sector_op(uint32_t lba, int write_op)
{
    if (!ready) {
        return -1;
    }
    req[0] = saved_drive;
    req[1] = (uint8_t)(write_op ? 1 : 0);
    req[4] = (uint8_t)(lba & 0xFFu);
    req[5] = (uint8_t)((lba >> 8) & 0xFFu);
    req[6] = (uint8_t)((lba >> 16) & 0xFFu);
    req[7] = (uint8_t)((lba >> 24) & 0xFFu);
    bios_disk_call();
    return req[2] == 0 ? 0 : -1;
}

int bios_disk_read_sector(uint32_t lba, void *buffer)
{
    if (!ready || buffer == 0) {
        return -1;
    }
    if (sector_op(lba, 0) != 0) {
        return -1;
    }
    memcpy(buffer, bounce, 512);
    return 0;
}

int bios_disk_write_sector(uint32_t lba, const void *buffer)
{
    if (!ready || buffer == 0) {
        return -1;
    }
    memcpy(bounce, buffer, 512);
    return sector_op(lba, 1);
}
