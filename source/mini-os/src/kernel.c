#include "vga.h"
#include "idt.h"
#include "fat12.h"
#include "shell.h"
#include "mouse.h"
#include "serial.h"
#include "nic.h"
#include "net.h"
#include "update.h"
#include "lang.h"
#include "ime.h"
#include "diskio.h"
#include "desktop.h"
#include "app.h"
#include "ports.h"

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Read a partition's start LBA and size from the MBR.  Resizing updates the
   table, so boot must not rely on compile-time D_START constants. */
static int mbr_partition_info(int index, uint32_t *start, uint32_t *sectors)
{
    uint8_t mbr[512];
    const uint8_t *entry;

    if (index < 0 || index > 3 || disk_read_sectors(0, mbr, 1) != 0) {
        return -1;
    }
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) {
        return -1;
    }
    entry = mbr + 446 + index * 16;
    if (entry[4] == 0 || entry[4] == 0x05 || entry[4] == 0x0F) {
        return -1;
    }
    *start = get_le32(entry + 8);
    if (start != 0) {
        /* caller may pass start as in/out default; value read overrides */
    }
    if (sectors != 0) {
        *sectors = get_le32(entry + 12);
    }
    return 0;
}

void kmain(void)
{
    vga_init();
    serial_init();
    vga_writeln("MiniOS kernel started.");
    serial_write("MiniOS kernel started (serial debug).\n");

    idt_init();
    app_sleep_init();

    /* The polled timeouts in net.c/update.c assume PIT channel 0 counts a
       full 65536-tick period.  SeaBIOS leaves it that way, but OVMF may
       program a smaller reload value; reprogram it once for a known base. */
    outb(0x43, 0x36);
    outb(0x40, 0x00);
    outb(0x40, 0x00);

    if (mouse_init() == 0) {
        vga_writeln("PS/2 mouse ready (polled).");
    } else {
        vga_writeln("PS/2 mouse not detected.");
    }

    nic_init();
    net_init();

    disk_init();
    serial_write(disk_using_bios() ? "disk backend: BIOS INT 13h (boot drive)\n"
                : disk_using_ahci() ? "disk backend: AHCI\n"
                                   : "disk backend: ATA PIO\n");

    fat_init();
    if (disk_is_partition_mode()) {
        serial_write("disk: partition install mode (relative LBA base applied)\n");
        if (fat_mount(0, 0) != 0) {
            vga_writeln("WARNING: failed to mount C: partition.");
        }
        if (fat_mount(1, FAT_PART_D_START_LBA) != 0) {
            vga_writeln("WARNING: failed to mount D: partition.");
        }
    } else {
        uint32_t c_start = FAT_C_START_LBA;
        uint32_t d_start = FAT_D_START_LBA;
        uint32_t part_start;
        uint32_t part_sectors;

        if (mbr_partition_info(0, &part_start, &part_sectors) == 0 &&
            part_start >= FAT_C_START_LBA) {
            c_start = part_start;
        }
        if (mbr_partition_info(1, &part_start, &part_sectors) == 0 &&
            part_start > c_start) {
            d_start = part_start;
        }
        if (fat_mount(0, c_start) != 0 && fat_mount(0, FAT_C_START_LBA) != 0) {
            vga_writeln("WARNING: failed to mount C: partition.");
        }
        if (fat_mount(1, d_start) != 0 &&
            fat_mount(1, FAT_D_LEGACY_START_LBA) != 0 &&
            fat_mount(1, FAT_D_START_LBA) != 0) {
            vga_writeln("WARNING: failed to mount D: partition.");
        }
    }
    fat_select(0);

    /* Read C:\LANG.CFG and program the Chinese font pages if needed. */
    lang_init();

    /* Load the IME data files (PINYIN.DAT/HZK16/U2G.BIN) into extended RAM. */
    ime_init();

    update_boot_check();
    desktop_run();
}
