#include "fat12.h"
#include "diskio.h"
#include "string.h"

static FatDrive drives[FAT_PARTITION_COUNT];
static int current_drive = -1;

static void fat_flush(void);

static uint8_t fat_cache[512];
static uint32_t fat_cache_sector = 0xFFFFFFFFu;
static int fat_cache_dirty = 0;

static FatDrive *fat_drive(void)
{
    if (current_drive < 0 || current_drive >= FAT_PARTITION_COUNT) {
        return 0;
    }
    return &drives[current_drive];
}

void fat_init(void)
{
    memset(drives, 0, sizeof(drives));
    strcpy(drives[0].current_path, "/");
    strcpy(drives[1].current_path, "/");
    current_drive = -1;
    fat_cache_sector = 0xFFFFFFFFu;
    fat_cache_dirty = 0;
}

int fat_mount(int drive_index, uint32_t start_lba)
{
    FatDrive *drive;
    uint8_t sector[512];

    if (drive_index < 0 || drive_index >= FAT_PARTITION_COUNT) {
        return -1;
    }

    drive = &drives[drive_index];
    memset(drive, 0, sizeof(*drive));
    drive->start_lba = start_lba;

    if (disk_read_sectors(start_lba, sector, 1) != 0) {
        return -2;
    }
    if (sector[510] != 0x55 || sector[511] != 0xAA) {
        return -3;
    }

    memcpy(&drive->bpb, sector, sizeof(drive->bpb));

    if (drive->bpb.bytes_per_sector != 512 ||
        drive->bpb.sectors_per_cluster == 0 ||
        drive->bpb.num_fats == 0 ||
        drive->bpb.fat_size_sectors == 0 ||
        drive->bpb.root_entries == 0) {
        return -4;
    }

    drive->fat_start = drive->bpb.reserved_sectors;
    drive->root_start = drive->fat_start +
                        (uint32_t)drive->bpb.num_fats *
                        drive->bpb.fat_size_sectors;
    drive->root_sectors =
        ((uint32_t)drive->bpb.root_entries * 32u + 511u) / 512u;
    drive->data_start = drive->root_start + drive->root_sectors;

    uint32_t total_sectors = drive->bpb.total_sectors_16;
    if (total_sectors == 0) {
        total_sectors = drive->bpb.total_sectors_32;
    }
    drive->data_sectors = total_sectors - drive->data_start;
    {
        uint32_t clusters =
            drive->data_sectors / drive->bpb.sectors_per_cluster;

        if (clusters >= 65525u) {
            return -4;             /* FAT32 is not handled here */
        }
        /* FAT16 can be small (our 6 MiB D: partition uses 32 KiB clusters
           and only ~187 clusters), so trust the BPB type label first. */
        if (memcmp(drive->bpb.fs_type, "FAT16   ", 8) == 0) {
            drive->fat16 = 1;
        } else if (memcmp(drive->bpb.fs_type, "FAT12   ", 8) == 0) {
            drive->fat16 = 0;
        } else {
            drive->fat16 = (clusters >= 4085u);
        }
    }
    drive->max_cluster =
        drive->data_sectors / drive->bpb.sectors_per_cluster + 1u;
    drive->alloc_hint = 2;

    drive->current_directory = 0;
    strcpy(drive->current_path, "/");
    drive->valid = 1;

    if (current_drive < 0) {
        current_drive = drive_index;
        fat_cache_sector = 0xFFFFFFFFu;
        fat_cache_dirty = 0;
    }

    return 0;
}

int fat_select(int drive_index)
{
    if (drive_index < 0 || drive_index >= FAT_PARTITION_COUNT ||
        !drives[drive_index].valid) {
        return -1;
    }
    if (drive_index == current_drive) {
        return 0;
    }

    fat_flush();

    current_drive = drive_index;
    fat_cache_sector = 0xFFFFFFFFu;
    return 0;
}

FatDrive *fat_current(void)
{
    FatDrive *drive = fat_drive();
    return drive ? drive : &drives[0];
}

int fat_current_drive(void)
{
    return current_drive;
}

static void fat_flush(void)
{
    FatDrive *drive = fat_drive();
    if (drive == 0 || !drive->valid || !fat_cache_dirty) {
        return;
    }

    uint32_t sector = drive->start_lba + fat_cache_sector;
    uint32_t second = sector + drive->bpb.fat_size_sectors;
    int a = disk_write_sectors(sector, fat_cache, 1);
    int b = disk_write_sectors(second, fat_cache, 1);
    if (a == 0 && b == 0) {
        fat_cache_dirty = 0;
    }
}

static void fat_load_sector(uint32_t sector)
{
    FatDrive *drive = fat_drive();
    if (drive == 0) {
        return;
    }
    if (fat_cache_sector == sector) {
        return;
    }

    fat_flush();
    disk_read_sectors(drive->start_lba + sector, fat_cache, 1);
    fat_cache_sector = sector;
}

static uint8_t fat_read_byte(uint32_t offset)
{
    FatDrive *drive = fat_drive();
    uint32_t sector = drive->fat_start + offset / 512u;
    fat_load_sector(sector);
    return fat_cache[offset % 512u];
}

static void fat_write_byte(uint32_t offset, uint8_t value)
{
    FatDrive *drive = fat_drive();
    uint32_t sector = drive->fat_start + offset / 512u;
    fat_load_sector(sector);
    fat_cache[offset % 512u] = value;
    fat_cache_dirty = 1;
}

static uint32_t fat_eoc(const FatDrive *drive)
{
    return drive->fat16 ? 0xFFF8u : 0xFF8u;
}

static uint32_t fat_eoc_mark(const FatDrive *drive)
{
    return drive->fat16 ? 0xFFFFu : 0xFFFu;
}

static int fat_cluster_end(const FatDrive *drive, uint32_t cluster)
{
    return cluster < 2u || cluster >= fat_eoc(drive);
}

static uint32_t fat_get_cluster(uint32_t cluster)
{
    FatDrive *drive = fat_drive();

    if (drive != 0 && drive->fat16) {
        uint32_t offset = cluster * 2u;
        uint8_t lo = fat_read_byte(offset);
        uint8_t hi = fat_read_byte(offset + 1u);

        return (uint32_t)lo | ((uint32_t)hi << 8);
    }

    uint32_t offset = cluster * 3u;
    uint8_t first = fat_read_byte(offset);
    uint8_t second = fat_read_byte(offset + 1u);

    if (cluster & 1u) {
        return ((first >> 4) | (second << 4)) & 0xFFFu;
    }
    return (first | (second << 8)) & 0xFFFu;
}

static void fat_set_cluster(uint32_t cluster, uint32_t value)
{
    FatDrive *drive = fat_drive();
    uint32_t offset;

    if (drive != 0 && drive->fat16) {
        offset = cluster * 2u;
        fat_write_byte(offset, (uint8_t)(value & 0xFF));
        fat_write_byte(offset + 1u, (uint8_t)((value >> 8) & 0xFF));
        return;
    }
    offset = cluster * 3u;

    if ((cluster & 1u) == 0) {
        fat_write_byte(offset, (uint8_t)(value & 0xFF));
        uint8_t second = fat_read_byte(offset + 1u);
        fat_write_byte(offset + 1u,
                       (uint8_t)((second & 0xF0) | ((value >> 8) & 0x0F)));
    } else {
        uint8_t first = fat_read_byte(offset);
        fat_write_byte(offset,
                        (uint8_t)((first & 0x0F) | ((value & 0x0F) << 4)));
        fat_write_byte(offset + 1u, (uint8_t)((value >> 4) & 0xFF));
    }
}

static uint32_t fat_allocate_cluster(void)
{
    FatDrive *drive = fat_drive();
    uint32_t start;
    uint32_t cluster;

    if (drive == 0) {
        return 0;
    }
    start = drive->alloc_hint;
    if (start < 2u || start > drive->max_cluster) {
        start = 2u;
    }
    for (cluster = start; cluster <= drive->max_cluster; cluster++) {
        if (fat_get_cluster(cluster) == 0) {
            fat_set_cluster(cluster, fat_eoc_mark(drive));
            drive->alloc_hint = cluster + 1u;
            return cluster;
        }
    }
    for (cluster = 2u; cluster < start; cluster++) {
        if (fat_get_cluster(cluster) == 0) {
            fat_set_cluster(cluster, fat_eoc_mark(drive));
            drive->alloc_hint = cluster + 1u;
            return cluster;
        }
    }
    return 0;
}

static void fat_free_chain(uint32_t first_cluster)
{
    FatDrive *drive = fat_drive();
    uint32_t cluster = first_cluster;

    if (drive == 0) {
        return;
    }
    while (!fat_cluster_end(drive, cluster)) {
        uint32_t next = fat_get_cluster(cluster);
        fat_set_cluster(cluster, 0);
        if (next == 0 || next == cluster) {
            break;
        }
        cluster = next;
    }
    if (first_cluster >= 2u && first_cluster < drive->alloc_hint) {
        drive->alloc_hint = first_cluster;
    }
}

void fat_normalize_name(const char *input, char output[11])
{
    const char *dot = 0;
    size_t input_length = strlen(input);

    /*
     * "." and ".." are special directory entries stored verbatim in the
     * directory.  The generic base/extension split would mangle ".." into a
     * single dot, which made "cd .." fail to find the parent entry.
     */
    if (strcmp(input, ".") == 0) {
        memset(output, ' ', 11);
        output[0] = '.';
        return;
    }
    if (strcmp(input, "..") == 0) {
        memset(output, ' ', 11);
        output[0] = '.';
        output[1] = '.';
        return;
    }

    for (size_t i = 0; i < input_length; i++) {
        if (input[i] == '.') {
            dot = input + i;
        }
    }

    size_t base_length = dot ? (size_t)(dot - input) : input_length;
    if (base_length > 8) {
        base_length = 8;
    }

    memset(output, ' ', 11);

    for (size_t i = 0; i < base_length; i++) {
        char c = input[i];
        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        output[i] = c;
    }

    if (dot != 0) {
        const char *extension = dot + 1;
        size_t extension_length = 0;
        while (extension[extension_length] != '\0' &&
               extension_length < 3) {
            char c = extension[extension_length];
            if (c >= 'a' && c <= 'z') {
                c = (char)(c - 'a' + 'A');
            }
            output[8 + extension_length] = c;
            extension_length++;
        }
    }
}

static int directory_read_sector(uint32_t cluster,
                                 uint32_t sector_index,
                                 uint8_t *buffer)
{
    FatDrive *drive = fat_drive();
    uint32_t sectors_per_cluster = drive->bpb.sectors_per_cluster;

    if (cluster == 0) {
        return disk_read_sectors(
            drive->start_lba + drive->root_start + sector_index, buffer, 1);
    }

    uint32_t current = cluster;
    uint32_t target_cluster = sector_index / sectors_per_cluster;

    for (uint32_t i = 0; i < target_cluster; i++) {
        current = fat_get_cluster(current);
        if (current < 2 || current >= fat_eoc(fat_drive())) {
            return -1;
        }
    }

    uint32_t sector_in_cluster = sector_index % sectors_per_cluster;
    uint32_t absolute_sector =
        drive->data_start + (current - 2) * sectors_per_cluster +
        sector_in_cluster;

    return disk_read_sectors(drive->start_lba + absolute_sector, buffer, 1);
}

static int directory_write_sector(uint32_t cluster,
                                  uint32_t sector_index,
                                  const uint8_t *buffer)
{
    FatDrive *drive = fat_drive();
    uint32_t sectors_per_cluster = drive->bpb.sectors_per_cluster;

    if (cluster == 0) {
        return disk_write_sectors(
            drive->start_lba + drive->root_start + sector_index, buffer, 1);
    }

    uint32_t current = cluster;
    uint32_t target_cluster = sector_index / sectors_per_cluster;

    for (uint32_t i = 0; i < target_cluster; i++) {
        current = fat_get_cluster(current);
        if (current < 2 || current >= fat_eoc(fat_drive())) {
            return -1;
        }
    }

    uint32_t sector_in_cluster = sector_index % sectors_per_cluster;
    uint32_t absolute_sector =
        drive->data_start + (current - 2) * sectors_per_cluster +
        sector_in_cluster;

    return disk_write_sectors(drive->start_lba + absolute_sector, buffer, 1);
}

static uint32_t directory_sector_count(uint32_t cluster)
{
    FatDrive *drive = fat_drive();
    uint32_t sectors_per_cluster = drive->bpb.sectors_per_cluster;

    if (cluster == 0) {
        return drive->root_sectors;
    }

    uint32_t count = 0;
    uint32_t current = cluster;

    while (current >= 2 && current < fat_eoc(fat_drive())) {
        count += sectors_per_cluster;
        current = fat_get_cluster(current);
    }
    return count;
}

int fat_dir_foreach(uint32_t directory_cluster,
                    FatDirCallback callback,
                    void *context)
{
    uint8_t sector[512];
    FatDrive *fd = fat_drive();

    if (fd == 0 || !fd->valid || callback == 0) {
        return -1;
    }
    uint32_t sector_count = directory_sector_count(directory_cluster);

    for (uint32_t sector_index = 0; sector_index < sector_count;
         sector_index++) {
        if (directory_read_sector(directory_cluster, sector_index, sector) != 0) {
            return -1;
        }

        for (uint32_t entry_index = 0; entry_index < 16; entry_index++) {
            uint32_t index = sector_index * 16u + entry_index;
            FatDirEntry *entry =
                (FatDirEntry *)(sector + entry_index * 32u);

            /*
             * The callback decides whether 0x00 (end/free) and 0xE5
             * (deleted) are relevant.  This lets the write path find a
             * free directory slot while the read path skips them.
             */
            if (callback(entry, index, context) != 0) {
                return 1;
            }
        }
    }

    return 0;
}

typedef struct {
    const char *name;
    FatDirEntry *entry;
    uint32_t *index;
    int found;
} FindContext;

static int find_callback(const FatDirEntry *entry, uint32_t index, void *ctx)
{
    FindContext *context = (FindContext *)ctx;
    char normalized[11];

    if ((uint8_t)entry->name[0] == 0x00 ||
        (uint8_t)entry->name[0] == 0xE5) {
        return 0;
    }

    fat_normalize_name(context->name, normalized);
    if (memcmp(entry->name, normalized, 11) == 0) {
        memcpy(context->entry, entry, sizeof(*entry));
        if (context->index != 0) {
            *context->index = index;
        }
        context->found = 1;
        return 1;
    }
    return 0;
}

int fat_find_entry(uint32_t directory_cluster,
                   const char *name,
                   FatDirEntry *entry,
                   uint32_t *index)
{
    FindContext context;
    context.name = name;
    context.entry = entry;
    context.index = index;
    context.found = 0;

    fat_dir_foreach(directory_cluster, find_callback, &context);
    return context.found ? 0 : -1;
}

typedef struct {
    uint32_t index;
    int found;
} FreeContext;

static int free_callback(const FatDirEntry *entry, uint32_t index, void *ctx)
{
    FreeContext *context = (FreeContext *)ctx;

    if ((uint8_t)entry->name[0] == 0x00 ||
        (uint8_t)entry->name[0] == 0xE5) {
        context->index = index;
        context->found = 1;
        return 1;
    }
    return 0;
}

static int find_free_entry(uint32_t directory_cluster, uint32_t *index)
{
    FreeContext context;
    context.index = 0;
    context.found = 0;

    fat_dir_foreach(directory_cluster, free_callback, &context);
    if (!context.found) {
        return -1;
    }
    *index = context.index;
    return 0;
}

static int directory_write_entry(uint32_t directory_cluster,
                                 uint32_t index,
                                 const FatDirEntry *entry)
{
    uint8_t sector[512];
    uint32_t sector_index = index / 16u;
    uint32_t offset = (index % 16u) * 32u;

    if (directory_read_sector(directory_cluster, sector_index, sector) != 0) {
        return -1;
    }
    memcpy(sector + offset, entry, sizeof(*entry));
    return directory_write_sector(directory_cluster, sector_index, sector);
}

int fat_read_file(uint32_t directory_cluster,
                  const char *name,
                  char *buffer,
                  uint32_t buffer_size,
                  uint32_t *bytes_read)
{
    FatDrive *drive = fat_drive();
    FatDirEntry entry;
    uint32_t index;
    uint32_t size;
    uint32_t cluster;
    uint32_t sectors_per_cluster;
    uint32_t offset = 0;
    uint8_t sector_buffer[512];

    if (drive == 0 || !drive->valid) {
        return -1;
    }
    if (fat_find_entry(directory_cluster, name, &entry, &index) != 0) {
        return -1;
    }
    if (entry.attributes & FAT_ATTR_DIRECTORY) {
        return -2;
    }

    size = entry.file_size;
    if (size > buffer_size) {
        return -3;
    }

    cluster = entry.cluster_low;
    sectors_per_cluster = drive->bpb.sectors_per_cluster;

    while (offset < size) {
        if (cluster < 2 || cluster >= fat_eoc(fat_drive())) {
            return -4;
        }

        for (uint32_t sector_in_cluster = 0;
             sector_in_cluster < sectors_per_cluster && offset < size;
             sector_in_cluster++) {
            uint32_t absolute_sector =
                drive->data_start + (cluster - 2) * sectors_per_cluster +
                sector_in_cluster;

            if (disk_read_sectors(drive->start_lba + absolute_sector,
                                 sector_buffer, 1) != 0) {
                return -5;
            }

            uint32_t take = size - offset;
            if (take > 512) {
                take = 512;
            }
            memcpy(buffer + offset, sector_buffer, take);
            offset += take;
        }

        cluster = fat_get_cluster(cluster);
    }

    if (bytes_read != 0) {
        *bytes_read = size;
    }
    return 0;
}

/* Read a byte range from a file given its first cluster, without loading
 * the whole file.  Used by the image viewer and the Wubi IME data files. */
int fat_read_at(uint32_t start_cluster, uint32_t offset,
                void *buffer, uint32_t length)
{
    FatDrive *drive = fat_drive();
    uint32_t cluster_bytes;
    uint32_t cluster_index;
    uint32_t skip;
    uint32_t cluster;
    uint8_t *out = (uint8_t *)buffer;
    uint8_t sector[512];

    if (drive == 0 || !drive->valid || start_cluster < 2) {
        return -1;
    }

    cluster_bytes = drive->bpb.sectors_per_cluster * 512u;
    cluster_index = offset / cluster_bytes;
    skip = offset % cluster_bytes;
    cluster = start_cluster;

    while (cluster_index > 0 && cluster >= 2 && cluster < fat_eoc(fat_drive())) {
        cluster = fat_get_cluster(cluster);
        cluster_index--;
    }
    if (cluster < 2 || cluster >= fat_eoc(fat_drive())) {
        return -5;
    }

    while (length > 0) {
        uint32_t sector_index = skip / 512u;
        uint32_t in_sector = skip % 512u;
        uint32_t take = 512u - in_sector;
        uint32_t absolute;
        uint32_t i;

        if (take > length) {
            take = length;
        }
        absolute = drive->data_start +
                   (cluster - 2) * drive->bpb.sectors_per_cluster + sector_index;
        if (disk_read_sectors(drive->start_lba + absolute, sector, 1) != 0) {
            return -6;
        }
        for (i = 0; i < take; i++) {
            out[i] = sector[in_sector + i];
        }
        out += take;
        length -= take;
        skip += take;
        if (skip >= cluster_bytes) {
            skip = 0;
            cluster = fat_get_cluster(cluster);
            if (length > 0 && (cluster < 2 || cluster >= fat_eoc(fat_drive()))) {
                return -7;
            }
        }
    }
    return 0;
}

/* Name-based wrapper used by the image viewer. */
int fat_read_file_at(uint32_t directory_cluster, const char *name,
                     uint32_t offset, void *buffer, uint32_t length)
{
    FatDirEntry entry;
    uint32_t index;

    if (name == 0 || name[0] == '\0') {
        return -1;
    }
    if (fat_find_entry(directory_cluster, name, &entry, &index) != 0) {
        return -2;
    }
    if (entry.attributes & FAT_ATTR_DIRECTORY) {
        return -3;
    }
    if (offset >= entry.file_size) {
        return -4;
    }
    if (offset + length > entry.file_size) {
        length = entry.file_size - offset;
    }
    return fat_read_at(entry.cluster_low, offset, buffer, length);
}

int fat_write_file(uint32_t directory_cluster,
                   const char *name,
                   const char *data,
                   uint32_t length)
{
    FatDrive *drive = fat_drive();
    FatDirEntry entry;
    uint32_t index;
    int exists;
    uint32_t first_cluster = 0;
    uint32_t previous_cluster = 0;
    uint32_t sectors_per_cluster;
    uint32_t cluster_bytes;
    uint32_t needed_clusters;
    uint32_t offset = 0;

    if (drive == 0 || !drive->valid || name == 0 || name[0] == '\0') {
        return -1;
    }

    exists = (fat_find_entry(directory_cluster, name, &entry, &index) == 0);
    if (exists) {
        if (entry.attributes & FAT_ATTR_DIRECTORY) {
            return -1;
        }
        fat_free_chain(entry.cluster_low);
    } else {
        if (find_free_entry(directory_cluster, &index) != 0) {
            return -2;
        }
        memset(&entry, 0, sizeof(entry));
    }

    sectors_per_cluster = drive->bpb.sectors_per_cluster;
    cluster_bytes = sectors_per_cluster * 512u;
    needed_clusters = (length + cluster_bytes - 1u) / cluster_bytes;

    for (uint32_t i = 0; i < needed_clusters; i++) {
        uint32_t cluster = fat_allocate_cluster();
        if (cluster == 0) {
            return -3;
        }
        if (i == 0) {
            first_cluster = cluster;
        } else {
            fat_set_cluster(previous_cluster, cluster);
        }
        previous_cluster = cluster;
    }

    if (needed_clusters > 0) {
        fat_set_cluster(previous_cluster, fat_eoc_mark(drive));
    }

    uint32_t cluster = first_cluster;
    for (uint32_t i = 0; i < needed_clusters; i++) {
        for (uint32_t sector_in_cluster = 0;
             sector_in_cluster < sectors_per_cluster;
             sector_in_cluster++) {
            uint8_t sector[512];
            uint32_t take;

            memset(sector, 0, sizeof(sector));
            take = length - offset;
            if (take > 512) {
                take = 512;
            }
            if (take > 0) {
                memcpy(sector, data + offset, take);
            }

            uint32_t absolute_sector =
                drive->data_start + (cluster - 2) * sectors_per_cluster +
                sector_in_cluster;
            if (disk_write_sectors(drive->start_lba + absolute_sector,
                                  sector, 1) != 0) {
                return -4;
            }
            offset += take;
        }
        cluster = fat_get_cluster(cluster);
    }

    char normalized_name[11];

    memset(&entry, 0, sizeof(entry));
    fat_normalize_name(name, normalized_name);
    memcpy(entry.name, normalized_name, 8);
    memcpy(entry.extension, normalized_name + 8, 3);
    entry.attributes = FAT_ATTR_ARCHIVE;
    entry.cluster_low = (uint16_t)first_cluster;
    entry.file_size = length;

    if (directory_write_entry(directory_cluster, index, &entry) != 0) {
        return -5;
    }

    fat_flush();
    return 0;
}

/* ------------------------------------------------------------------ *
 * streaming writer (used by the downloader)
 * ------------------------------------------------------------------ */

static int writer_flush_sector(FatWriter *w)
{
    FatDrive *drive = fat_drive();
    uint8_t sector[512];
    uint32_t absolute;

    if (drive == 0 || w == 0 || !w->active) {
        return -1;
    }
    if (w->last_cluster == 0) {
        uint32_t cluster = fat_allocate_cluster();

        if (cluster == 0) {
            return -1;
        }
        if (w->first_cluster == 0) {
            w->first_cluster = cluster;
        } else {
            fat_set_cluster(w->last_cluster, cluster);
        }
        w->last_cluster = cluster;
        w->sector_index = 0;
    }

    memset(sector, 0, sizeof(sector));
    if (w->buf_len > 0) {
        memcpy(sector, w->buf, w->buf_len);
    }

    absolute = drive->data_start +
               (w->last_cluster - 2) * w->sectors_per_cluster + w->sector_index;
    if (disk_write_sectors(drive->start_lba + absolute, sector, 1) != 0) {
        return -1;
    }

    w->sector_index++;
    w->buf_len = 0;
    return 0;
}

int fat_writer_open(uint32_t directory_cluster, const char *name, FatWriter *w)
{
    FatDrive *drive = fat_drive();
    FatDirEntry entry;
    uint32_t index;
    char normalized[11];

    if (drive == 0 || !drive->valid || w == 0 || name == 0 || name[0] == '\0') {
        return -1;
    }

    memset(w, 0, sizeof(*w));

    if (fat_find_entry(directory_cluster, name, &entry, &index) == 0) {
        if (entry.attributes & FAT_ATTR_DIRECTORY) {
            return -2;
        }
        fat_free_chain(entry.cluster_low);
    } else if (find_free_entry(directory_cluster, &index) != 0) {
        return -3;
    }

    fat_normalize_name(name, normalized);
    memcpy(w->name, normalized, 11);
    w->dir_cluster = directory_cluster;
    w->index = index;
    w->sectors_per_cluster = drive->bpb.sectors_per_cluster;
    w->active = 1;

    /* Publish an empty entry right away so the file shows up in DIR while the
       transfer runs; close() rewrites size and first cluster. */
    memset(&entry, 0, sizeof(entry));
    memcpy(entry.name, normalized, 8);
    memcpy(entry.extension, normalized + 8, 3);
    entry.attributes = FAT_ATTR_ARCHIVE;
    if (directory_write_entry(directory_cluster, index, &entry) != 0) {
        w->active = 0;
        return -4;
    }
    return 0;
}

/* Open an existing file for appending: keep its cluster chain, walk to the
 * last cluster, and bring the partially-filled final sector back into the
 * write buffer. A missing file is created (same as fat_writer_open). */
int fat_writer_open_append(uint32_t directory_cluster, const char *name,
                           FatWriter *w)
{
    FatDrive *drive = fat_drive();
    FatDirEntry entry;
    uint32_t index;
    char normalized[11];
    uint32_t first;
    uint32_t size;
    uint32_t last;
    uint32_t cluster_bytes;
    uint32_t rem;
    uint32_t used_in_last;
    uint32_t sector_index;
    uint32_t buf_len;
    uint32_t absolute;
    uint8_t sector[512];

    if (drive == 0 || !drive->valid || w == 0 || name == 0 || name[0] == '\0') {
        return -1;
    }

    memset(w, 0, sizeof(*w));

    if (fat_find_entry(directory_cluster, name, &entry, &index) != 0) {
        return fat_writer_open(directory_cluster, name, w);
    }
    if (entry.attributes & FAT_ATTR_DIRECTORY) {
        return -2;
    }

    fat_normalize_name(name, normalized);
    memcpy(w->name, normalized, 11);
    w->dir_cluster = directory_cluster;
    w->index = index;
    w->sectors_per_cluster = drive->bpb.sectors_per_cluster;
    w->active = 1;

    first = entry.cluster_low;
    size = entry.file_size;
    w->written = size;

    /* Empty file with no cluster chain: the first write allocates one. */
    if (first < 2 || size == 0) {
        w->first_cluster = 0;
        w->last_cluster = 0;
        w->sector_index = 0;
        w->buf_len = 0;
        return 0;
    }

    /* Walk the existing chain to its final cluster. */
    last = first;
    while (last >= 2 && last < fat_eoc(fat_drive())) {
        uint32_t next = fat_get_cluster(last);

        if (next == 0 || next >= fat_eoc(fat_drive()) || next == last) {
            break;
        }
        last = next;
    }

    cluster_bytes = (uint32_t)drive->bpb.sectors_per_cluster * 512u;
    rem = size % cluster_bytes;
    used_in_last = (rem == 0) ? cluster_bytes : rem;
    sector_index = used_in_last / 512u;
    buf_len = used_in_last % 512u;

    w->first_cluster = first;
    w->last_cluster = last;
    w->sector_index = sector_index;
    w->buf_len = buf_len;

    /* Re-read the partially filled final sector so the next bytes continue
     * it instead of overwriting the old tail. */
    if (buf_len > 0) {
        absolute = drive->data_start +
                   (last - 2) * drive->bpb.sectors_per_cluster +
                   sector_index;
        if (disk_read_sectors(drive->start_lba + absolute, sector, 1) != 0) {
            w->active = 0;
            return -3;
        }
        memcpy(w->buf, sector, buf_len);
    }
    return 0;
}

int fat_writer_write(FatWriter *w, const void *data, uint32_t length)
{
    const uint8_t *p = (const uint8_t *)data;

    if (w == 0 || !w->active) {
        return -1;
    }
    if (w->sector_index >= w->sectors_per_cluster) {
        uint32_t cluster;

        /* Current cluster is full: allocate and chain a fresh one. */
        cluster = fat_allocate_cluster();
        if (cluster == 0) {
            return -1;
        }
        fat_set_cluster(w->last_cluster, cluster);
        w->last_cluster = cluster;
        w->sector_index = 0;
    }

    while (length > 0) {
        uint32_t room = 512u - w->buf_len;
        uint32_t take = length < room ? length : room;

        memcpy(w->buf + w->buf_len, p, take);
        w->buf_len += take;
        p += take;
        length -= take;
        w->written += take;

        if (w->buf_len == 512u) {
            if (writer_flush_sector(w) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

int fat_writer_close(FatWriter *w, int ok)
{
    FatDirEntry entry;

    if (w == 0 || !w->active) {
        return -1;
    }

    if (!ok) {
        if (w->first_cluster != 0) {
            fat_free_chain(w->first_cluster);
        }
        fat_delete_file(w->dir_cluster, w->name);
        fat_flush();
        w->active = 0;
        return -1;
    }

    if (w->buf_len > 0) {
        if (writer_flush_sector(w) != 0) {
            w->active = 0;
            return -1;
        }
    }

    memset(&entry, 0, sizeof(entry));
    memcpy(entry.name, w->name, 8);
    memcpy(entry.extension, w->name + 8, 3);
    entry.attributes = FAT_ATTR_ARCHIVE;
    entry.cluster_low = (uint16_t)w->first_cluster;
    entry.file_size = w->written;
    if (directory_write_entry(w->dir_cluster, w->index, &entry) != 0) {
        w->active = 0;
        return -1;
    }

    fat_flush();
    w->active = 0;
    return 0;
}

int fat_delete_file(uint32_t directory_cluster, const char *name)
{
    FatDrive *drive = fat_drive();
    FatDirEntry entry;
    uint32_t index;
    uint32_t sector_index;
    uint32_t offset;
    uint8_t sector[512];

    if (drive == 0 || !drive->valid || name == 0 || name[0] == '\0') {
        return -1;
    }

    if (fat_find_entry(directory_cluster, name, &entry, &index) != 0) {
        return -2;
    }
    if (entry.attributes & FAT_ATTR_DIRECTORY) {
        return -3;
    }

    fat_free_chain(entry.cluster_low);

    sector_index = index / 16u;
    offset = (index % 16u) * 32u;
    if (directory_read_sector(directory_cluster, sector_index, sector) != 0) {
        return -4;
    }

    sector[offset] = 0xE5;
    if (directory_write_sector(directory_cluster, sector_index, sector) != 0) {
        return -5;
    }

    fat_flush();
    return 0;
}

/*
 * Rename a file or directory.  Only the 11 byte name inside the directory
 * entry changes: the attribute byte, the first cluster and the size, as well
 * as the data area and the FAT chain, are left exactly as they were.
 */
int fat_rename(uint32_t directory_cluster, const char *name,
               const char *new_name)
{
    FatDrive *drive = fat_drive();
    FatDirEntry entry;
    FatDirEntry clash;
    uint32_t index;
    uint32_t sector_index;
    uint32_t offset;
    uint8_t sector[512];
    char normalized[11];

    if (drive == 0 || !drive->valid || name == 0 || new_name == 0 ||
        name[0] == '\0' || new_name[0] == '\0') {
        return -1;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return -1;
    }
    if (strcmp(name, new_name) == 0) {
        return 0;
    }
    if (fat_find_entry(directory_cluster, name, &entry, &index) != 0) {
        return -2;
    }
    if (fat_find_entry(directory_cluster, new_name, &clash, 0) == 0) {
        return -3;
    }

    fat_normalize_name(new_name, normalized);
    sector_index = index / 16u;
    offset = (index % 16u) * 32u;
    if (directory_read_sector(directory_cluster, sector_index, sector) != 0) {
        return -4;
    }
    memcpy(sector + offset, normalized, 11);
    if (directory_write_sector(directory_cluster, sector_index, sector) != 0) {
        return -5;
    }

    fat_flush();
    return 0;
}

int fat_make_directory(uint32_t parent_cluster, const char *name)
{
    FatDrive *drive = fat_drive();
    FatDirEntry entry;
    uint32_t index;
    uint32_t cluster;
    uint32_t sectors_per_cluster;
    uint32_t i;
    uint8_t sector[512];
    char normalized_name[11];

    if (drive == 0 || !drive->valid || name == 0 || name[0] == '\0') {
        return -1;
    }

    if (fat_find_entry(parent_cluster, name, &entry, &index) == 0) {
        return -2;
    }

    cluster = fat_allocate_cluster();
    if (cluster == 0) {
        return -3;
    }
    fat_set_cluster(cluster, fat_eoc_mark(drive));

    sectors_per_cluster = drive->bpb.sectors_per_cluster;
    for (i = 0; i < sectors_per_cluster; i++) {
        memset(sector, 0, sizeof(sector));

        if (i == 0) {
            memset(&entry, 0, sizeof(entry));
            memset(entry.name, ' ', 8);
            memset(entry.extension, ' ', 3);
            entry.name[0] = '.';
            entry.attributes = FAT_ATTR_DIRECTORY;
            entry.cluster_low = (uint16_t)cluster;
            memcpy(sector, &entry, sizeof(entry));

            memset(&entry, 0, sizeof(entry));
            memset(entry.name, ' ', 8);
            memset(entry.extension, ' ', 3);
            entry.name[0] = '.';
            entry.name[1] = '.';
            entry.attributes = FAT_ATTR_DIRECTORY;
            entry.cluster_low = (uint16_t)parent_cluster;
            memcpy(sector + 32, &entry, sizeof(entry));
        }

        if (directory_write_sector(cluster, i, sector) != 0) {
            return -4;
        }
    }

    if (find_free_entry(parent_cluster, &index) != 0) {
        return -5;
    }

    memset(&entry, 0, sizeof(entry));
    fat_normalize_name(name, normalized_name);
    memcpy(entry.name, normalized_name, 8);
    memcpy(entry.extension, normalized_name + 8, 3);
    entry.attributes = FAT_ATTR_DIRECTORY;
    entry.cluster_low = (uint16_t)cluster;
    entry.file_size = 0;

    if (directory_write_entry(parent_cluster, index, &entry) != 0) {
        return -6;
    }

    fat_flush();
    return 0;
}

typedef struct {
    int nonempty;
} EmptyContext;

static int empty_directory_callback(const FatDirEntry *entry, uint32_t index,
                                    void *context)
{
    EmptyContext *context_ptr = (EmptyContext *)context;
    (void)index;

    if ((uint8_t)entry->name[0] == 0x00 ||
        (uint8_t)entry->name[0] == 0xE5) {
        return 0;
    }

    /* An empty directory only contains the "." and ".." entries. */
    if (entry->name[0] == '.' &&
        (entry->name[1] == ' ' || entry->name[1] == '.')) {
        return 0;
    }

    context_ptr->nonempty = 1;
    return 1;
}

int fat_remove_directory(uint32_t parent_cluster, const char *name)
{
    FatDrive *drive = fat_drive();
    FatDirEntry entry;
    uint32_t index;
    uint32_t sector_index;
    uint32_t offset;
    uint8_t sector[512];
    EmptyContext empty;

    if (drive == 0 || !drive->valid || name == 0 || name[0] == '\0') {
        return -1;
    }

    /* Never remove the special "." / ".." entries or the root directory. */
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
        strcmp(name, "\\") == 0 || strcmp(name, "/") == 0) {
        return -4;
    }

    if (fat_find_entry(parent_cluster, name, &entry, &index) != 0) {
        return -1;
    }
    if ((entry.attributes & FAT_ATTR_DIRECTORY) == 0) {
        return -2;
    }

    /* The shell cannot remove the directory it is currently inside. */
    if (drive->current_directory == entry.cluster_low) {
        return -5;
    }

    /*
     * fat_dir_foreach returns 0 when the whole directory was scanned, 1 when
     * the callback asked to stop early (our "found a real entry" signal), and
     * a negative value only on an actual sector read error.
     */
    int foreach_result;

    empty.nonempty = 0;
    foreach_result = fat_dir_foreach(entry.cluster_low,
                                     empty_directory_callback, &empty);
    if (foreach_result < 0) {
        return -6;
    }
    if (empty.nonempty) {
        return -3;
    }

    /* Release the directory's cluster chain (its "." / ".." sectors). */
    fat_free_chain(entry.cluster_low);

    /* Mark the parent directory entry as deleted (0xE5). */
    sector_index = index / 16u;
    offset = (index % 16u) * 32u;
    if (directory_read_sector(parent_cluster, sector_index, sector) != 0) {
        return -7;
    }
    sector[offset] = 0xE5;
    if (directory_write_sector(parent_cluster, sector_index, sector) != 0) {
        return -8;
    }

    fat_flush();
    return 0;
}

static void trim_directory_name(const char normalized[11], char output[12])
{
    int length = 0;

    for (int i = 0; i < 8; i++) {
        if (normalized[i] != ' ') {
            output[length++] = normalized[i];
        }
    }
    if (normalized[8] != ' ') {
        output[length++] = '.';
        for (int i = 8; i < 11; i++) {
            if (normalized[i] != ' ') {
                output[length++] = normalized[i];
            }
        }
    }
    output[length] = '\0';
}

int fat_change_directory(const char *name)
{
    FatDrive *drive = fat_drive();
    FatDirEntry entry;
    uint32_t index;

    if (drive == 0 || !drive->valid || name == 0) {
        return -1;
    }
    if (name[0] == '\0') {
        return 0;
    }

    if (strcmp(name, "\\") == 0 || strcmp(name, "/") == 0) {
        drive->current_directory = 0;
        strcpy(drive->current_path, "/");
        return 0;
    }

    if (strcmp(name, ".") == 0) {
        return 0;
    }

    if (strcmp(name, "..") == 0) {
        if (drive->current_directory == 0) {
            return 0;
        }
        if (fat_find_entry(drive->current_directory, "..", &entry, &index) != 0) {
            return -1;
        }
        drive->current_directory = entry.cluster_low;

        /*
         * current_path ends with '/' after entering a directory.  Drop that
         * trailing slash first, then cut at the previous slash so the last
         * path component is removed.  The root is represented as "/".
         */
        size_t path_length = strlen(drive->current_path);
        char *last_slash;

        if (path_length > 1 && drive->current_path[path_length - 1] == '/') {
            drive->current_path[path_length - 1] = '\0';
        }
        last_slash = strrchr(drive->current_path, '/');
        if (last_slash == 0 || last_slash == drive->current_path) {
            strcpy(drive->current_path, "/");
        } else {
            *last_slash = '\0';
        }
        return 0;
    }

    if (fat_find_entry(drive->current_directory, name, &entry, &index) != 0) {
        return -1;
    }
    if ((entry.attributes & FAT_ATTR_DIRECTORY) == 0) {
        return -2;
    }

    char display_name[12];
    trim_directory_name(entry.name, display_name);
    drive->current_directory = entry.cluster_low;

    if (strcmp(drive->current_path, "/") == 0) {
        strcpy(drive->current_path, "/");
        strcat(drive->current_path, display_name);
        strcat(drive->current_path, "/");
    } else {
        size_t path_length = strlen(drive->current_path);
        if (path_length > 0 && drive->current_path[path_length - 1] != '/') {
            strcat(drive->current_path, "/");
        }
        strcat(drive->current_path, display_name);
        strcat(drive->current_path, "/");
    }

    return 0;
}

const char *fat_current_path(void)
{
    FatDrive *drive = fat_drive();
    return drive ? drive->current_path : "/";
}

/* Flush any cached FAT sector before raw partition operations/remounts. */
void fat_sync(void)
{
    fat_flush();
}
