#ifndef MINIOS_DISKMGR_H
#define MINIOS_DISKMGR_H

#include <stdint.h>

#define DISKMAN_OK              0
#define DISKMAN_ERR_IO         -1
#define DISKMAN_ERR_GEOMETRY   -2
#define DISKMAN_ERR_FS         -3
#define DISKMAN_ERR_TOO_SMALL_C -4
#define DISKMAN_ERR_TOO_SMALL_D -5
#define DISKMAN_ERR_RANGE      -6
#define DISKMAN_ERR_CAPACITY   -7

typedef struct {
    uint32_t part_start;      /* LBA where C: starts */
    uint32_t total_sectors;   /* C + D movable area */
    uint32_t c_start;
    uint32_t c_sectors;
    uint32_t d_start;
    uint32_t d_sectors;
    uint32_t c_min_sectors;   /* enough for allocated C: clusters */
    uint32_t d_min_sectors;
} DiskLayout;

int diskman_get_layout(DiskLayout *layout);
int diskman_resize_c_sectors(uint32_t new_c_sectors);
int diskman_resize_d_sectors(uint32_t new_d_sectors);
int diskman_resize_c_mb(uint32_t c_mb);
int diskman_resize_d_mb(uint32_t d_mb);
const char *diskman_error_text(int code);
uint32_t diskman_min_mb(uint32_t sectors);
void diskman_command(const char *line);
void diskman_run(void);

#endif
