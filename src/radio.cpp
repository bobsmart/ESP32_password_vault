#include "radio.h"

#include <Arduino.h>
#include <Preferences.h>
#include <nvs.h>

#define RADIO_NS   "cydvault"
#define RADIO_KEY  "radio"

static radio_mode_t s_mode = RADIO_WIFI;

radio_mode_t radio_mode(void) { return s_mode; }

const char* radio_mode_name(void) {
    return s_mode == RADIO_BLE ? "Bluetooth" : "WiFi";
}

bool radio_is_wifi(void) { return s_mode == RADIO_WIFI; }

void radio_load(void) {
    Preferences prefs;
    prefs.begin(RADIO_NS, true);
    uint8_t v = prefs.getUChar(RADIO_KEY, RADIO_WIFI);
    prefs.end();

    s_mode = (v == RADIO_BLE) ? RADIO_BLE : RADIO_WIFI;
    Serial.printf("[RADIO] mode from NVS: %s\n", radio_mode_name());
}

// The 20 KB default NVS partition fills up (PHY calibration + the Arduino WiFi
// namespace + our settings). Erase the copies this project does not use before
// giving up: WiFi credentials are kept in our own namespace, which is why
// WiFi.persistent(false) is set, and the device restarts right after anyway.
static bool reclaim_nvs_space(void) {
    bool freed = false;
    nvs_handle_t h;

    if (nvs_open("nvs.net80211", NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_erase_all(h) == ESP_OK && nvs_commit(h) == ESP_OK) {
            Serial.println("[NVS] freed the Arduino WiFi namespace");
            freed = true;
        }
        nvs_close(h);
    }

    return freed;
}

static void log_nvs(const char* tag) {
    nvs_stats_t st;
    if (nvs_get_stats(NULL, &st) == ESP_OK) {
        Serial.printf("[NVS] %s: %u used, %u free of %u entries\n", tag,
                      (unsigned)st.used_entries, (unsigned)st.free_entries,
                      (unsigned)st.total_entries);
    }
}

// Keep the (small) default NVS partition usable without moving partitions around:
// erase the namespaces this firmware does not own. WiFi credentials live in our
// own namespace - that is what WiFi.persistent(false) is for - and "cydmedia" is
// left over from the media-player firmware that used to live on this board.
void radio_nvs_housekeeping(void) {
    nvs_stats_t st;
    if (nvs_get_stats(NULL, &st) != ESP_OK) return;

    Serial.printf("[NVS] %u used, %u free of %u entries\n",
                  (unsigned)st.used_entries, (unsigned)st.free_entries,
                  (unsigned)st.total_entries);

    // Bond keys are stored on pairing: keep plenty of room so a bond does not fail
    // with 'E NIMBLE_NVS: NVS write operation failed'.
    if (st.free_entries >= 180) return;

    static const char* junk[] = { "nvs.net80211", "cydmedia", "cydnet" };
    for (size_t i = 0; i < sizeof(junk) / sizeof(junk[0]); i++) {
        nvs_handle_t h;
        if (nvs_open(junk[i], NVS_READWRITE, &h) != ESP_OK) continue;

        if (nvs_erase_all(h) == ESP_OK && nvs_commit(h) == ESP_OK) {
            Serial.printf("[NVS] freed the '%s' namespace\n", junk[i]);
        }
        nvs_close(h);
    }

    if (nvs_get_stats(NULL, &st) == ESP_OK) {
        Serial.printf("[NVS] after housekeeping: %u used, %u free\n",
                      (unsigned)st.used_entries, (unsigned)st.free_entries);
    }
}

bool radio_switch_to(radio_mode_t mode) {
    Preferences prefs;
    if (!prefs.begin(RADIO_NS, false)) {
        Serial.println("[RADIO] cannot open NVS - staying in the current mode");
        return false;
    }

    size_t written = prefs.putUChar(RADIO_KEY, (uint8_t)mode);

    if (written == 0) {
        // Out of room: make some, then try once more.
        log_nvs("before reclaim");
        prefs.end();
        if (reclaim_nvs_space() && prefs.begin(RADIO_NS, false)) {
            written = prefs.putUChar(RADIO_KEY, (uint8_t)mode);
            log_nvs("after reclaim");
        }
    }
    prefs.end();

    if (written == 0) {
        // Restarting anyway would boot straight back into the old mode, which
        // looks like the switch silently failed.
        Serial.println("[RADIO] could not store the mode (NVS full?) - not restarting");
        return false;
    }

    Serial.printf("[RADIO] stored %s, restarting\n",
                  mode == RADIO_BLE ? "Bluetooth" : "WiFi");
    Serial.flush();

    delay(300);
    ESP.restart();
    return true;
}
