#include "sd_card_manager.h"
#include <Arduino.h>
#include <SD_MMC.h>
#include <FS.h>
#include <string.h>
#include <esp_log.h>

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

    // Mount at /sdcard, mode1bit = false (4-bit), format_if_failed = false, freq = 40000 kHz
    if (!SD_MMC.begin("/sdcard", false, false, 40000)) {
        Serial.println("[SD] Mount Failed! Check if MicroSD card is inserted.");
        s_is_mounted = false;
        return false;
    }

    uint8_t cardType = SD_MMC.cardType();
    const char* typeStr = "Unknown";
    if (cardType == CARD_MMC)  typeStr = "MMC";
    else if (cardType == CARD_SD)   typeStr = "SDSC";
    else if (cardType == CARD_SDHC) typeStr = "SDHC/SDXC";

    uint64_t cardSize = SD_MMC.cardSize() / (1024 * 1024);
    uint64_t totalBytes = SD_MMC.totalBytes() / (1024 * 1024);
    uint64_t usedBytes = SD_MMC.usedBytes() / (1024 * 1024);

    Serial.printf("[SD] Card Type: %s, Size: %llu MB (Used: %llu / %llu MB)\n",
                  typeStr, (unsigned long long)cardSize,
                  (unsigned long long)usedBytes, (unsigned long long)totalBytes);

    s_is_mounted = true;
    return true;
}

bool sd_card_is_mounted(void) {
    return s_is_mounted;
}

uint64_t sd_card_get_total_mb(void) {
    if (!s_is_mounted) return 0;
    return SD_MMC.totalBytes() / (1024 * 1024);
}

uint64_t sd_card_get_used_mb(void) {
    if (!s_is_mounted) return 0;
    return SD_MMC.usedBytes() / (1024 * 1024);
}

static bool is_playable_media(const char* name) {
    if (!name) return false;
    const char* dot = strrchr(name, '.');
    if (!dot) return false;
    return (strcasecmp(dot, ".mjpeg") == 0 ||
            strcasecmp(dot, ".mjpg") == 0 ||
            strcasecmp(dot, ".avi") == 0 ||
            strcasecmp(dot, ".jpg") == 0 ||
            strcasecmp(dot, ".jpeg") == 0);
}

int sd_card_scan_media_files(const char* dir_path, media_file_item_t* out_list, int max_items) {
    if (!s_is_mounted || !out_list || max_items <= 0) {
        return 0;
    }

    File root = SD_MMC.open(dir_path);
    if (!root || !root.isDirectory()) {
        Serial.printf("[SD] Failed to open directory: %s\n", dir_path);
        return 0;
    }

    int count = 0;
    File file = root.openNextFile();
    while (file && count < max_items) {
        if (!file.isDirectory()) {
            const char* fname = file.name();
            // Skip hidden or system files starting with "."
            if (fname[0] != '.' && is_playable_media(fname)) {
                strncpy(out_list[count].filename, fname, MAX_FILENAME_LEN - 1);
                out_list[count].filename[MAX_FILENAME_LEN - 1] = '\0';

                snprintf(out_list[count].full_path, sizeof(out_list[count].full_path),
                         "%s/%s", dir_path, fname);
                out_list[count].size_bytes = file.size();
                out_list[count].is_directory = false;
                count++;
            }
        }
        file = root.openNextFile();
    }
    root.close();

    Serial.printf("[SD] Found %d media file(s) in %s\n", count, dir_path);
    return count;
}
