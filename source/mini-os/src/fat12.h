#ifndef MINIOS_FAT12_H
#define MINIOS_FAT12_H

#include <stdint.h>

#define FAT_PARTITION_COUNT 2
#define FAT_C_START_LBA     2048u
#define FAT_D_START_LBA     2084864u
#define FAT_D_LEGACY_START_LBA 14336u
#define FAT_PARTITION_SECTORS 12288u
#define FAT_C_PARTITION_SECTORS 2082816u

/* Partition-mode layout: C: starts at partition LBA 0, D: immediately after
   it, and the raw kernel lives in the trailing 2048 sectors. */
#define FAT_PART_D_START_LBA         FAT_C_PARTITION_SECTORS
#define FAT_PART_KERNEL_START_LBA    (FAT_C_PARTITION_SECTORS + FAT_PARTITION_SECTORS)
#define FAT_PART_KERNEL_MAX_SECTORS  2048u

#define FAT_ATTR_READ_ONLY 0x01
#define FAT_ATTR_HIDDEN    0x02
#define FAT_ATTR_SYSTEM    0x04
#define FAT_ATTR_VOLUME_ID 0x08
#define FAT_ATTR_DIRECTORY 0x10
#define FAT_ATTR_ARCHIVE   0x20

typedef struct __attribute__((packed)) {
    uint8_t jump[3];
    char oem[8];
    uint16_t bytes_per_sector;
    uint8_t sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t num_fats;
    uint16_t root_entries;
    uint16_t total_sectors_16;
    uint8_t media;
    uint16_t fat_size_sectors;
    uint16_t sectors_per_track;
    uint16_t head_count;
    uint32_t hidden_sectors;
    uint32_t total_sectors_32;
    uint8_t drive_number;
    uint8_t reserved1;
    uint8_t boot_signature;
    uint32_t volume_id;
    char volume_label[11];
    char fs_type[8];
} FatBpb;

typedef struct __attribute__((packed)) {
    char name[8];
    char extension[3];
    uint8_t attributes;
    uint8_t reserved;
    uint8_t creation_tenth;
    uint16_t creation_time;
    uint16_t creation_date;
    uint16_t last_access_date;
    uint16_t cluster_high;
    uint16_t write_time;
    uint16_t write_date;
    uint16_t cluster_low;
    uint32_t file_size;
} FatDirEntry;

typedef struct {
    int valid;
    uint32_t start_lba;
    FatBpb bpb;
    uint32_t fat_start;
    uint32_t root_start;
    uint32_t data_start;
    uint32_t root_sectors;
    uint32_t data_sectors;
    uint32_t max_cluster;
    uint32_t alloc_hint;
    int fat16;
    uint32_t current_directory;
    char current_path[64];
} FatDrive;

typedef int (*FatDirCallback)(const FatDirEntry *entry, uint32_t index, void *context);

void fat_init(void);
int fat_mount(int drive_index, uint32_t start_lba);
int fat_select(int drive_index);
void fat_sync(void);
FatDrive *fat_current(void);
int fat_current_drive(void);

void fat_normalize_name(const char *input, char output[11]);
int fat_dir_foreach(uint32_t directory_cluster, FatDirCallback callback, void *context);
int fat_find_entry(uint32_t directory_cluster, const char *name,
                   FatDirEntry *entry, uint32_t *index);
int fat_read_at(uint32_t start_cluster, uint32_t offset,
                void *buffer, uint32_t length);
int fat_read_file_at(uint32_t directory_cluster, const char *name,
                     uint32_t offset, void *buffer, uint32_t length);
int fat_read_file(uint32_t directory_cluster, const char *name,
                  char *buffer, uint32_t buffer_size, uint32_t *bytes_read);
int fat_write_file(uint32_t directory_cluster, const char *name,
                   const char *data, uint32_t length);
int fat_delete_file(uint32_t directory_cluster, const char *name);
int fat_make_directory(uint32_t parent_cluster, const char *name);
int fat_rename(uint32_t directory_cluster, const char *name,
               const char *new_name);

/*
 * Streaming writer: a download can be several hundred KB while RAM is 32 MB,
 * so bytes are pushed straight to disk instead of being buffered whole.
 * fat_writer_open() truncates an existing file, fat_writer_close(ok=0) throws
 * the partial file away again.
 */
typedef struct {
    uint32_t dir_cluster;
    uint32_t index;
    uint32_t first_cluster;
    uint32_t last_cluster;
    uint32_t sector_index;
    uint32_t sectors_per_cluster;
    uint32_t written;
    uint32_t buf_len;
    int active;
    char name[11];
    uint8_t buf[512];
} FatWriter;

int fat_writer_open(uint32_t directory_cluster, const char *name, FatWriter *w);
int fat_writer_open_append(uint32_t directory_cluster, const char *name,
                           FatWriter *w);
int fat_writer_write(FatWriter *w, const void *data, uint32_t length);
int fat_writer_close(FatWriter *w, int ok);
int fat_remove_directory(uint32_t parent_cluster, const char *name);
int fat_change_directory(const char *name);
const char *fat_current_path(void);

#endif
