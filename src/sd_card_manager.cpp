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

    // Set 4-bit SDIO pins for ES3C40P
    if (!SD_MMC.setPins(SDIO_PIN_CLK, SDIO_PIN_CMD, SDIO_PIN_D0, SDIO_PIN_D1, SDIO_PIN_D2, SDIO_PIN_D3)) {
        Serial.println("[SD] ERROR: Failed to assign SDIO pins!");
        return false;
    }

    // Mount point is "/sdcard". mode1bit = false (4-bit), format_if_mount_failed = false.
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

    uint64_t totalMb = SD_MMC.totalBytes() / (1024ULL * 1024ULL);
    uint64_t usedMb  = SD_MMC.usedBytes()  / (1024ULL * 1024ULL);

    Serial.printf("[SD] Card Type: %s | %llu MB total, %llu MB used\n",
                  typeStr, (unsigned long long)totalMb, (unsigned long long)usedMb);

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
// Scanning helpers
//
// IMPORTANT: Paths given to SD_MMC.open() are RELATIVE TO THE MOUNT POINT.
// FS::open() prepends the mount point ("/sdcard"), so the card root is "/"
// and NOT "/sdcard" — passing "/sdcard" would look for "/sdcard/sdcard".
// =============================================================================

static bool is_playable_media(const char* name) {
    const char* dot = strrchr(name, '.');
    if (!dot) return false;
    return (strcasecmp(dot, ".mjpeg") == 0 ||
            strcasecmp(dot, ".mjpg")  == 0 ||
            strcasecmp(dot, ".avi")   == 0 ||
            strcasecmp(dot, ".jpg")   == 0 ||
            strcasecmp(dot, ".jpeg")  == 0);
}

// Depending on core version File::name() may return "NAME.EXT" or "/dir/NAME.EXT"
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

// Scan a single directory level; returns the updated entry count
static int scan_dir(const char* dir, media_file_item_t* out_list, int count, int max_items) {
    File root = SD_MMC.open(dir);
    if (!root) {
        Serial.printf("[SD] Could not open dir '%s'\n", dir);
        return count;
    }
    if (!root.isDirectory()) {
        root.close();
        Serial.printf("[SD] '%s' is not a directory\n", dir);
        return count;
    }

    File f = root.openNextFile();
    while (f && count < max_items) {
        const char* leaf = base_name(f.name());

        if (f.isDirectory()) {
            // List folders so the user can see structure (browsing is one level deep)
            if (leaf[0] != '.') {
                strncpy(out_list[count].filename, leaf, MAX_FILENAME_LEN - 1);
                out_list[count].filename[MAX_FILENAME_LEN - 1] = '\0';
                make_path(out_list[count].full_path, sizeof(out_list[count].full_path), dir, leaf);
                out_list[count].size_bytes = 0;
                out_list[count].is_directory = true;
                count++;
            }
        } else if (leaf[0] != '.' && is_playable_media(leaf)) {
            strncpy(out_list[count].filename, leaf, MAX_FILENAME_LEN - 1);
            out_list[count].filename[MAX_FILENAME_LEN - 1] = '\0';
            make_path(out_list[count].full_path, sizeof(out_list[count].full_path), dir, leaf);
            out_list[count].size_bytes = f.size();
            out_list[count].is_directory = false;
            Serial.printf("[SD]   + %s (%lu KB)\n",
                          out_list[count].full_path,
                          (unsigned long)(f.size() / 1024));
            count++;
        }
        f = root.openNextFile();
    }
    root.close();
    return count;
}

int sd_card_scan_media_files(const char* dir_path, media_file_item_t* out_list, int max_items) {
    if (!s_is_mounted || !out_list || max_items <= 0) {
        return 0;
    }

    const char* dir = (dir_path && dir_path[0]) ? dir_path : "/";

    int count = scan_dir(dir, out_list, 0, max_items);

    // Also pull playable files out of immediate subdirectories (one level deep)
    if (count < max_items) {
        File root = SD_MMC.open(dir);
        if (root && root.isDirectory()) {
            File f = root.openNextFile();
            while (f && count < max_items) {
                const char* leaf = base_name(f.name());
                if (f.isDirectory() && leaf[0] != '.') {
                    char sub[96];
                    make_path(sub, sizeof(sub), dir, leaf);
                    count = scan_dir(sub, out_list, count, max_items);
                }
                f = root.openNextFile();
            }
            root.close();
        }
    }

    Serial.printf("[SD] Found %d media entr%s in '%s'\n",
                  count, (count == 1) ? "y" : "ies", dir);
    return count;
}
