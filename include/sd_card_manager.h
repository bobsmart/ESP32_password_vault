#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "pin_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_MEDIA_FILES 96
#define MAX_FILENAME_LEN 64

typedef struct {
    char filename[MAX_FILENAME_LEN];
    char full_path[MAX_FILENAME_LEN + 16];
    size_t size_bytes;
    bool is_directory;
} media_file_item_t;

typedef enum {
    SD_FILTER_ALL = 0,
    SD_FILTER_AUDIO,
    SD_FILTER_IMAGE,
} sd_filter_t;

// Initialize MicroSD card in 4-bit SDIO mode
bool sd_card_init(void);

// Unmount the card
void sd_card_unmount(void);

// Check if SD card is mounted
bool sd_card_is_mounted(void);

// Total and used space in megabytes
uint64_t sd_card_get_total_mb(void);
uint64_t sd_card_get_used_mb(void);

// List one directory level (mount-relative: "/" is the card root).
// Directories are always included; files are filtered by extension.
int sd_card_scan_files(const char* dir_path, media_file_item_t* out_list,
                       int max_items, sd_filter_t filter);

// Recursively collect files below dir_path (directories are NOT returned).
// Appends to out_list starting at start_index; returns the new total count.
int sd_card_scan_deep(const char* dir_path, media_file_item_t* out_list,
                      int start_index, int max_items, sd_filter_t filter, int max_depth);

// Extension helpers (filename only)
bool sd_path_is_audio(const char* name);
bool sd_path_is_image(const char* name);

// True when a mount-relative path exists and is a directory
bool sd_dir_exists(const char* path);

// Default media roots: "/Music" and "/Images" when present, otherwise "/"
const char* sd_music_root(void);
const char* sd_images_root(void);

#ifdef __cplusplus
}
#endif
