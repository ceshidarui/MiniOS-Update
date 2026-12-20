/* MiniOS Disk Management: resize the FAT16 C: and D: partitions while
   keeping their files.  Both volumes use the same fixed FAT16 geometry
   (32 KiB clusters, two 128-sector FATs, 512 root entries), so extending or
   shrinking only updates the BPB total-sector fields and moves D: when the
   C:/D: boundary changes. */
#include "diskmgr.h"
#include "diskio.h"
#include "fat12.h"
#include "vga.h"
#include "keyboard.h"
#include "string.h"
#include "lang.h"

#define DM_FS_TYPE_FAT16 0x06
#define DM_COPY_SECTORS  4
static uint8_t dm_copy_buf[DM_COPY_SECTORS * 512];

static uint16_t dm_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t dm_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void dm_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void dm_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

const char *diskman_error_text(int code)
{
    switch (code) {
    case DISKMAN_OK: return "OK";
    case DISKMAN_ERR_IO: return "disk read/write failed";
    case DISKMAN_ERR_GEOMETRY: return "partition layout is not resizable";
    case DISKMAN_ERR_FS: return "filesystem is not FAT16";
    case DISKMAN_ERR_TOO_SMALL_C: return "C: would be too small for its files";
    case DISKMAN_ERR_TOO_SMALL_D: return "D: would be too small for its files";
    case DISKMAN_ERR_RANGE: return "size is out of range";
    case DISKMAN_ERR_CAPACITY: return "partition exceeds FAT16 cluster limit";
    default: return "unknown disk error";
    }
}

/* Parse a FAT16 partition's BPB and find its highest allocated cluster.
   Returns required partition size in sectors through *min_sectors. */
static int dm_scan_fat16(uint32_t part_start, uint32_t part_sectors,
                         uint32_t *min_sectors)
{
    uint8_t sector[512];
    uint16_t reserved;
    uint8_t num_fats;
    uint16_t root_entries;
    uint8_t spc;
    uint16_t fat_size;
    uint32_t fat_start;
    uint32_t root_sectors;
    uint32_t data_start;
    uint32_t capacity_entries;
    uint32_t cur_clusters;
    uint32_t scan_limit;
    uint32_t max_used = 1;

    if (disk_read_sectors(part_start, sector, 1) != 0) {
        return DISKMAN_ERR_IO;
    }
    if (sector[510] != 0x55 || sector[511] != 0xAA ||
        dm_rd16(sector + 11) != 512) {
        return DISKMAN_ERR_FS;
    }
    if (memcmp(sector + 54, "FAT16   ", 8) != 0) {
        return DISKMAN_ERR_FS;
    }
    spc = sector[13];
    reserved = dm_rd16(sector + 14);
    num_fats = sector[16];
    root_entries = dm_rd16(sector + 17);
    fat_size = dm_rd16(sector + 22);
    if (spc == 0 || num_fats == 0 || root_entries == 0 || fat_size == 0) {
        return DISKMAN_ERR_FS;
    }
    root_sectors = ((uint32_t)root_entries * 32u + 511u) / 512u;
    fat_start = reserved;
    data_start = (uint32_t)reserved +
                 (uint32_t)num_fats * (uint32_t)fat_size + root_sectors;
    if (part_sectors <= data_start) {
        return DISKMAN_ERR_GEOMETRY;
    }
    capacity_entries = (uint32_t)fat_size * 256u;
    cur_clusters = (part_sectors - data_start) / spc;
    if (cur_clusters + 2u > capacity_entries) {
        return DISKMAN_ERR_CAPACITY;
    }
    scan_limit = cur_clusters + 1u;
    if (scan_limit >= capacity_entries) {
        scan_limit = capacity_entries - 1u;
    }
    for (uint32_t i = 0; i < fat_size; i++) {
        if (disk_read_sectors(part_start + fat_start + i, sector, 1) != 0) {
            return DISKMAN_ERR_IO;
        }
        for (uint32_t j = 0; j < 256u; j++) {
            uint32_t idx = i * 256u + j;
            uint16_t value;

            if (idx < 2u) {
                continue;
            }
            if (idx > scan_limit) {
                break;
            }
            value = dm_rd16(sector + j * 2u);
            if (value != 0 && idx > max_used) {
                max_used = idx;
            }
        }
    }
    if (max_used >= 2u) {
        *min_sectors = data_start + (max_used - 1u) * (uint32_t)spc;
    } else {
        *min_sectors = data_start + (uint32_t)spc;
    }
    return DISKMAN_OK;
}

int diskman_get_layout(DiskLayout *out)
{
    if (disk_is_partition_mode()) {
        return DISKMAN_ERR_GEOMETRY;
    }
    uint8_t mbr[512];
    uint32_t c_start, c_sectors, d_start, d_sectors;
    int rc;

    if (out == 0) {
        return DISKMAN_ERR_GEOMETRY;
    }
    memset(out, 0, sizeof(*out));
    fat_sync();
    if (disk_read_sectors(0, mbr, 1) != 0) {
        return DISKMAN_ERR_IO;
    }
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) {
        return DISKMAN_ERR_GEOMETRY;
    }
    c_start = dm_rd32(mbr + 446 + 8);
    c_sectors = dm_rd32(mbr + 446 + 12);
    d_start = dm_rd32(mbr + 446 + 16 + 8);
    d_sectors = dm_rd32(mbr + 446 + 16 + 12);
    if (c_start < FAT_C_START_LBA || c_sectors == 0 || d_sectors == 0 ||
        d_start != c_start + c_sectors) {
        return DISKMAN_ERR_GEOMETRY;
    }
    out->part_start = c_start;
    out->total_sectors = c_sectors + d_sectors;
    out->c_start = c_start;
    out->c_sectors = c_sectors;
    out->d_start = d_start;
    out->d_sectors = d_sectors;
    rc = dm_scan_fat16(c_start, c_sectors, &out->c_min_sectors);
    if (rc != DISKMAN_OK) {
        return DISKMAN_ERR_FS;
    }
    rc = dm_scan_fat16(d_start, d_sectors, &out->d_min_sectors);
    if (rc != DISKMAN_OK) {
        return DISKMAN_ERR_FS;
    }
    return DISKMAN_OK;
}

uint32_t diskman_min_mb(uint32_t sectors)
{
    return (sectors + 2047u) / 2048u;
}

static int dm_update_bpb_total(uint32_t part_start, uint32_t total_sectors)
{
    uint8_t sector[512];

    if (disk_read_sectors(part_start, sector, 1) != 0) {
        return DISKMAN_ERR_IO;
    }
    if (total_sectors < 65536u) {
        dm_wr16(sector + 19, (uint16_t)total_sectors);
    } else {
        dm_wr16(sector + 19, 0);
    }
    dm_wr32(sector + 32, total_sectors);
    if (disk_write_sectors(part_start, sector, 1) != 0) {
        return DISKMAN_ERR_IO;
    }
    return DISKMAN_OK;
}

static int dm_copy_sectors(uint32_t src, uint32_t dst, uint32_t count,
                           int backwards)
{
    if (backwards) {
        while (count > 0) {
            uint32_t n = count > DM_COPY_SECTORS ? DM_COPY_SECTORS : count;
            uint32_t pos = count - n;

            if (disk_read_sectors(src + pos, dm_copy_buf, (uint8_t)n) != 0) {
                return DISKMAN_ERR_IO;
            }
            if (disk_write_sectors(dst + pos, dm_copy_buf, (uint8_t)n) != 0) {
                return DISKMAN_ERR_IO;
            }
            count = pos;
        }
    } else {
        uint32_t pos = 0;

        while (pos < count) {
            uint32_t n = count - pos;
            if (n > DM_COPY_SECTORS) {
                n = DM_COPY_SECTORS;
            }
            if (disk_read_sectors(src + pos, dm_copy_buf, (uint8_t)n) != 0) {
                return DISKMAN_ERR_IO;
            }
            if (disk_write_sectors(dst + pos, dm_copy_buf, (uint8_t)n) != 0) {
                return DISKMAN_ERR_IO;
            }
            pos += n;
        }
    }
    return DISKMAN_OK;
}

/* Relocate a FAT16 filesystem image from old_start to new_start while
   preserving all files.  Only metadata (boot/FAT/root) and allocated
   clusters are copied; free clusters do not need to be moved.  This makes
   resizing a mostly-empty large partition fast. */
static int dm_move_fs(uint32_t old_start, uint32_t new_start,
                      uint32_t old_sectors, uint32_t new_sectors,
                      uint32_t fat_start_rel, uint32_t fat_size,
                      uint32_t data_start, uint32_t spc)
{
    uint8_t fat_sector[512];
    uint32_t old_clusters = (old_sectors - data_start) / spc;
    uint32_t new_clusters = (new_sectors - data_start) / spc;
    uint32_t scan_max = old_clusters + 1u;
    uint32_t new_max = new_clusters + 1u;
    int shift_right = new_start > old_start;
    int rc;

    (void)new_max;

    if (old_start == new_start) {
        return DISKMAN_OK;
    }

    if (shift_right) {
        /* Move right: process high clusters first so a higher destination
           never overwrites a lower source cluster that is still needed.
           The old FAT stays untouched because destinations are past all
           old metadata.  Metadata is copied last. */
        for (uint32_t si = fat_size; si > 0; si--) {
            uint32_t fi = si - 1u;

            if (disk_read_sectors(old_start + fat_start_rel + fi,
                                  fat_sector, 1) != 0) {
                return DISKMAN_ERR_IO;
            }
            for (uint32_t sj = 256u; sj > 0; sj--) {
                uint32_t j = sj - 1u;
                uint32_t idx = fi * 256u + j;
                uint16_t val;

                if (idx < 2u || idx > scan_max) {
                    continue;
                }
                val = dm_rd16(fat_sector + j * 2u);
                if (val == 0) {
                    continue;
                }
                rc = dm_copy_sectors(
                    old_start + data_start + (idx - 2u) * spc,
                    new_start + data_start + (idx - 2u) * spc,
                    spc, 1);
                if (rc != DISKMAN_OK) {
                    return rc;
                }
            }
        }
        rc = dm_copy_sectors(old_start, new_start, data_start, 1);
        if (rc != DISKMAN_OK) {
            return rc;
        }
    } else {
        /* Move left: copy metadata first (its new location is safely below
           the old partition), then scan the copied FAT while moving clusters
           upward in index order.  Old metadata may be overwritten by
           destination data clusters, so never read the old FAT again. */
        rc = dm_copy_sectors(old_start, new_start, data_start, 0);
        if (rc != DISKMAN_OK) {
            return rc;
        }
        for (uint32_t fi = 0; fi < fat_size; fi++) {
            if (disk_read_sectors(new_start + fat_start_rel + fi,
                                  fat_sector, 1) != 0) {
                return DISKMAN_ERR_IO;
            }
            for (uint32_t j = 0; j < 256u; j++) {
                uint32_t idx = fi * 256u + j;
                uint16_t val;

                if (idx < 2u) {
                    continue;
                }
                if (idx > scan_max) {
                    break;
                }
                val = dm_rd16(fat_sector + j * 2u);
                if (val == 0) {
                    continue;
                }
                rc = dm_copy_sectors(
                    old_start + data_start + (idx - 2u) * spc,
                    new_start + data_start + (idx - 2u) * spc,
                    spc, 0);
                if (rc != DISKMAN_OK) {
                    return rc;
                }
            }
        }
    }
    return DISKMAN_OK;
}

static int dm_do_resize(uint32_t new_c_sectors)
{
    DiskLayout cur;
    uint32_t c_start, c_old, d_start_old, d_old, d_start_new, d_new;
    uint32_t c_data_start, d_data_start, spc, d_spc;
    uint32_t d_fat_start, d_fat_size;
    int rc;
    int prev_drive;
    uint8_t sector[512];

    rc = diskman_get_layout(&cur);
    if (rc != DISKMAN_OK) {
        return rc;
    }
    if (new_c_sectors == cur.c_sectors) {
        return DISKMAN_OK;
    }
    if ((new_c_sectors & 2047u) != 0 || new_c_sectors >= cur.total_sectors) {
        return DISKMAN_ERR_RANGE;
    }
    c_start = cur.c_start;
    c_old = cur.c_sectors;
    d_start_old = cur.d_start;
    d_old = cur.d_sectors;
    d_start_new = c_start + new_c_sectors;
    d_new = cur.total_sectors - new_c_sectors;

    if (new_c_sectors < cur.c_min_sectors) {
        return DISKMAN_ERR_TOO_SMALL_C;
    }
    if (d_new < cur.d_min_sectors) {
        return DISKMAN_ERR_TOO_SMALL_D;
    }
    /* The shared fixed FAT geometry is 32 KiB clusters and a 128-sector
       FAT; make sure both sides still fit that model. */
    if (disk_read_sectors(c_start, sector, 1) != 0) {
        return DISKMAN_ERR_IO;
    }
    spc = sector[13];
    c_data_start = dm_rd16(sector + 14) +
                   (uint32_t)sector[16] * dm_rd16(sector + 22) +
                   (((uint32_t)dm_rd16(sector + 17) * 32u + 511u) / 512u);
    if (spc != 64 || new_c_sectors <= c_data_start ||
        (new_c_sectors - c_data_start) / spc + 2u > dm_rd16(sector + 22) * 256u) {
        return DISKMAN_ERR_CAPACITY;
    }
    if (disk_read_sectors(d_start_old, sector, 1) != 0) {
        return DISKMAN_ERR_IO;
    }
    d_fat_start = dm_rd16(sector + 14);
    d_fat_size = dm_rd16(sector + 22);
    d_data_start = d_fat_start +
                   (uint32_t)sector[16] * d_fat_size +
                   (((uint32_t)dm_rd16(sector + 17) * 32u + 511u) / 512u);
    d_spc = sector[13];
    if (d_spc != 64 || d_new <= d_data_start ||
        (d_new - d_data_start) / d_spc + 2u > dm_rd16(sector + 22) * 256u) {
        return DISKMAN_ERR_CAPACITY;
    }

    fat_sync();
    /* Move D: when the boundary changes, relocate metadata and allocated
       clusters while preserving every file. */
    if (d_start_new != d_start_old) {
        rc = dm_move_fs(d_start_old, d_start_new, d_old, d_new,
                        d_fat_start, d_fat_size, d_data_start, d_spc);
    } else {
        rc = DISKMAN_OK;
    }
    if (rc != DISKMAN_OK) {
        return rc;
    }

    rc = dm_update_bpb_total(c_start, new_c_sectors);
    if (rc != DISKMAN_OK) {
        return rc;
    }
    rc = dm_update_bpb_total(d_start_new, d_new);
    if (rc != DISKMAN_OK) {
        return rc;
    }

    /* Update the two primary MBR partition entries. */
    if (disk_read_sectors(0, sector, 1) != 0) {
        return DISKMAN_ERR_IO;
    }
    sector[446 + 4] = DM_FS_TYPE_FAT16;
    dm_wr32(sector + 446 + 8, c_start);
    dm_wr32(sector + 446 + 12, new_c_sectors);
    sector[446 + 16 + 4] = DM_FS_TYPE_FAT16;
    dm_wr32(sector + 446 + 16 + 8, d_start_new);
    dm_wr32(sector + 446 + 16 + 12, d_new);
    if (disk_write_sectors(0, sector, 1) != 0) {
        return DISKMAN_ERR_IO;
    }

    prev_drive = fat_current_drive();
    fat_init();
    if (fat_mount(0, c_start) != 0) {
        return DISKMAN_ERR_FS;
    }
    if (fat_mount(1, d_start_new) != 0) {
        return DISKMAN_ERR_FS;
    }
    if (prev_drive == 1) {
        fat_select(1);
    } else {
        fat_select(0);
    }
    return DISKMAN_OK;
}

int diskman_resize_c_sectors(uint32_t new_c_sectors)
{
    return dm_do_resize(new_c_sectors);
}

int diskman_resize_d_sectors(uint32_t new_d_sectors)
{
    DiskLayout cur;
    int rc = diskman_get_layout(&cur);

    if (rc != DISKMAN_OK) {
        return rc;
    }
    if (new_d_sectors == 0 || new_d_sectors >= cur.total_sectors) {
        return DISKMAN_ERR_RANGE;
    }
    return dm_do_resize(cur.total_sectors - new_d_sectors);
}

int diskman_resize_c_mb(uint32_t c_mb)
{
    if (c_mb == 0 || c_mb > 1024u) {
        return DISKMAN_ERR_RANGE;
    }
    return dm_do_resize(c_mb * 2048u);
}

int diskman_resize_d_mb(uint32_t d_mb)
{
    uint32_t sectors;

    if (d_mb == 0 || d_mb > 1024u) {
        return DISKMAN_ERR_RANGE;
    }
    sectors = d_mb * 2048u;
    return diskman_resize_d_sectors(sectors);
}

/* ------------------------------------------------------------------ */
/* User interface: shell command and desktop disk manager screen       */
/* ------------------------------------------------------------------ */

static void dm_print_u32(uint32_t v)
{
    char buf[12];
    int n = 0;

    if (v == 0) {
        vga_putc('0');
        return;
    }
    while (v > 0) {
        buf[n++] = (char)('0' + v % 10u);
        v /= 10u;
    }
    while (n > 0) {
        vga_putc(buf[--n]);
    }
}

static void dm_print_layout(const DiskLayout *l)
{
    vga_write(tr("Disk layout: total ", "磁盘布局：合计 "));
    dm_print_u32(l->total_sectors / 2048u);
    vga_writeln(tr(" MB (1 MB = 2048 sectors)", " MB（1 MB = 2048 扇区）"));
    vga_write("  C: ");
    dm_print_u32(l->c_sectors / 2048u);
    vga_write(tr(" MB, minimum ", " MB，最小 "));
    dm_print_u32(diskman_min_mb(l->c_min_sectors));
    vga_writeln(tr(" MB", " MB"));
    vga_write("  D: ");
    dm_print_u32(l->d_sectors / 2048u);
    vga_write(tr(" MB, minimum ", " MB，最小 "));
    dm_print_u32(diskman_min_mb(l->d_min_sectors));
    vga_writeln(tr(" MB", " MB"));
}

static int dm_parse_u32(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    int digits = 0;

    while (*s == ' ' || *s == '\t') {
        s++;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (uint32_t)(*s - '0');
        if (v > 100000u) {
            return -1;
        }
        s++;
        digits++;
    }
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    if (digits == 0 || *s != '\0') {
        return -1;
    }
    *out = v;
    return 0;
}

static void dm_print_result(int rc)
{
    if (rc == DISKMAN_OK) {
        vga_writeln(tr("Disk resized successfully. Files preserved.",
                       "磁盘调整完成，文件已保留。"));
    } else {
        vga_write(tr("Resize failed: ", "调整失败："));
        vga_writeln(tr(diskman_error_text(rc), diskman_error_text(rc)));
    }
}

void diskman_command(const char *line)
{
    const char *p = line;
    char drive = 0;
    char numbuf[16];
    int n = 0;
    uint32_t mb = 0;
    DiskLayout l;
    int rc;

    if (disk_is_partition_mode()) {
        vga_writeln(tr("disk: resizing is not available in partition install mode.",
                       "disk：分区安装模式下不支持调整磁盘分区大小。"));
        return;
    }

    /* skip command name */
    while (*p && *p != ' ' && *p != '\t') {
        p++;
    }
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    rc = diskman_get_layout(&l);
    if (rc != DISKMAN_OK) {
        vga_write(tr("disk: layout error: ", "disk：布局错误："));
        vga_writeln(diskman_error_text(rc));
        return;
    }
    dm_print_layout(&l);
    if (*p == '\0') {
        vga_writeln(tr("Usage: disk C <MB>  |  disk D <MB>",
                       "用法：disk C <MB>  |  disk D <MB>"));
        return;
    }
    while (*p && *p != ' ' && *p != '\t') {
        if (drive == 0) {
            drive = *p;
        }
        p++;
    }
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    while (*p && *p != ' ' && *p != '\t' && n < (int)sizeof(numbuf) - 1) {
        numbuf[n++] = *p++;
    }
    numbuf[n] = '\0';
    if (drive == 'c' || drive == 'C') {
        if (dm_parse_u32(numbuf, &mb) != 0) {
            vga_writeln(tr("Usage: disk C <MB>", "用法：disk C <MB>"));
            return;
        }
        rc = diskman_resize_c_mb(mb);
    } else if (drive == 'd' || drive == 'D') {
        if (dm_parse_u32(numbuf, &mb) != 0) {
            vga_writeln(tr("Usage: disk D <MB>", "用法：disk D <MB>"));
            return;
        }
        rc = diskman_resize_d_mb(mb);
    } else {
        vga_writeln(tr("Usage: disk C <MB>  |  disk D <MB>",
                       "用法：disk C <MB>  |  disk D <MB>"));
        return;
    }
    dm_print_result(rc);
    if (rc == DISKMAN_OK && diskman_get_layout(&l) == DISKMAN_OK) {
        dm_print_layout(&l);
    }
}

void diskman_run(void)
{
    char input[32];
    DiskLayout l;
    int rc;

    for (;;) {
        vga_clear();
        vga_writeln(tr("MiniOS Disk Management", "MiniOS 磁盘管理"));
        vga_writeln("----------------------------------------");
        rc = diskman_get_layout(&l);
        if (rc != DISKMAN_OK) {
            vga_write(tr("Layout error: ", "布局错误："));
            vga_writeln(diskman_error_text(rc));
            vga_writeln(tr("Press Enter to return...", "按回车返回..."));
            keyboard_read_line(input, sizeof(input));
            return;
        }
        dm_print_layout(&l);
        vga_writeln("");
        vga_writeln(tr("1. Resize C: (D: gets the remaining space)",
                       "1. 调整 C 盘（剩余空间归 D 盘）"));
        vga_writeln(tr("2. Resize D: (C: gets the remaining space)",
                       "2. 调整 D 盘（剩余空间归 C 盘）"));
        vga_writeln(tr("0. Return to desktop", "0. 返回桌面"));
        vga_writeln(tr("Data on both drives is preserved.",
                       "两个盘上的文件都会保留。"));
        vga_write(tr("Choice: ", "请选择："));
        keyboard_read_line(input, sizeof(input));
        if (input[0] == '0' || input[0] == '\0') {
            return;
        }
        if (input[0] == '1' || input[0] == '2') {
            uint32_t min_mb, max_mb, mb;
            int resize_c = (input[0] == '1');

            if (resize_c) {
                min_mb = diskman_min_mb(l.c_min_sectors);
                max_mb = l.total_sectors / 2048u -
                         diskman_min_mb(l.d_min_sectors);
                vga_write(tr("New C: size in MB (", "新的 C 盘大小 MB（"));
            } else {
                min_mb = diskman_min_mb(l.d_min_sectors);
                max_mb = l.total_sectors / 2048u -
                         diskman_min_mb(l.c_min_sectors);
                vga_write(tr("New D: size in MB (", "新的 D 盘大小 MB（"));
            }
            dm_print_u32(min_mb);
            vga_write("-");
            dm_print_u32(max_mb);
            vga_write("): ");
            keyboard_read_line(input, sizeof(input));
            if (input[0] == '\0') {
                continue;
            }
            if (dm_parse_u32(input, &mb) != 0) {
                vga_writeln(tr("Invalid number.", "数字无效。"));
                vga_writeln(tr("Press Enter to continue...", "按回车继续..."));
                keyboard_read_line(input, sizeof(input));
                continue;
            }
            vga_writeln(tr("Resizing, please wait...", "正在调整，请稍候..."));
            rc = resize_c ? diskman_resize_c_mb(mb) : diskman_resize_d_mb(mb);
            dm_print_result(rc);
            vga_writeln(tr("Press Enter to continue...", "按回车继续..."));
            keyboard_read_line(input, sizeof(input));
        }
    }
}
