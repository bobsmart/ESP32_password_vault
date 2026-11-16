#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "pin_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_MEDIA_FILES 32
#define MAX_FILENAME_LEN 64

typedef struct {
    char filename[MAX_FILENAME_LEN];
    char full_path[MAX_FILENAME_LEN + 16];
    size_t size_bytes;
    bool is_directory;
} media_file_item_t;

// Initialize MicroSD card in 4-bit SDIO mode
bool sd_card_init(void);

// Unmount the card
void sd_card_unmount(void);

// Check if SD card is mounted
bool sd_card_is_mounted(void);

// Total and used space in megabytes
uint64_t sd_card_get_total_mb(void);
uint64_t sd_card_get_used_mb(void);

// Scan directory for playable files (.mjpeg, .mjpg, .avi, .jpg)
int sd_card_scan_media_files(const char* dir_path, media_file_item_t* out_list, int max_items);

#ifdef __cplusplus
}
#endif
