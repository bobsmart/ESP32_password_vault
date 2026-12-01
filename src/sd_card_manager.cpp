#include "sd_card_manager.h"
#include <Arduino.h>
#include <SD_MMC.h>
#include <FS.h>
#include <string.h>

static bool s_is_mounted = false;

bool sd_card_init(void) {
    if (s_is_mounted) {
        return true;
    }

    Serial.println("[SD] Initializing MicroSD in 4-bit SDIO mode...");

    if (!SD_MMC.setPins(SDIO_PIN_CLK, SDIO_PIN_CMD, SDIO_PIN_D0, SDIO_PIN_D1, SDIO_PIN_D2, SDIO_PIN_D3)) {
        Serial.println("[SD] ERROR: Failed to assign SDIO pins!");
        return false;
    }

    // Mount point "/sdcard". mode1bit = false (4-bit), format_if_mount_failed = false.
    if (!SD_MMC.begin("/sdcard", false, false, 40000)) {
        Serial.println("[SD] Mount Failed! Insert a FAT32 formatted MicroSD card and reset.");
        s_is_mounted = false;
        return false;
    }

    uint8_t cardType = SD_MMC.cardType();
    const char* typeStr = "Unknown";
    if (cardType == CARD_MMC)       typeStr = "MMC";
    else if (cardType == CARD_SD)   typeStr = "SDSC";
    else if (cardType == CARD_SDHC) typeStr = "SDHC/SDXC";

    Serial.printf("[SD] Card Type: %s | %llu MB total, %llu MB used\n",
                  typeStr,
                  (unsigned long long)(SD_MMC.totalBytes() / (1024ULL * 1024ULL)),
                  (unsigned long long)(SD_MMC.usedBytes()  / (1024ULL * 1024ULL)));

    s_is_mounted = true;
    return true;
}

void sd_card_unmount(void) {
    if (s_is_mounted) {
        SD_MMC.end();
        s_is_mounted = false;
    }
}

bool sd_card_is_mounted(void) {
    return s_is_mounted;
}

uint64_t sd_card_get_total_mb(void) {
    if (!s_is_mounted) return 0;
    return SD_MMC.totalBytes() / (1024ULL * 1024ULL);
}

uint64_t sd_card_get_used_mb(void) {
    if (!s_is_mounted) return 0;
    return SD_MMC.usedBytes() / (1024ULL * 1024ULL);
}

// =============================================================================
// Helpers
//
// IMPORTANT: Paths given to SD_MMC.open() are RELATIVE TO THE MOUNT POINT.
// FS::open() prepends "/sdcard", so the card root is "/" and NOT "/sdcard".
// =============================================================================

static const char* ext_of(const char* name) {
    const char* dot = strrchr(name, '.');
    return dot ? dot : "";
}

bool sd_path_is_audio(const char* name) {
    const char* e = ext_of(name);
    return (strcasecmp(e, ".mp3")  == 0 ||
            strcasecmp(e, ".wav")  == 0 ||
            strcasecmp(e, ".flac") == 0 ||
            strcasecmp(e, ".aac")  == 0 ||
            strcasecmp(e, ".m4a")  == 0);
}

bool sd_path_is_image(const char* name) {
    const char* e = ext_of(name);
    return (strcasecmp(e, ".jpg")  == 0 ||
            strcasecmp(e, ".jpeg") == 0 ||
            strcasecmp(e, ".png")  == 0 ||
            strcasecmp(e, ".bmp")  == 0);
}

// File::name() may return "NAME.EXT" or "/dir/NAME.EXT"
static const char* base_name(const char* p) {
    const char* slash = strrchr(p, '/');
    return slash ? slash + 1 : p;
}

static void make_path(char* out, size_t out_len, const char* dir, const char* name) {
    if (strcmp(dir, "/") == 0) {
        snprintf(out, out_len, "/%s", name);
    } else {
        snprintf(out, out_len, "%s/%s", dir, name);
    }
}

static bool matches_filter(const char* name, sd_filter_t filter) {
    switch (filter) {
        case SD_FILTER_AUDIO: return sd_path_is_audio(name);
        case SD_FILTER_IMAGE: return sd_path_is_image(name);
        default:              return sd_path_is_audio(name) || sd_path_is_image(name);
    }
}

int sd_card_scan_files(const char* dir_path, media_file_item_t* out_list,
                       int max_items, sd_filter_t filter) {
    if (!s_is_mounted || !out_list || max_items <= 0) {
        return 0;
    }

    const char* dir = (dir_path && dir_path[0]) ? dir_path : "/";

    File root = SD_MMC.open(dir);
    if (!root) {
        Serial.printf("[SD] Could not open dir '%s'\n", dir);
        return 0;
    }
    if (!root.isDirectory()) {
        root.close();
        Serial.printf("[SD] '%s' is not a directory\n", dir);
        return 0;
    }

    int count = 0;

    // Synthesised ".." entry so the UI can navigate up
    if (strcmp(dir, "/") != 0 && count < max_items) {
        strncpy(out_list[count].filename, "..", MAX_FILENAME_LEN - 1);
        out_list[count].filename[MAX_FILENAME_LEN - 1] = '\0';
        out_list[count].full_path[0] = '\0';
        out_list[count].size_bytes = 0;
        out_list[count].is_directory = true;
        count++;
    }

    File f = root.openNextFile();
    while (f && count < max_items) {
        const char* leaf = base_name(f.name());

        if (leaf[0] != '.') {
            if (f.isDirectory()) {
                strncpy(out_list[count].filename, leaf, MAX_FILENAME_LEN - 1);
                out_list[count].filename[MAX_FILENAME_LEN - 1] = '\0';
                make_path(out_list[count].full_path, sizeof(out_list[count].full_path), dir, leaf);
                out_list[count].size_bytes = 0;
                out_list[count].is_directory = true;
                count++;
            } else if (matches_filter(leaf, filter)) {
                strncpy(out_list[count].filename, leaf, MAX_FILENAME_LEN - 1);
                out_list[count].filename[MAX_FILENAME_LEN - 1] = '\0';
                make_path(out_list[count].full_path, sizeof(out_list[count].full_path), dir, leaf);
                out_list[count].size_bytes = f.size();
                out_list[count].is_directory = false;
                count++;
            }
        }
        f = root.openNextFile();
    }
    root.close();

    Serial.printf("[SD] '%s': %d entr%s\n", dir, count, (count == 1) ? "y" : "ies");
    return count;
}

// Recursively collect files (directories are not returned)
static int scan_deep_walk(const char* dir, media_file_item_t* out_list,
                          int count, int max_items, sd_filter_t filter, int depth, int max_depth) {
    if (depth > max_depth || count >= max_items) return count;

    File root = SD_MMC.open(dir);
    if (!root || !root.isDirectory()) return count;

    File f = root.openNextFile();
    while (f && count < max_items) {
        const char* leaf = base_name(f.name());
        if (leaf[0] != '.') {
            char child[MAX_FILENAME_LEN + 16];
            make_path(child, sizeof(child), dir, leaf);

            if (f.isDirectory()) {
                count = scan_deep_walk(child, out_list, count, max_items, filter, depth + 1, max_depth);
            } else if (matches_filter(leaf, filter)) {
                strncpy(out_list[count].filename, leaf, MAX_FILENAME_LEN - 1);
                out_list[count].filename[MAX_FILENAME_LEN - 1] = '\0';
                strncpy(out_list[count].full_path, child, sizeof(out_list[count].full_path) - 1);
                out_list[count].full_path[sizeof(out_list[count].full_path) - 1] = '\0';
                out_list[count].size_bytes = f.size();
                out_list[count].is_directory = false;
                count++;
            }
        }
        f = root.openNextFile();
    }
    root.close();
    return count;
}

int sd_card_scan_deep(const char* dir_path, media_file_item_t* out_list,
                      int start_index, int max_items, sd_filter_t filter, int max_depth) {
    if (!s_is_mounted || !out_list || start_index >= max_items) return start_index;
    const char* dir = (dir_path && dir_path[0]) ? dir_path : "/";
    return scan_deep_walk(dir, out_list, start_index, max_items, filter, 0, max_depth);
}

// =============================================================================
// Default media roots
// FAT lookups are case-insensitive, so "/music" resolves to an existing "Music".
// =============================================================================

bool sd_dir_exists(const char* path) {
    if (!s_is_mounted || !path) return false;

    File f = SD_MMC.open(path);
    if (!f) return false;
    bool ok = f.isDirectory();
    f.close();
    return ok;
}

const char* sd_music_root(void) {
    if (sd_dir_exists("/Music")) return "/Music";
    if (sd_dir_exists("/music")) return "/music";
    return "/";
}

const char* sd_images_root(void) {
    if (sd_dir_exists("/Images")) return "/Images";
    if (sd_dir_exists("/images")) return "/images";
    return "/";
}
