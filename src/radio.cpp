#include "radio.h"

#include <Arduino.h>
#include <Preferences.h>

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

void radio_switch_to(radio_mode_t mode) {
    Preferences prefs;
    prefs.begin(RADIO_NS, false);
    prefs.putUChar(RADIO_KEY, (uint8_t)mode);
    prefs.end();

    Serial.printf("[RADIO] switching to %s and restarting\n",
                  mode == RADIO_BLE ? "Bluetooth" : "WiFi");
    Serial.flush();

    delay(300);
    ESP.restart();
}
